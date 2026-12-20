#include "induction.hpp"
#include <cmath>
#include <cstdio>

int main() {
    using namespace saikyo;
    using induction::Test;
    using induction::certify;
    using recurrence::Interval;
    constexpr auto lim = recurrence::exact_limit;
    int failures = 0;
    auto check = [&](bool ok) { if (!ok) ++failures; };
    auto contains = [](Interval b, I x) { return b.lo <= x && x <= b.hi; };
    check(!certify({1,0}, {1,1}, {0,1}, Test::trips));
    check(!certify({0,0}, {1,1}, {-1,1}, Test::trips));
    check(!certify({lim,lim}, {1,1}, {1,1}, Test::trips));
    check(!certify({0,0}, {-lim,lim}, {1,lim}, Test::trips));
    check(!certify({0,1}, {0,2}, {1,2}, Test::at_most));
    check(!certify({-1,0}, {1,1}, {1,2}, Test::square_at_most));
    // The last taken test is exact but the next one might not be.
    check(!certify({1,1}, {1,1}, {lim,lim}, Test::square_at_most));
    auto z = certify({lim,lim}, {lim,lim}, {0,0}, Test::trips);
    check(z && !z->body && z->exit.lo == lim && z->max_iterations == 0);
    auto many = certify({-lim,-lim}, {2,2}, {lim,lim}, Test::trips);
    check(many && many->body && many->body->hi == lim-2 && many->exit.lo == lim);
    for (int lo = -5; lo <= 5; ++lo) for (int a = -3; a <= 3; ++a)
        for (int b = a; b <= 3; ++b) for (int hi = 0; hi <= 10; ++hi) {
            const auto c = certify({lo, lo+2}, {a,b}, {hi/2,hi}, Test::trips);
            if (!c) { ++failures; continue; }
            for (int k = 0; k <= hi; ++k) {
                for (int x = lo + k*a; x <= lo+2 + k*b; ++x) {
                    check(contains(c->head,x));
                    if (k < hi) check(c->body && contains(*c->body,x));
                    if (k >= hi/2) check(contains(c->exit,x));
                }
            }
        }
    for (Test t : {Test::at_most, Test::square_at_most})
        for (int bound = -2; bound <= 100; ++bound) for (int a = 1; a <= 5; ++a) {
            const auto c = certify({0,3}, {a,a+2}, {-2,bound}, t);
            if (!c) { ++failures; continue; }
            for (int x0 = 0; x0 <= 3; ++x0) for (int step = a; step <= a+2; ++step) {
                for (int k = 0, x = x0; ; ++k, x += step) {
                    check(contains(c->head,x) && contains(c->exit,x) && k <= c->max_iterations);
                    if ((t == Test::at_most ? x : x*x) > bound) break;
                    check(c->body && contains(*c->body,x));
                }
            }
        }
    using induction::certify_product_sum;
    check(!certify_product_sum({-lim,-lim}, {lim,lim}, {2,2}, {1,1})); // product, even if sum fits
    check(!certify_product_sum({lim-1,lim-1}, {-2,2}, {1,1}, {2,2})); // possible large prefix
    check(!certify_product_sum({0,0}, {-1,1}, {0,0}, {1,5}));
    check(!certify_product_sum({0,0}, {0,0}, {-2,0}, {1,5}));
    auto wide = certify_product_sum({0,0}, {0,32767}, {0,32767}, {2,65536});
    check(wide && wide->head.hi == I(32767)*32767*65536);
    for (int x=-5; x<=5; ++x) for (int y=-5; y<=5; ++y) {
        const auto c = certify_product_sum({-2,2}, {x,x+1}, {y,y+1}, {0,6});
        if (!c) { check((x<0 && y<=0 && y>=-1) || (y<0 && x<=0 && x>=-1)); continue; }
        for (int k=0; k<=6; ++k) for (int u=x; u<=x+1; ++u) for (int v=y; v<=y+1; ++v)
            for (int s=-2; s<=2; ++s) check(contains(c->exit, s+k*u*v));
    }
    using induction::certify_progression;
    check(!certify_progression(1, 0, 1, 0, 4));
    check(!certify_progression(-lim, 3, 1, 0, 0));
    check(!certify_progression(1, lim, 2, 0, 3));
    check(!certify_progression(1, 1, 0, 0, 0));
    check(!certify_progression(1, 1, 1, -1, 0));
    check(!certify_progression(1, 1, 1, 0, -1));
    for (int step=-6; step<=6; ++step) for (int n=1; n<=10; ++n)
        for (int s=1; s<=7; ++s) for (int b : {0, 1, 37}) for (int d=0; d<=13; ++d) {
            auto p = certify_progression(step, n, s, b, d);
            if (!p) { ++failures; continue; }
            const I span = (n-1)*step;
            check(p->first.lo + std::min(I(0),span) == 0);
            check((p->first.hi + 1 + std::max(I(0),span)) * s + b > lim);
            if (d) check(p->stride >= 0 && p->stride < d);
            for (I first : {p->first.lo, p->first.lo + 5, p->first.hi}) {
                I r = first*s + b;
                if (d) r %= d;
                for (int i=0; i<n; ++i) {
                    I expected = (first + i*step)*s + b;
                    check(expected >= 0 && expected <= lim && r == (d ? expected%d : expected));
                    r += p->stride;
                    if (d && r >= d) r -= d;
                }
            }
        }
    using induction::certify_quotient;
    using induction::Rounding;
    constexpr I cap = I(1) << 50;
    for (auto mode : {Rounding::floor, Rounding::ceil, Rounding::nearest}) {
        check(!certify_quotient({-1,0}, 3, mode));
        check(!certify_quotient({2,1}, 3, mode));
        check(!certify_quotient({0,1}, 0, mode));
        check(!certify_quotient({0,cap-2}, 3, mode));
        auto probed = [&](I d) {
            auto c = certify_quotient({0,cap-d}, d, mode);
            if (!c) { ++failures; return; }
            auto verify = [&](I n) {
                if (n < 0 || n > cap - d) return;
                const I a = n + c->bias;
                const I result = c->reciprocal ? (a * c->reciprocal) >> (64 + c->shift) : a >> c->shift;
                const double x = double(n) / double(d);
                const double rounded = mode == Rounding::floor ? std::floor(x) :
                    mode == Rounding::ceil ? std::ceil(x) : x < 0.5 ? 0.0 : std::floor(x + 0.5);
                check(contains(c->quotient, result) && double(result) == rounded);
            };
            for (int n = 0; n < 512; ++n) verify(n);
            for (I k : {I(0), I(1), (cap-d)/d/2, (cap-d)/d-1, (cap-d)/d})
                for (int j = -2; j <= 2; ++j) {
                    verify(k*d+j);
                    verify(k*d+d/2+j);
                }
            verify(cap-d);
        };
        for (int d = 1; d <= 512; ++d) probed(d);
        for (int bit = 10; bit < 50; ++bit)
            for (int delta = -1; delta <= 1; ++delta) probed((I(1) << bit) + delta);
        probed(cap);
    }
    using induction::certify_divisibility;
    check(!certify_divisibility({0,1}, {0,7}));
    check(!certify_divisibility({-1,1}, {1,7}));
    check(!certify_divisibility({0,lim}, {1,2049}));
    check(!certify_divisibility({0,lim+1}, {1,1}));
    check(!certify_divisibility({1,0}, {1,2}));
    const auto divisibility = certify_divisibility({0,lim}, {1,2048});
    if (!divisibility) ++failures;
    else for (uint64_t d=1; d<=2048; ++d) {
        const auto m = divisibility->multiplier(d);
        auto test = [&](uint64_t n) { check((n*m <= m-1) == (n%d == 0)); };
        for (uint64_t n=0; n<4096; ++n) test(n);
        for (I k : {I(1), lim/d/2, lim/d})
            for (I n=k*d-2; n<=k*d+2; ++n) if (n>=0 && n<=lim) test(uint64_t(n));
        test(uint64_t(lim));
    }
    using induction::certify_residue;
    check(!certify_residue({-1,1}, {1,1}, {0,0}, 7));
    check(!certify_residue({0,0}, {2,2}, {0,0}, lim)); // later products can round
    check(!certify_residue({0,0}, {1,1}, {0,0}, 0));
    check(!certify_residue({0,lim}, {1,1}, {0,1}, 5));
    check(!certify_residue({0,0}, {1,1}, {-1,0}, 3));
    auto residue = [&](I d) {
        const auto c = certify_residue({0,lim}, {1,1}, {0,0}, d);
        if (!c) { ++failures; return; }
        auto reduce = [&](I n) {
            const I r = c->reciprocal ? n - ((n * c->reciprocal) >> (64 + c->shift)) * d
                                      : n & (d - 1);
            check(r == n % d && contains(c->residue,r));
        };
        for (I n=0; n<1024; ++n) reduce(n);
        for (I k : {I(1), (lim/d)/2, lim/d})
            for (I n=k*d-2; n<=k*d+2; ++n) if (n>=0 && n<=lim) reduce(n);
        reduce(lim);
    };
    for (int d=1; d<=512; ++d) residue(d);
    for (int k=10; k<=53; ++k) {
        const I m = I(1)<<k;
        residue(m-1);
        residue(m);
        if (m<lim) residue(m+1);
    }
    std::printf("induction: %d failures\n", failures);
    return failures != 0;
}
