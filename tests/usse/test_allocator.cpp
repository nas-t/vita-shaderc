#include "check.hpp"
#include "vita_shaderc/usse/allocator.hpp"

using namespace vsc::usse;

TEST(usse, "registers are given out and taken back") {
    RegisterFile f;
    const Reg a = f.take(Bank::Temp, 1, 1), b = f.take(Bank::Temp, 4), c = f.take(Bank::Temp, 1, 0);
    CHECK_EQUAL(a.n & 1, 1);
    CHECK_EQUAL(b.n & 1, 0);
    CHECK_EQUAL(c.n & 1, 0);
    CHECK(c.n < b.n || c.n >= b.n + 4);
    f.expire_at(a, 5);
    f.expire(5);
    f.expire(6);
    CHECK(!f.used(a));
    CHECK(f.used(b));
    CHECK(!f.take(Bank::Temp, 4, -1, 6).valid());
}

TEST(usse, "a full register file says so") {
    RegisterFile f;
    int n = 0;
    while (f.take(Bank::Temp, 1).valid()) ++n;
    CHECK(n > 32 && n <= max_temp);
}
