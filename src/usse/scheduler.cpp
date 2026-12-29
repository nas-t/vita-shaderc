#include "vita_shaderc/usse/scheduler.hpp"

#include <algorithm>
#include <map>
#include <set>



namespace vsc::usse {
namespace {

int latency(Opcode o) {
    // Rough values: results of texture units and memory take long, everything
    // else is ready for the next instruction of the same thread.
    if (o == Opcode::Sample) return 16;
    if (o == Opcode::Fetch) return 8;
    return 1;
}
constexpr int max_outstanding = 7;

// Is an internal register in use in front of instruction k?
std::vector<char> internal_use(const std::vector<Instruction>& c) {
    std::vector<char> r(c.size() + 1);
    std::set<int> live;
    for (size_t k = c.size(); k-- > 0;) {
        const Effects e = effects(c[k]);
        for (int u : e.writes) if (u >= 1024 && u < 2048) live.erase(u);
        for (int u : e.reads) if (u >= 1024 && u < 2048) live.insert(u);
        r[k] = !live.empty();
    }
    return r;
}

Instruction simple(Opcode op, const Instruction& like) {
    Instruction i;
    i.op = op;
    i.secondary = like.secondary;
    return i;
}

void insert_waits(std::vector<Instruction>& c) {
    const std::vector<char> busy = internal_use(c);
    std::vector<char> wait(c.size() + 1);
    std::set<int> results, sources;
    int outstanding = 0;
    for (size_t k = 0; k < c.size(); ++k) {
        const Effects e = effects(c[k]);
        bool need = false;
        if (outstanding) {
            for (int u : e.reads) need |= results.count(u) != 0;
            for (int u : e.writes) need |= results.count(u) || sources.count(u);
            need |= is_memory(c[k].op) && outstanding >= max_outstanding;
            need |= ends_block(c[k].op);
        }
        if (need) {
            size_t at = k;
            while (at > 0 && busy[at]) --at;
            wait[at] = 1;
            results.clear();
            sources.clear();
            outstanding = 0;
        }
        if (is_memory(c[k].op)) {
            ++outstanding;
            for (int u : e.writes) if (u < 1024) results.insert(u);
            for (int u : e.reads) sources.insert(u);
        }
    }
    if (outstanding) wait[c.size()] = 1;
    std::vector<Instruction> r;
    for (size_t k = 0; k <= c.size(); ++k) {
        if (wait[k]) r.push_back(simple(Opcode::Wait, c[k ? k - 1 : 0]));
        if (k < c.size()) r.push_back(std::move(c[k]));
    }
    c = std::move(r);
}

// A thread may be replaced behind every instruction, and then the internal
// registers are lost. A mark forbids that behind the following instruction.
void forbid_switches(std::vector<Instruction>& c) {
    const std::vector<char> busy = internal_use(c);
    std::vector<Instruction> r;
    for (size_t k = 0; k < c.size(); ++k) {
        if (busy[k + 1]) {
            if (!r.empty() && can_forbid_switch(r.back().op)) r.back().no_switch = true;
            else {
                // A nop directly behind an access to memory has not been measured, a wait has.
                r.push_back(simple(!r.empty() && is_memory(r.back().op) ? Opcode::Wait : Opcode::Nop, c[k]));
                r.back().no_switch = true;
            }
        }
        r.push_back(c[k]);
    }
    c = std::move(r);
}

} // namespace

std::vector<Dependency> dependencies(const std::vector<Instruction>& c, size_t first, size_t last) {
    std::vector<Dependency> r;
    std::map<int, int> writer;               // last write of a register
    std::map<int, std::vector<int>> readers; // since then
    for (size_t k = first; k < last; ++k) {
        const Effects e = effects(c[k]);
        const int n = int(k);
        for (int u : e.reads) {
            const auto w = writer.find(u);
            if (w != writer.end()) r.push_back({w->second, n, latency(c[size_t(w->second)].op)});
        }
        for (int u : e.writes) {
            const auto w = writer.find(u);
            if (w != writer.end() && w->second != n) r.push_back({w->second, n, 1});
            for (int q : readers[u]) if (q != n) r.push_back({q, n, 1});
        }
        for (int u : e.reads) readers[u].push_back(n);
        for (int u : e.writes) { writer[u] = n; readers[u].clear(); }
    }
    return r;
}

void schedule(std::vector<Instruction>& c) {
    for (size_t first = 0; first < c.size();) {
        if (ends_block(c[first].op)) { ++first; continue; }
        size_t last = first;
        while (last < c.size() && !ends_block(c[last].op)) ++last;
        const size_t n = last - first;
        std::vector<std::vector<std::pair<int, int>>> next(n);
        std::vector<int> open(n), priority(n), ready(n);
        for (const Dependency& d : dependencies(c, first, last)) {
            next[size_t(d.from) - first].push_back({d.to - int(first), d.latency});
            ++open[size_t(d.to) - first];
        }
        for (size_t k = n; k-- > 0;) {
            priority[k] = latency(c[first + k].op);
            for (const auto& [to, l] : next[k]) priority[k] = std::max(priority[k], l + priority[size_t(to)]);
        }
        std::vector<Instruction> order;
        std::vector<int> candidates;
        for (size_t k = 0; k < n; ++k) if (!open[k]) candidates.push_back(int(k));
        for (int time = 0; order.size() < n; ++time) {
            int best = -1;
            auto better = [&](int a, int b) {
                const bool x = ready[size_t(a)] <= time, y = ready[size_t(b)] <= time;
                if (x != y) return x;
                if (!x && ready[size_t(a)] != ready[size_t(b)]) return ready[size_t(a)] < ready[size_t(b)];
                if (priority[size_t(a)] != priority[size_t(b)]) return priority[size_t(a)] > priority[size_t(b)];
                return a < b;
            };
            for (int k : candidates) if (best < 0 || better(k, best)) best = k;
            candidates.erase(std::find(candidates.begin(), candidates.end(), best));
            order.push_back(c[first + size_t(best)]);
            for (const auto& [to, l] : next[size_t(best)]) {
                ready[size_t(to)] = std::max(ready[size_t(to)], time + l);
                if (!--open[size_t(to)]) candidates.push_back(to);
            }
        }
        std::move(order.begin(), order.end(), c.begin() + long(first));
        first = last;
    }
}

void release_helpers(std::vector<Instruction>& c) {
    const auto guides = [](const Instruction& i) { return i.op == Opcode::Branch || i.op == Opcode::Sample || i.op == Opcode::Dsx || i.op == Opcode::Dsy; };
    for (size_t k = c.size(); k-- > 0;) {
        if (guides(c[k]) || std::any_of(c[k].both.begin(), c[k].both.end(), guides)) return;
        c[k].helpers = false;
        for (Instruction& i : c[k].both) i.helpers = false;
    }
}

void guide_helpers(std::vector<Instruction>& c) {
    std::set<int> needed;
    size_t end = 0; // nothing behind the last branch decides about one
    for (size_t k = 0; k < c.size(); ++k)
        if (c[k].op == Opcode::Branch) { end = k; for (int u : effects(c[k]).reads) needed.insert(u); }
    for (bool again = !needed.empty(); again;) {
        again = false;
        for (size_t k = 0; k < end; ++k) {
            Instruction& i = c[k];
            if (i.op == Opcode::Branch) continue;
            const Effects e = effects(i);
            bool matters = false;
            // Tests and reads of memory only destroy internal registers.
            for (int u : e.writes) matters |= needed.count(u) && !(u >= 1024 && u < 2048 && i.d.bank != Bank::Internal);
            if (!matters) continue;
            i.helpers = true;
            for (int u : e.reads) again |= needed.insert(u).second;
        }
    }
}

void finish(std::vector<Instruction>& c) {
    if (c.empty()) return;
    insert_waits(c);
    forbid_switches(c);
}

std::string validate(const std::vector<Instruction>& c) {
    std::set<int> results, sources;
    const std::vector<char> busy = internal_use(c);
    for (size_t k = 0; k < c.size(); ++k) {
        const Effects e = effects(c[k]);
        const std::string where = "instruction " + std::to_string(k) + " ";
        if (c[k].op == Opcode::Wait) { results.clear(); sources.clear(); }
        else {
            for (int u : e.reads) if (results.count(u)) return where + "reads a register before its value has arrived";
            for (int u : e.writes) if (results.count(u) || sources.count(u)) return where + "writes a register that the memory still uses";
            if (ends_block(c[k].op) && !results.empty()) return where + "ends a block while a value is on its way";
        }
        if (is_memory(c[k].op)) {
            for (int u : e.writes) if (u < 1024) results.insert(u);
            for (int u : e.reads) sources.insert(u);
        }
        if (busy[k + 1] && (!k || !c[k - 1].no_switch)) return where + "may lose an internal register";
        if (busy[k] && (is_memory(c[k].op) || c[k].op == Opcode::Wait || ends_block(c[k].op))) return where + "stands between a write and a read of an internal register";
    }
    return "";
}

} // namespace vsc::usse
