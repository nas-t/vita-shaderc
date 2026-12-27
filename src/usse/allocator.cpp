#include "vita_shaderc/usse/allocator.hpp"

#include <algorithm>

#include "vita_shaderc/compiler.hpp"

namespace vsc::usse {

RegisterFile::RegisterFile() { for (Bank b : {Bank::Temp, Bank::Primary, Bank::Secondary}) reset(b); }

RegisterFile::Pool& RegisterFile::pool(Bank b) {
    if (b > Bank::Secondary) throw Error("internal error: this bank is not allocated");
    return pools[int(b)];
}
const RegisterFile::Pool& RegisterFile::pool(Bank b) const { return pools[int(b)]; }

void RegisterFile::reset(Bank b) {
    pool(b).used.assign(size_t(b == Bank::Secondary ? max_secondary : b == Bank::Temp ? max_temp : max_primary), 0);
}
void RegisterFile::reserve(Bank b, int first, int count) {
    Pool& p = pool(b);
    if (first + count > int(p.used.size())) throw OutOfRegisters{b == Bank::Secondary ? "secondary attributes" : "primary attributes"};
    for (int k = first; k < first + count; ++k) p.used[size_t(k)] = 1;
    p.top = std::max(p.top, first + count);
}

Reg RegisterFile::take(Bank b, int count, int parity, int limit) {
    Pool& p = pool(b);
    const int size = std::min(limit, int(p.used.size()));
    for (int k = 0; k + count <= size; ++k) {
        if ((k & 1) != (count > 1 ? 0 : parity < 0 ? k & 1 : parity)) continue;
        bool free = true;
        for (int c = 0; c < count && free; ++c) free = !p.used[size_t(k + c)];
        if (!free) continue;
        for (int c = 0; c < count; ++c) p.used[size_t(k + c)] = 1;
        p.top = std::max(p.top, k + count);
        return {b, k};
    }
    return {};
}
void RegisterFile::release(Reg r) {
    char& u = pool(r.bank).used.at(size_t(r.n));
    if (!u) throw Error("internal error: a register is released twice");
    u = 0;
}
bool RegisterFile::used(Reg r) const { return pool(r.bank).used.at(size_t(r.n)); }
void RegisterFile::expire_at(Reg r, int position) { ends.push_back({r, position}); }
void RegisterFile::extend(Reg r, int position) {
    for (auto& e : ends) if (e.first == r) { e.second = std::max(e.second, position); return; }
    throw Error("internal error: this register is not in use");
}
void RegisterFile::expire(int position) {
    for (size_t k = 0; k < ends.size();) {
        if (ends[k].second > position) { ++k; continue; }
        release(ends[k].first);
        ends[k] = ends.back();
        ends.pop_back();
    }
}
int RegisterFile::end_of(Reg r) const {
    for (const auto& e : ends) if (e.first == r) return e.second;
    return -1;
}
int RegisterFile::top(Bank b) const { return pool(b).top; }

} // namespace vsc::usse
