#pragma once
#include "spectrum.hpp"
#include <cmath>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <utility>
namespace saikyo::ieee {
using U=uint64_t; using W=__uint128_t; using I=__int128_t;
constexpr U sign=U{1}<<63, inf=spectrum::inf, nan=inf|(U{1}<<51), abs=sign-1;
inline bool is_nan(U x){return (x&abs)>inf;}
inline U add(U a,U b){
    if(is_nan(a)||is_nan(b))return nan;
    U x=a&abs,y=b&abs;
    if(x==inf||y==inf){if(x==inf&&y==inf&&((a^b)&sign))return nan;return x==inf?a:b;}
    if(!x&&!y)return (a&b)&sign;
    if(!x)return b;
    if(!y)return a;
    auto p=spectrum::decode(x),q=spectrum::decode(y);
    if(p.e<q.e){std::swap(p,q);std::swap(a,b);}
    const int d=p.e-q.e;
    // The smaller operand is < 1/128 of the larger operand's ULP, even at a binade boundary.
    if(d>60)return a;
    I m=I(p.m<<d),n=I(q.m);
    if(a&sign)m=-m;
    if(b&sign)n=-n;
    I s=m+n;
    return (s<0?sign:0)|spectrum::round({W(s<0?-s:s),q.e});
}
inline U sub(U a,U b){return add(a,b^sign);}
inline U mul(U a,U b){
    if(is_nan(a)||is_nan(b))return nan;
    const U s=(a^b)&sign,x=a&abs,y=b&abs;
    if(x==inf||y==inf)return (!x||!y)?nan:s|inf;
    return s|spectrum::round(spectrum::product(x,y));
}
inline U from_int(int64_t k,int q=0){return (k<0?sign:0)|spectrum::round({W(k<0?-I(k):I(k)),q});}
inline bool equal(U a,U b){return !is_nan(a)&&!is_nan(b)&&a==b;}
}
namespace saikyo::ieee {
// Exact numeric extraction for finite binary64 constants. Constants in the
// expression arenas are always finite; these helpers never round.
inline bool finite(U x){return (x&abs)<inf;}
inline bool zero(U x){return !(x&abs);}
inline bool negative_zero(U x){return x==sign;}
// Exact integer value when finite, integral, and inside int64 range.
inline std::optional<int64_t> integer_value(U bits){
    if(!finite(bits))return std::nullopt;
    double v;std::memcpy(&v,&bits,8);
    if(std::trunc(v)!=v)return std::nullopt;
    if(v>=9223372036854775808.0||v<=-9223372036854775808.0)return std::nullopt;
    return int64_t(v);
}
// Exact dyadic decomposition value=m*2^q with m in int64 (|m|<=2^53).
inline std::optional<std::pair<int64_t,int>> dyadic_value(U bits){
    if(!finite(bits))return std::nullopt;
    U a=bits&abs;if(!a)return std::pair{int64_t{0},0};
    auto d=spectrum::decode(a);
    int64_t m=int64_t(d.m);
    if(bits&sign)m=-m;
    return std::pair{m,d.e};
}
}
