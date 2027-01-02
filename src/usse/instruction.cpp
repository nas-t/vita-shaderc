#include "vita_shaderc/usse/instruction.hpp"

#include <algorithm>
#include <map>

namespace vsc::usse {

int unit(Reg r, int component) {
    switch (r.bank) {
    case Bank::Internal: return 1024 + 4 * r.n + component;
    case Bank::Predicate: return 2048 + r.n;
    default: return int(r.bank) * 256 + r.n;
    }
}

bool is_memory(Opcode o) { return o == Opcode::Sample || o == Opcode::Fetch; }
size_t work(const std::vector<Instruction>& c) {
    return size_t(std::count_if(c.begin(), c.end(), [](const Instruction& i) { return i.op != Opcode::Nop && i.op != Opcode::NopEnd && i.op != Opcode::Wait; }));
}
size_t expense(const std::vector<Instruction>& c) {
    auto time = [](const Instruction& i) { return size_t(i.op != Opcode::Nop && i.op != Opcode::NopEnd && i.op != Opcode::Wait && i.op != Opcode::Label); };
    size_t all = 0;
    for (const Instruction& i : c) all += time(i);
    std::vector<size_t> longest(c.size() + 1); // from here to the end
    std::map<int, size_t> labels;
    for (size_t k = c.size(); k-- > 0;) {
        size_t behind = longest[k + 1];
        if (c[k].op == Opcode::Label) labels[c[k].imm] = behind;
        if (c[k].op == Opcode::Branch) {
            const auto to = labels.find(c[k].imm);
            if (to == labels.end()) return 4 * all;
            behind = c[k].predicate ? std::max(behind, to->second) : to->second;
        }
        longest[k] = behind + time(c[k]);
    }
    return 3 * longest[0] + all;
}
bool ends_block(Opcode o) { return o >= Opcode::Branch; }
bool can_forbid_switch(Opcode o) { return !is_memory(o) && !(o >= Opcode::Test); }

Effects effects(const Instruction& i) {
    Effects e;
    auto tracked = [&](const Reg& r) {
        return r.valid() && r.bank != Bank::Constant && r.bank != Bank::Immediate && r.bank != Bank::Global && (r.bank != Bank::Secondary || i.secondary);
    };
    auto read = [&](const Reg& r) { if (tracked(r)) e.reads.push_back(unit(r)); };
    auto write = [&](const Reg& r) { if (tracked(r)) e.writes.push_back(unit(r)); };
    auto lane = [](const Operand& o, int k) {
        const bool second = o.lanes == Lanes::YY || (o.lanes == Lanes::XY && k) || (o.lanes == Lanes::YX && !k);
        return Reg{o.r.bank, (o.r.n & ~1) + second};
    };
    auto pairs = [&](int count) {
        for (int k = 0; k < 2; ++k) {
            if (!(i.mask >> k & 1)) continue;
            for (int s = 0; s < count; ++s) if (i.s[s].r.valid()) read(lane(i.s[s], k));
            write({i.d.bank, (i.d.n & ~1) + k});
        }
    };
    if (i.op == Opcode::Dual) {
        for (const Instruction& x : i.both) {
            const Effects o = effects(x);
            e.reads.insert(e.reads.end(), o.reads.begin(), o.reads.end());
            e.writes.insert(e.writes.end(), o.writes.begin(), o.writes.end());
        }
        for (int k = 0; k < 12; ++k) if (i.imm >> k & 1) e.writes.push_back(1024 + k);
        return e;
    }
    if (i.wide && i.half) {
        for (int k = 0; k < 4; ++k) {
            if (!(i.mask >> k & 1)) continue;
            for (int s = 0; s < (i.op == Opcode::Mad ? 3 : 2); ++s) {
                const Operand& o = i.s[s];
                if (o.pick[k] > 3) continue; // a number
                if (o.r.bank == Bank::Internal) e.reads.push_back(unit(o.r, o.pick[k])); // these keep 32 bits
                else read({o.r.bank, (o.r.n & ~1) + o.pick[k] / 2});
            }
        }
        if (i.d.bank == Bank::Internal) { for (int k = 0; k < 4; ++k) if (i.mask >> k & 1) e.writes.push_back(unit(i.d, k)); }
        else for (int w = 0; w < 2; ++w) {
            const int lanes = i.mask >> (2 * w) & 3;
            const Reg r{i.d.bank, (i.d.n & ~1) + w};
            if (lanes) write(r);
            if (i.keep && (lanes == 1 || lanes == 2)) read(r);
        }
        return e;
    }
    if (i.wide) {
        for (int k = 0; k < 4; ++k) {
            if (!(i.mask >> k & 1)) continue;
            for (int s = 0; s < (i.op == Opcode::Mad ? 3 : 2); ++s) {
                const Reg& r = i.s[s].r;
                if (i.s[s].pick[k] > 3) continue; // a number
                if (r.bank == Bank::Internal) e.reads.push_back(unit(r, i.s[s].pick[k]));
                else read({r.bank, (r.n & ~1) + i.s[s].pick[k]});
            }
            if (i.d.bank == Bank::Internal) e.writes.push_back(unit(i.d, k));
            else write({i.d.bank, (i.d.n & ~1) + k});
        }
        return e;
    }
    if (i.predicate) e.reads.push_back(unit({Bank::Predicate, i.predicate >= 5 ? i.predicate - 5 : i.predicate - 1}));
    switch (i.op) {
    case Opcode::Mad: pairs(3); break;
    case Opcode::Cmov:
        for (int k = 0; k < 2; ++k) {
            if (!(i.mask >> k & 1)) continue;
            read({i.s[0].r.bank, (i.s[0].r.n & ~1) + k}); // the tested lanes are fixed
            for (int s = 1; s < 3; ++s) read(lane(i.s[s], k));
            write({i.d.bank, (i.d.n & ~1) + k});
        }
        break;
    case Opcode::Mul: case Opcode::Add: case Opcode::Frc: case Opcode::Dsx: case Opcode::Dsy: case Opcode::Min: case Opcode::Max: pairs(2); break;
    case Opcode::MovPair: pairs(1); break;
    case Opcode::Rcp: case Opcode::Rsq: case Opcode::Log: case Opcode::Exp: case Opcode::Mov: case Opcode::Unpack:
        if (i.s[0].r.bank == Bank::Internal) e.reads.push_back(unit(i.s[0].r, i.s[0].pick[0]));
        else read(i.s[0].r);
        write(i.d);
        if (i.op == Opcode::Unpack && i.mask == 3) write({i.d.bank, i.d.n + 1});
        break;
    case Opcode::Pack:
        read(i.s[0].r);
        if (i.mask == 3) read(i.s[1].r);
        else if (i.imm) read(i.d); // the other parts stay
        write(i.d);
        break;
    case Opcode::And: case Opcode::Or: case Opcode::Xor: case Opcode::Shl: case Opcode::Shr: case Opcode::Asr:
        read(i.s[0].r);
        read(i.s[1].r);
        write(i.d);
        break;
    case Opcode::Imad: case Opcode::Imad16:
        for (const Operand& s : i.s) read(s.r);
        write(i.d);
        break;
    case Opcode::LoadInternal: case Opcode::PackHalf:
        if (i.op == Opcode::LoadInternal && i.half) {
            for (int k = 0; k < 4; ++k) if (i.mask >> k & 1) { read({i.s[0].r.bank, i.s[0].r.n + k / 2}); e.writes.push_back(unit(i.d, k)); }
            break;
        }
        for (int k = 0; k < 4; ++k) {
            if (!(i.mask >> k & 1)) continue;
            if (i.s[0].r.bank == Bank::Internal) e.reads.push_back(unit(i.s[0].r, i.sel[k]));
            else { const Reg& p = i.s[i.sel[k] >> 1].r; read({p.bank, (p.n & ~1) + (i.sel[k] & 1)}); }
            if (i.op == Opcode::LoadInternal) { if (i.d.bank == Bank::Internal) e.writes.push_back(unit(i.d, k)); else write({i.d.bank, (i.d.n & ~1) + k}); }
        }
        if (i.op == Opcode::PackHalf && ((i.mask & 3) == 1 || (i.mask & 3) == 2)) read(i.d); // the other half stays
        if (i.op == Opcode::PackHalf && ((i.mask & 12) == 4 || (i.mask & 12) == 8)) read({i.d.bank, i.d.n + 1});
        if (i.op == Opcode::PackHalf) { if (i.mask & 3) write(i.d); if (i.mask & 12) write({i.d.bank, i.d.n + 1}); }
        break;
    case Opcode::Dot:
        for (int k = 0; k < i.dims; ++k) {
            if (i.s[0].r.bank == Bank::Internal) e.reads.push_back(unit(i.s[0].r, i.sel[k]));
            else read({i.s[0].r.bank, (i.s[0].r.n & ~1) + i.sel[k]});
            if (k < 3 || !i.one) e.reads.push_back(unit(i.s[1].r, k));
        }
        if (i.d.bank == Bank::Internal) { for (int k = 0; k < 4; ++k) if (i.mask >> k & 1) e.writes.push_back(unit(i.d, k)); }
        else write(i.d);
        break;
    case Opcode::Sample:
        for (int k = 0; k < i.dims; ++k) read({i.s[0].r.bank, i.s[0].r.n + k});
        for (int k = 0; k < (i.lod == 3 ? 4 : i.lod ? 1 : 0); ++k) read({i.s[2].r.bank, i.s[2].r.n + k});
        for (int k = 0; k < (i.gather ? 16 : i.half ? 2 : 4); ++k) write({i.d.bank, i.d.n + k});
        break;
    case Opcode::Fetch:
        read(i.s[1].r);
        for (int k = 0; k < i.imm; ++k) write({i.d.bank, i.d.n + k});
        break;
    case Opcode::Test: case Opcode::TestFace:
        read(i.s[0].r);
        if (i.op == Opcode::Test) {
            read(i.s[1].r);
            // Measured: the other word of the pair gets its own result. It counts as lost, so its operands are not read.
            if (i.larger.valid()) for (int k = 0; k < 2; ++k) write({i.larger.bank, (i.larger.n & ~1) + k});
        }
        e.writes.push_back(unit(i.d));
        break;
    case Opcode::TestBits: case Opcode::TestLess:
        read(i.s[0].r);
        read(i.s[1].r);
        e.writes.push_back(unit(i.d));
        break;
    case Opcode::Depth: read(i.s[0].r); break;
    default: break;
    }
    // Where the predicate is false, the old value stays.
    if (i.predicate) e.reads.insert(e.reads.end(), e.writes.begin(), e.writes.end());
    // Internal registers do not survive these.
    if (is_memory(i.op) || i.op == Opcode::Wait || i.op == Opcode::Test || i.op == Opcode::TestBits || i.op == Opcode::TestLess || i.op == Opcode::TestFace)
        for (int k = 0; k < 12; ++k) e.writes.push_back(1024 + k);
    return e;
}

} // namespace vsc::usse
