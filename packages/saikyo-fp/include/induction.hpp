#pragma once
#include "recurrence.hpp"
#include <optional>

// Exact binary64 range certificates for a projection x <- x + step. Neither
// the rest of the state nor the reason for an early exit has to be polynomial.
// All operands are integral, zero is +0, and rounding is nearest-even. The
// caller must establish the domains and exactly one update per taken trip.
namespace saikyo::induction {
using recurrence::Interval;
enum class Test { trips, at_most, square_at_most };
struct Certificate {
    Interval head;                    // every test, including the final one
    std::optional<Interval> body;       // before the update, taken trips only
    Interval exit;                    // includes zero-trip executions
    I max_iterations;
};

inline bool valid(Interval a) noexcept {
    return a.lo <= a.hi && recurrence::exact(a);
}

// x <- (x * scale + bias) % modulus. All three inputs may vary in
// nonnegative integer boxes. head also covers the first, unreduced input.
// For a power of two, a zero reciprocal denotes a mask (modulus - 1).
struct ResidueCertificate {
    Interval head, dividend, residue;
    uint64_t reciprocal;
    unsigned shift;
};
inline std::optional<ResidueCertificate> certify_residue(Interval start, Interval scale,
                                                         Interval bias, I modulus) noexcept {
    if (!valid(start) || !valid(scale) || !valid(bias) || start.lo < 0 || scale.lo < 0 ||
        bias.lo < 0 || modulus < 1 || modulus > recurrence::exact_limit) return {};
    const Interval head{0, std::max(start.hi, modulus - 1)};
    const Interval dividend{bias.lo, head.hi * scale.hi + bias.hi};
    // No cancellation: the unrounded product is also bounded by the sum.
    if (!valid(dividend)) return {};
    ResidueCertificate c{head, dividend, {0, std::min(modulus - 1, dividend.hi)}, 0, 0};
    if ((modulus & (modulus - 1)) == 0) return c;
    // With s=floor(log2 d), the reciprocal ceil(2^(64+s)/d) fits a word.
    // For a dividend n <= 2^53, n*d < 2^(64+s), so rounding the reciprocal
    // up introduces less than 1/d error, even at the last integer before a
    // multiple. The floor of mulhi(n, reciprocal) >> s is exactly n / d.
    while ((I(1) << (c.shift + 1)) <= modulus) ++c.shift;
    const I unit = I(1) << (64 + c.shift);
    c.reciprocal = uint64_t((unit + modulus - 1) / modulus);
    return c;
}

// Strength reduction for the index sequence (x * scale + bias) [% period],
// where x advances by step. A zero period means no remainder operation.
// `first` is the admissible interval for x at the FIRST ACCESS (not the
// preheader); the caller separately guards any update before/after accesses.
struct ProgressionCertificate {
    Interval first;
    I stride; // signed for linear accesses; in [0, period) otherwise
};
inline std::optional<ProgressionCertificate> certify_progression(
    I step, I trips, I scale, I bias, I period) noexcept {
    constexpr I cap = recurrence::exact_limit;
    if (step < -cap || step > cap || trips < 1 || trips > cap || scale < 1 || scale > cap ||
        bias < 0 || bias > cap || period < 0 || period > cap) return {};
    // Monotone x, nonnegative product, no cancellation. Guarding both ends
    // makes the original product, addition and every intermediate x exact.
    const I span = (trips - 1) * step;
    const Interval first{std::max(I(0), -span), (cap - bias) / scale - std::max(I(0), span)};
    if (first.lo > first.hi) return {};
    I stride = trips == 1 ? 0 : step * scale;
    if (period) {
        // After the initial remainder, one addition and at most one
        // subtraction suffice even for descending or multi-period steps.
        stride %= period;
        if (stride < 0) stride += period;
    }
    return ProgressionCertificate{first, stride};
}

// A nonnegative integer quotient rounded after binary64 division. Away
// from an exact threshold, n/d is at least 1/(2d) from a half-integer or
// integer. With u=2^-53 and n+d <= 2^50, the division and even a subsequent
// rounded +0.5 together err by at most u*((2+u)*n+d/2)/d < 1/(2d).
// Thresholds themselves are representable exactly; nearest ties go up (JS).
// Thus the rounded value equals floor((n + bias) / d), using integer bias.
enum class Rounding { floor, ceil, nearest };
struct QuotientCertificate {
    Interval quotient;
    I bias;
    uint64_t reciprocal;  // 0 denotes a direct right shift
    unsigned shift;
};
inline std::optional<QuotientCertificate> certify_quotient(Interval n, I d, Rounding mode) noexcept {
    if (!valid(n) || n.lo < 0 || d < 1 || d > (I(1) << 50) || n.hi + d > (I(1) << 50)) return {};
    I bias;
    switch (mode) {
        case Rounding::floor: bias = 0; break;
        case Rounding::ceil: bias = d - 1; break;
        case Rounding::nearest: bias = d / 2; break;
        default: return {};
    }
    auto p = certify_residue({n.lo + bias, n.hi + bias}, {1,1}, {0,0}, d);
    if (!p) return {};
    unsigned shift = p->shift;
    if (!p->reciprocal) while ((I(1) << shift) < d) ++shift;
    return QuotientCertificate{{(n.lo + bias) / d, (n.hi + bias) / d}, bias, p->reciprocal, shift};
}

// For n >= 0 and d > 0, certify a low-word multiplication test for n % d == 0.
// B=2^64, m=ceil(B/d), e=m*d-B. Write n=q*d+r. Since n*e < B,
// n*m mod B = r*m+q*e = (r*B+n*e)/d < B. This is < m iff r=0.
// d=1 encodes m=B as zero; the unsigned <= m-1 test still works.
struct DivisibilityCertificate {
    Interval dividend, divisor;
    static constexpr uint64_t multiplier(uint64_t d) noexcept { return UINT64_MAX / d + uint64_t(1); }
};
inline std::optional<DivisibilityCertificate> certify_divisibility(Interval dividend,
                                                                  Interval divisor) noexcept {
    if (!valid(dividend) || !valid(divisor) || dividend.lo < 0 || divisor.lo < 1 ||
        dividend.hi * (divisor.hi - 1) >= (I(1) << 64)) return {};
    return DivisibilityCertificate{dividend, divisor};
}

// For a counted loop 'bound' is the actual (nonnegative) trip count. For
// guarded loops the body implies x <= bound or x*x <= bound, respectively.
// Additional exits may shorten these guarded loops arbitrarily. 'step' and
// the RHS of a test may vary independently within their boxes on each trip.
inline std::optional<Certificate> certify(Interval start, Interval step,
                                          Interval bound, Test test) noexcept {
    if (!valid(start) || !valid(step) || !valid(bound)) return {};
    // I is signed 128-bit. All products below have magnitude <= 2^108;
    // unlike the source additions, these are proof arithmetic only.
    if (test == Test::trips) {
        if (bound.lo < 0) return {};
        auto after = [&](I first, I last) -> Interval {
            return {start.lo + step.lo * (step.lo < 0 ? last : first),
                    start.hi + step.hi * (step.hi > 0 ? last : first)};
        };
        auto head = after(0, bound.hi);
        if (!valid(head)) return {};
        Certificate c{head, {}, after(bound.lo, bound.hi), bound.hi};
        if (bound.hi) c.body = after(0, bound.hi - 1);
        return c;
    }
    if (step.lo <= 0) return {};
    I last = bound.hi;
    if (test == Test::square_at_most) {
        if (start.lo < 0) return {};
        // Integer floor sqrt, never infer a guard from a rounded FP sqrt.
        I lo = 0, hi = recurrence::exact_limit;
        while (lo < hi) {
            const I mid = lo + (hi - lo + 1) / 2;
            if (mid * mid <= last) lo = mid;
            else hi = mid - 1;
        }
        last = last < 0 ? -1 : lo;
    } else if (test != Test::at_most) return {};
    Certificate c{start, {}, start, 0};
    if (start.lo <= last) {
        c.max_iterations = (last - start.lo) / step.lo + 1;
        c.body = Interval{start.lo, last};
        c.head.hi = std::max(start.hi, last + step.hi);
        c.exit = c.head;
    }
    if (!valid(c.head)) return {};
    // Induction: at every reachable head the test itself is exact, so
    // a true test implies x <= last. The update then preserves the head
    // invariant. This also covers a failing very first or very last test.
    if (test == Test::square_at_most && c.head.hi * c.head.hi > recurrence::exact_limit)
        return {};
    return c;
}

// Each trip may read different operands (e.g. two independent array loads).
// Prove both the unrounded product and every prefix sum, not just the exit.
inline std::optional<Certificate> certify_product_sum(Interval start, Interval a, Interval b,
                                                       Interval trips) noexcept {
    if (!valid(a) || !valid(b)) return {};
    auto zero = [](Interval x) { return x.lo <= 0 && x.hi >= 0; };
    if ((a.lo < 0 && zero(b)) || (b.lo < 0 && zero(a))) return {}; // possible -0
    const auto products = {a.lo*b.lo, a.lo*b.hi, a.hi*b.lo, a.hi*b.hi};
    return certify(start, {std::min(products), std::max(products)}, trips, Test::trips);
}
} // namespace saikyo::induction
