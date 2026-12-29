// Looks for an order of the instructions in which more of them can be joined.
//
// Every piece without branches is put together again many times, always with
// slightly different priorities. Values in internal registers get their number
// only while this happens, so that they do not stand in each other's way. The
// random numbers are always the same: a shader gives the same program again.
#include <algorithm>
#include <map>
#include <unordered_map>
#include <set>

#include "vita_shaderc/usse/encoder.hpp"
#include "vita_shaderc/usse/peephole.hpp"
#include "vita_shaderc/usse/scheduler.hpp"

namespace vsc::usse {
namespace {

bool internal(int unit) { return unit >= 1024 && unit < 1036; }

// A value in an internal register, from its first write to its last use
struct Web {
    std::vector<int> members;
    std::vector<int> before; // instructions that destroy such registers and must come first
};

struct Node {
    Instruction code;
    int reads[3] = {-1, -1, -1}; // web behind the number of an internal register, for operands
    int writes = -1;             // and for the result
    int lanes_read[3] = {}, lanes_written = 0;
    bool clobbers = false;       // internal registers lose their content
    std::vector<std::pair<int, int>> next; // followers; 0: may happen at the same time, else cycles
    int priority = 0;
};

class Piece {
public:
    // merge: uniforms that are loaded into internal registers several times are loaded once
    Piece(const std::vector<Instruction>& c, size_t first, size_t last, bool merge) {
        const size_t n = last - first;
        nodes.resize(n);
        gone.assign(n, 0);
        for (size_t k = 0; k < n; ++k) base.push_back(int(k));
        std::vector<Effects> e(n);
        for (size_t k = 0; k < n; ++k) { nodes[k].code = c[first + k]; e[k] = effects(c[first + k]); }
        std::vector<int> live(n + 1); // lanes of internal registers behind instruction k - 1
        for (size_t k = n; k-- > 0;) {
            int l = live[k + 1];
            for (int u : e[k].writes) if (internal(u)) l &= ~(1 << (u - 1024));
            for (int u : e[k].reads) if (internal(u)) l |= 1 << (u - 1024);
            live[k] = l;
        }
        usable = !live[0];
        int now[3] = {-1, -1, -1};
        std::map<int, int> writer;
        std::map<int, std::vector<int>> readers;
        for (size_t k = 0; k < n; ++k) {
            Node& x = nodes[k];
            std::vector<int> r, w;
            for (int u : e[k].reads) {
                if (!internal(u)) { r.push_back(u); continue; }
                const int reg = (u - 1024) / 4, lane = (u - 1024) % 4;
                if (now[reg] < 0) { usable = false; return; }
                x.reads[reg] = now[reg];
                x.lanes_read[reg] |= 1 << lane;
                r.push_back(4096 + now[reg] * 4 + lane);
            }
            for (int g = 0; g < 3; ++g) if (x.reads[g] >= 0) webs[size_t(x.reads[g])].members.push_back(int(k));
            const bool result = x.code.d.bank == Bank::Internal && x.code.op != Opcode::Sample && x.code.op != Opcode::Fetch;
            int written[3] = {};
            for (int u : e[k].writes) {
                if (!internal(u)) { w.push_back(u); continue; }
                if (!result) x.clobbers = true;
                written[(u - 1024) / 4] |= 1 << (u - 1024) % 4;
            }
            for (int g = 0; g < 3; ++g) {
                const int behind = live[k + 1] >> (4 * g) & 15;
                if (result && x.code.d.n == g) {
                    if (now[g] < 0 || !(behind & ~written[g])) { now[g] = int(webs.size()); webs.push_back({}); }
                    x.writes = now[g];
                    x.lanes_written = written[g];
                    if (webs[size_t(now[g])].members.empty() || webs[size_t(now[g])].members.back() != int(k)) webs[size_t(now[g])].members.push_back(int(k));
                    for (int l = 0; l < 4; ++l) if (written[g] >> l & 1) w.push_back(4096 + now[g] * 4 + l);
                } else if (written[g] && behind) { usable = false; return; }
                if (!behind) now[g] = -1;
            }
            std::map<int, int> before; // instruction -> cycles
            auto add = [&](int from, int cycles) { if (from != int(k)) { auto p = before.emplace(from, cycles); if (!p.second) p.first->second = std::max(p.first->second, cycles); } };
            for (int u : r) { const auto q = writer.find(u); if (q != writer.end()) add(q->second, cycles(nodes[size_t(q->second)].code.op)); }
            for (int u : w) {
                const auto q = writer.find(u);
                if (q != writer.end()) add(q->second, 1);
                for (int p : readers[u]) add(p, 0);
            }
            for (int u : r) readers[u].push_back(int(k));
            for (int u : w) { writer[u] = int(k); readers[u].clear(); }
            for (const auto& [from, l] : before) nodes[size_t(from)].next.push_back({int(k), l});
        }
        // What must come behind an instruction
        behind.assign(n, std::vector<char>(n));
        for (size_t k = n; k-- > 0;) for (const auto& f : nodes[k].next) {
            behind[k][size_t(f.first)] = 1;
            for (size_t q = 0; q < n; ++q) behind[k][q] = char(behind[k][q] | behind[size_t(f.first)][q]);
        }
        if (merge) share_loads();
        for (Web& w : webs) for (size_t c = 0; c < n; ++c) {
            bool first = false;
            for (int q : w.members) first = first || (nodes[c].clobbers && behind[c][size_t(q)]);
            if (first) w.before.push_back(int(c));
        }
        for (size_t k = n; k-- > 0;) {
            nodes[k].priority = cycles(nodes[k].code.op);
            for (const auto& [to, l] : nodes[k].next) nodes[k].priority = std::max(nodes[k].priority, l + nodes[size_t(to)].priority);
        }
    }

    bool usable = true;
    int merged = 0;
    std::vector<int> order; // of the last attempt

    // The next attempts start from this order.
    void start_from(const std::vector<int>& o) { for (size_t k = 0; k < o.size(); ++k) base[size_t(o[k])] = int(k); }

    bool attempt(uint32_t seed, std::vector<Instruction>& out) {
        random = seed * 2654435761u + 12345;
        const size_t n = nodes.size();
        // How far from the given order or from the longest chain, and how fond of pairs
        static const int spread[] = {0, 2, 4, 8, 14, 24};
        const bool given = seed % 4 != 3;
        const int noise = given ? spread[seed / 4 % 6] : int(seed / 4 % 7) * 2, eager = given ? int(seed % 4) * 3 + int(seed / 24 % 3) : int(seed / 28 % 5);
        static const int reaches[] = {3, 6, 10, 16, 30};
        const int reach = reaches[seed / 5 % 5];
        open.assign(n, 0);
        done = gone;
        left.assign(webs.size(), 0);
        place.assign(webs.size(), -1);
        filled.assign(webs.size(), 0);
        for (size_t w = 0; w < webs.size(); ++w) left[w] = int(webs[w].members.size());
        for (int& u : user) u = -1;
        for (const Node& x : nodes) for (const auto& f : x.next) ++open[size_t(f.first)];
        ready.assign(n, 0);
        std::vector<int> weight(n);
        auto weigh = [&](int noise) { for (size_t k = 0; k < n; ++k) weight[k] = (given ? -base[k] : nodes[k].priority * 2) + (noise ? int(next() % uint32_t(noise + 1)) : 0); };
        weigh(noise);
        std::vector<State> states;
        order.clear();
        int retreats = 0, since = 100;     // steps back, and instructions after the last one
        const int shy = int(seed / 3 % 4); // how rarely a value begins early for a pair
        out.clear();
        size_t count = size_t(merged);
        for (int time = 0; count < n; ++time, ++since) {
            states.push_back({open, done, left, place, filled, ready, {user[0], user[1], user[2]}, count, order.size()});
            std::vector<int> list;
            for (size_t k = 0; k < n; ++k) if (!done[k] && !open[k] && fits(int(k), -1)) list.push_back(int(k));
            if (list.empty()) {
                // Nothing fits any more: some steps back, and on in another way.
                if (++retreats > 24) return false;
                const size_t to = states.size() - std::min(states.size(), size_t(2 + next() % uint32_t(2 + 2 * retreats)));
                const State s = states[to];
                states.resize(to);
                open = s.open; done = s.done; left = s.left; place = s.place; filled = s.filled; ready = s.ready;
                for (int g = 0; g < 3; ++g) user[g] = s.user[g];
                count = s.count;
                order.resize(s.order);
                out.resize(to);
                time = int(to) - 1;
                weigh(retreats % 2 ? 0 : noise);
                since = 0;
                continue;
            }
            std::sort(list.begin(), list.end(), [&](int a, int b) {
                const bool x = ready[size_t(a)] <= time, y = ready[size_t(b)] <= time;
                if (x != y) return x;
                // Values in internal registers must end before others can begin.
                const int e = given ? 1 : 3, p = weight[size_t(a)] + e * ends(a), q = weight[size_t(b)] + e * ends(b);
                return p != q ? p > q : a < b;
            });
            int one = list[0], two = -1;
            Instruction both;
            for (size_t p = 0; p < list.size() && int(p) <= eager && two < 0; ++p) {
                if (ready[size_t(list[p])] > time) break;
                for (size_t k = 0; k < n && two < 0; ++k) {
                    if (given && std::abs(base[k] - base[size_t(list[p])]) > reach && nodes[k].writes >= 0 && place[size_t(nodes[k].writes)] < 0) continue;
                    const bool early = nodes[k].writes >= 0 && place[size_t(nodes[k].writes)] < 0 && std::abs(base[k] - base[size_t(list[p])]) > 1;
                    if (early && int(next() % 8) < shy + (since < 10 ? 4 : 0)) continue;
                    if (done[k] || int(k) == list[p] || !together(list[p], int(k)) || ready[k] > time) continue;
                    if (join(list[p], int(k), both)) { one = list[p]; two = int(k); }
                }
            }
            if (two < 0) {
                Instruction i;
                if (!settle(one, -1) ) return false;
                i = named(one);
                out.push_back(i);
            } else out.push_back(both);
            for (int k : {one, two}) {
                if (k < 0) continue;
                ++count;
                order.push_back(k);
                done[size_t(k)] = 1;
                const Node& x = nodes[size_t(k)];
                for (const auto& [to, l] : x.next) { --open[size_t(to)]; if (!given) ready[size_t(to)] = std::max(ready[size_t(to)], time + l); }
                finish_uses(x);
            }
            for (int& u : user) if (u >= 0 && !left[size_t(u)]) u = -1;
        }
        return true;
    }

private:
    std::vector<Node> nodes;
    std::vector<Web> webs;
    struct State { std::vector<int> open, done, left, place, filled, ready; int user[3]; size_t count, order; };
    std::vector<int> open, done, left, place, filled, ready, base, gone;
    std::vector<std::vector<char>> behind;
    int user[3] = {-1, -1, -1};
    uint32_t random = 1;

    void share_loads() {
        const size_t n = nodes.size();
        // Must something that destroys internal registers stand between the uses of two values?
        auto separated = [&](int a, int b) {
            for (size_t c = 0; c < n; ++c) {
                if (!nodes[c].clobbers) continue;
                bool from[2] = {}, to[2] = {};
                for (int w = 0; w < 2; ++w) for (int q : webs[size_t(w ? b : a)].members) { from[w] = from[w] || behind[size_t(q)][c]; to[w] = to[w] || behind[c][size_t(q)]; }
                if ((from[0] && to[1]) || (from[1] && to[0])) return true;
            }
            return false;
        };
        std::vector<size_t> loads;
        for (size_t k = 0; k < nodes.size(); ++k) {
            const Node& x = nodes[k];
            bool fixed = x.code.op == Opcode::LoadInternal && x.writes >= 0 && !x.code.predicate;
            for (int s = 0; s < 2 && fixed; ++s) fixed = x.code.s[s].r.bank == Bank::Secondary || x.code.s[s].r.bank == Bank::Constant;
            if (fixed) for (int q : webs[size_t(x.writes)].members) fixed = fixed && (size_t(q) == k || nodes[size_t(q)].writes != x.writes);
            if (!fixed) continue;
            size_t like = nodes.size();
            for (size_t q : loads) {
                const Instruction &a = nodes[q].code, &b = x.code;
                bool same = a.mask == b.mask && a.helpers == b.helpers && a.s[0].r == b.s[0].r && a.s[1].r == b.s[1].r;
                for (int l = 0; l < 4; ++l) if (a.mask >> l & 1) same = same && a.sel[l] == b.sel[l];
                if (same && !separated(nodes[q].writes, x.writes)) { like = q; break; }
            }
            if (like == nodes.size()) { loads.push_back(k); continue; }
            const int from = x.writes, to = nodes[like].writes;
            for (int q : webs[size_t(from)].members) {
                if (size_t(q) == k) continue;
                for (int& r : nodes[size_t(q)].reads) if (r == from) r = to;
                std::vector<int>& w = webs[size_t(to)].members;
                if (std::find(w.begin(), w.end(), q) == w.end()) w.push_back(q);
            }
            for (const auto& f : x.next) nodes[like].next.push_back(f);
            nodes[k].next.clear();
            webs[size_t(from)].members.clear();
            for (Node& y : nodes) y.next.erase(std::remove_if(y.next.begin(), y.next.end(), [&](const std::pair<int, int>& f) { return size_t(f.first) == k; }), y.next.end());
            gone[k] = 1;
            ++merged;
        }
    }

    static int cycles(Opcode o) { return o == Opcode::Sample ? 16 : o == Opcode::Fetch ? 8 : 1; }
    uint32_t next() { random = random * 1664525u + 1013904223u; return random >> 8; }

    void finish_uses(const Node& x) {
        std::set<int> mine;
        for (int g : x.reads) if (g >= 0) mine.insert(g);
        if (x.writes >= 0) { mine.insert(x.writes); filled[size_t(x.writes)] |= x.lanes_written; }
        for (int w : mine) --left[size_t(w)];
    }
    int uses(int k, int w) const {
        if (k < 0) return 0;
        const Node& x = nodes[size_t(k)];
        return x.writes == w || x.reads[0] == w || x.reads[1] == w || x.reads[2] == w;
    }
    int ends(int k) const {
        int r = 0;
        const Node& x = nodes[size_t(k)];
        for (int w : x.reads) if (w >= 0 && left[size_t(w)] == 1) ++r;
        if (x.writes >= 0 && place[size_t(x.writes)] < 0) --r;
        return r;
    }
    // Registers that are free for the results of these instructions
    int room(int a, int b) const {
        int r = 0;
        for (int g = 0; g < 3; ++g) if (user[g] < 0 || left[size_t(user[g])] == uses(a, user[g]) + uses(b, user[g])) r |= 1 << g;
        return r;
    }
    bool fits(int a, int b) const {
        int wanted = 0;
        for (int k : {a, b}) if (k >= 0) {
            const Node& x = nodes[size_t(k)];
            if (x.clobbers) for (int u : user) if (u >= 0 && left[size_t(u)] > uses(a, u) + uses(b, u)) return false;
            if (x.writes >= 0 && place[size_t(x.writes)] < 0) {
                ++wanted;
                for (int c : webs[size_t(x.writes)].before) if (!done[size_t(c)]) return false;
            }
        }
        const int r = room(a, b);
        return (r & 1) + (r >> 1 & 1) + (r >> 2 & 1) >= wanted;
    }
    bool together(int a, int b) const {
        if (open[size_t(b)] > 1) return false;
        if (open[size_t(b)] == 1) {
            // Only a write behind a read of the first one may happen at the same time.
            bool same = false;
            for (const auto& [to, l] : nodes[size_t(a)].next) same = same || (to == b && !l);
            if (!same) return false;
        }
        const Node &x = nodes[size_t(a)], &y = nodes[size_t(b)];
        if (x.clobbers || y.clobbers || (x.writes >= 0 && x.writes == y.writes)) return false;
        return fits(a, b);
    }
    // Gives numbers to the values that begin here.
    bool settle(int a, int b, int turn = 0) {
        int free = room(a, b);
        for (int k : {a, b}) {
            if (k < 0) continue;
            const int w = nodes[size_t(k)].writes;
            if (w < 0 || place[size_t(w)] >= 0) continue;
            int g = turn % 3;
            turn /= 3;
            if (b < 0) while (!(free >> g & 1)) { if (!free) return false; g = (g + 1) % 3; }
            if (!(free >> g & 1)) return false;
            free &= ~(1 << g);
            place[size_t(w)] = g;
            begun.push_back(w);
        }
        for (int w : begun) next_user(w);
        begun.clear();
        return true;
    }
    std::vector<int> begun;
    std::unordered_map<uint64_t, int> answers; // can two instructions with these registers be joined, and what gets lost
    void next_user(int w) { user[place[size_t(w)]] = w; }

    Instruction named(int k) const {
        const Node& x = nodes[size_t(k)];
        Instruction i = x.code;
        for (Operand& o : i.s) if (o.r.bank == Bank::Internal && o.r.n >= 0 && o.r.n < 3 && x.reads[o.r.n] >= 0) o.r.n = place[size_t(x.reads[o.r.n])];
        if (x.writes >= 0) i.d.n = place[size_t(x.writes)];
        return i;
    }
    bool join(int a, int b, Instruction& both) {
        if (!may_pair(nodes[size_t(a)].code, nodes[size_t(b)].code)) return false;
        const int before[3] = {user[0], user[1], user[2]};
        const int wa = nodes[size_t(a)].writes, wb = nodes[size_t(b)].writes;
        const bool na = wa >= 0 && place[size_t(wa)] < 0, nb = wb >= 0 && place[size_t(wb)] < 0;
        const int turns = (na ? 3 : 1) * (nb ? 3 : 1), start = int(next() % 9);
        for (int t = 0; t < turns; ++t) {
            if (settle(a, b, (t + start) % turns)) {
                // The same question comes many times.
                uint64_t key = uint64_t(a) << 16 | uint64_t(b);
                for (int k : {a, b}) {
                    const Node& x = nodes[size_t(k)];
                    for (int w : {x.reads[0], x.reads[1], x.reads[2], x.writes}) key = key << 2 | uint64_t(w < 0 ? 3 : place[size_t(w)]);
                }
                const auto known = answers.find(key);
                int extra = -1;
                if (known != answers.end()) extra = known->second;
                else {
                    uint64_t word;
                    int lost = 0;
                    if (encode_dual(named(a), named(b), word, lost)) extra = lost;
                    answers.emplace(key, extra);
                }
                if (extra >= 0 && harmless(extra, a, b)) {
                    both = Instruction();
                    both.op = Opcode::Dual;
                    both.both = {named(a), named(b)};
                    both.imm = extra;
                    both.helpers = both.both[0].helpers || both.both[1].helpers;
                    return true;
                }
            }
            begun.clear();
            if (na) place[size_t(wa)] = -1;
            if (nb) place[size_t(wb)] = -1;
            for (int g = 0; g < 3; ++g) user[g] = before[g];
        }
        return false;
    }
    // Lanes that the instruction destroys must not hold anything that is still read.
    bool harmless(int extra, int a, int b) const {
        for (int g = 0; g < 3; ++g) {
            const int lost = extra >> (4 * g) & 15;
            if (!lost || user[g] < 0) continue;
            for (int k : webs[size_t(user[g])].members) {
                if (done[size_t(k)] || k == a || k == b) continue;
                const Node& x = nodes[size_t(k)];
                for (int s = 0; s < 3; ++s) if (x.reads[s] == user[g] && (x.lanes_read[s] & lost & filled[size_t(user[g])])) return false;
            }
        }
        return true;
    }
};

// Cycles of a piece, with a little for waiting on memory
double price(std::vector<Instruction> c) {
    finish(c);
    if (!validate(c).empty()) return 1e9;
    double r = double(work(c)) + 0.01 * double(c.size());
    int since = 100;
    for (const Instruction& i : c) {
        if (is_memory(i.op)) since = 0;
        else if (i.op == Opcode::Wait) r += since < 12 ? 0.03 * (12 - since) : 0;
        else ++since;
    }
    return r;
}

} // namespace

void arrange(std::vector<Instruction>& c, int effort) {
    std::vector<Instruction> r;
    for (size_t first = 0; first < c.size();) {
        if (ends_block(c[first].op)) { r.push_back(c[first++]); continue; }
        size_t last = first;
        while (last < c.size() && !ends_block(c[last].op)) ++last;
        std::vector<Instruction> best(c.begin() + long(first), c.begin() + long(last)), other;
        schedule(best);
        Piece p(best, 0, best.size(), false), q(best, 0, best.size(), true);
        pair_up(best);
        double least = price(best);
        const int tries = std::min(effort, int(1500000 / ((last - first) * (last - first) + 1)) + 20);
        if (p.usable && last - first > 2)
            for (int t = 0; t < tries * (q.merged ? 2 : 1); ++t) {
                Piece& now = t < tries ? p : q;
                if (!now.attempt(uint32_t(t), other)) continue;
                if (double(other.size()) > least) continue; // waiting only adds to it
                const double x = price(other);
                if (x <= least) now.start_from(now.order);
                if (x < least - 1e-9) { least = x; best = other; }
            }
        r.insert(r.end(), best.begin(), best.end());
        first = last;
    }
    c = std::move(r);
}

} // namespace vsc::usse
