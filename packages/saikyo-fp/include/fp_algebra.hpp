#pragma once
#include "engine.hpp"
#include <unordered_map>
namespace saikyo::fp::algebra {
// A proof rule for expressions containing at most one rounded operation on
// each side. Real polynomial equality then implies equal RNE results except
// for special values and the sign of exact zero. Partition input classes to
// prove those separately, without enumerating mantissas or exponents.
enum class Class {Positive, Negative, PositiveZero, NegativeZero, PositiveInf, NegativeInf, NaN};
inline bool negative(Class c){return c==Class::Negative||c==Class::NegativeZero||c==Class::NegativeInf;}
inline bool zero(Class c){return c==Class::PositiveZero||c==Class::NegativeZero;}
inline bool infinity(Class c){return c==Class::PositiveInf||c==Class::NegativeInf;}
inline Class flip(Class c){switch(c){case Class::Positive:return Class::Negative;case Class::Negative:return Class::Positive;case Class::PositiveZero:return Class::NegativeZero;case Class::NegativeZero:return Class::PositiveZero;case Class::PositiveInf:return Class::NegativeInf;case Class::NegativeInf:return Class::PositiveInf;default:return c;}}
inline Class inf(bool sign){return sign?Class::NegativeInf:Class::PositiveInf;}
struct Out {Class special=Class::Positive;bool finite=true,negative_zero=false;};
inline Out output(Op op,Class a,Class b=Class::Positive){
    if(op==Op::var||op==Op::constant){if(a==Class::NaN||infinity(a))return {a,false,false};return {Class::Positive,true,a==Class::NegativeZero};}
    if(a==Class::NaN||b==Class::NaN)return {Class::NaN,false,false};
    if(op==Op::sub)b=flip(b);
    if(op==Op::mul){if((infinity(a)&&zero(b))||(infinity(b)&&zero(a)))return {Class::NaN,false,false};if(infinity(a)||infinity(b))return {inf(negative(a)!=negative(b)),false,false};return {Class::Positive,true,(zero(a)||zero(b))&&(negative(a)!=negative(b))};}
    if(infinity(a)&&infinity(b)&&negative(a)!=negative(b))return {Class::NaN,false,false};
    if(infinity(a)||infinity(b))return {infinity(a)?a:b,false,false};
    return {Class::Positive,true,a==Class::NegativeZero&&b==Class::NegativeZero};
}
// Bitwise-exact pre-SAT simplification. Unlike real algebraic rearrangement,
// every unconditional rewrite here preserves IEEE binary64 behavior for all
// input classes (canonical NaN, infinities, subnormals, and both zero signs).
// The few finite-only cancellations are guarded by the finite flag. Multiplication
// by a nonzero power of two is exact scaling, multiplication by -1 is exact
// sign inversion, and subtraction is addition with an inverted second sign.
struct Simplified {Id left,right;unsigned rewrites=0;};
struct Simplify {
    Arena& a;bool finite;unsigned rewrites=0;std::unordered_map<Id,Id> memo;
    explicit Simplify(Arena& a_,bool finite_=false):a(a_),finite(finite_){}
    static bool constant(const Arena& g,Id x,int64_t& c){const auto& n=g.nodes[x];if(n.op!=Op::constant)return false;auto v=ieee::integer_value(n.bits);if(!v)return false;c=*v;return true;}
    static bool power_scale(int64_t c){if(!c)return false;uint64_t m=c<0?uint64_t(-I(c)):uint64_t(c);return std::has_single_bit(m);}
    std::optional<Id> negated(Id x)const{const auto& n=a.nodes[x];if(n.op!=Op::mul)return std::nullopt;int64_t c=0;
        if(constant(a,n.a,c)&&c==-1)return n.b;
        if(constant(a,n.b,c)&&c==-1)return n.a;
        return std::nullopt;}
    std::optional<Id> step(Id x){
        const auto n=a.nodes[x];if(a.leaf(x))return std::nullopt;
        bool aconst=a.nodes[n.a].op==Op::constant,bconst=a.nodes[n.b].op==Op::constant;
        if(aconst&&bconst){U actual=n.op==Op::add?ieee::add(a.nodes[n.a].bits,a.nodes[n.b].bits):n.op==Op::sub?ieee::sub(a.nodes[n.a].bits,a.nodes[n.b].bits):ieee::mul(a.nodes[n.a].bits,a.nodes[n.b].bits);if(ieee::finite(actual))return a.cb(actual);return std::nullopt;}
        if(finite&&n.op==Op::sub&&n.a==n.b&&a.leaf(n.a))return a.c(0);
        if(n.op==Op::add&&n.a==n.b)return a.mul(a.c(2),n.a);
        if(finite&&n.op==Op::add){
            if(auto u=negated(n.a);u&&*u==n.b&&a.leaf(n.b))return a.c(0);
            if(auto u=negated(n.b);u&&*u==n.a&&a.leaf(n.a))return a.c(0);
        }
        if(n.op==Op::add){
            if(auto u=negated(n.a))return a.sub(n.b,*u);
            if(auto u=negated(n.b))return a.sub(n.a,*u);
        }
        if(n.op==Op::sub){
            if(bconst&&!a.nodes[n.b].bits)return n.a;
            if(auto u=negated(n.b))return a.add(n.a,*u);
            if(auto u=negated(n.a);u&&*u==n.b)return a.mul(a.c(2),n.a);
        }
        if(n.op==Op::mul){
            if(auto u=negated(n.a)){if(auto v=negated(n.b))return a.mul(*u,*v);}
            for(unsigned side=0;side<2;++side){Id cx=side?n.b:n.a,other=side?n.a:n.b;int64_t c=0;
                if(!constant(a,cx,c)||!power_scale(c))continue;
                if(c==1)return other;
                const auto inner=a.nodes[other];if(inner.op!=Op::mul)continue;
                for(unsigned inside=0;inside<2;++inside){Id icx=inside?inner.b:inner.a,rest=inside?inner.a:inner.b;int64_t ic=0;
                    if(!constant(a,icx,ic)||!power_scale(ic))continue;
                    I product=I(c)*ic;if(mag(product)>(I{1}<<53))continue;
                    return a.mul(a.c(int64_t(product)),rest);
                }
            }
        }
        return std::nullopt;
    }
    Id run(Id x){
        if(auto it=memo.find(x);it!=memo.end())return it->second;
        const auto n=a.nodes[x];if(a.leaf(x))return memo[x]=x;
        Id cur=a.make(n.op,run(n.a),run(n.b));
        for(;;){auto next=step(cur);if(!next)break;cur=*next;++rewrites;}
        return memo[x]=cur;
    }
};
inline Simplified simplify(Arena& a,Id p,Id q,bool finite=false){Simplify s(a,finite);Id x=s.run(p),y=s.run(q);return {x,y,s.rewrites};}
inline bool prove(const Arena& a,Id p,Id q,bool finite){
    auto simple=[&](Id i){const auto& n=a.nodes[i];return a.leaf(i)||(a.leaf(n.a)&&a.leaf(n.b));};
    if(!simple(p)||!simple(q))return false;
    std::array<bool,vars> used{};
    auto polynomial=[&](auto&& self,Id i)->std::optional<Poly>{auto n=a.nodes[i];if(n.op==Op::var){used[n.a]=true;Monomial m{};m[n.a]=1;return Poly{{m,1}};}if(n.op==Op::constant){auto iv=ieee::integer_value(n.bits);if(!iv)return std::nullopt;Poly v;if(*iv)v[{}]=*iv;return v;}auto l=self(self,n.a),r=self(self,n.b);return l&&r?combine(n.op,*l,*r):std::nullopt;};
    auto l=polynomial(polynomial,p),r=polynomial(polynomial,q);if(!l||!r||*l!=*r)return false;
    std::array<Class,vars> classes{};
    auto leaf=[&](Id i){auto n=a.nodes[i];if(n.op==Op::var)return classes[n.a];U b=n.bits;if(ieee::zero(b))return (b&ieee::sign)?Class::NegativeZero:Class::PositiveZero;return (b&ieee::sign)?Class::Negative:Class::Positive;};
    auto root=[&](Id i){auto n=a.nodes[i];return a.leaf(i)?output(n.op,leaf(i)):output(n.op,leaf(n.a),leaf(n.b));};
    auto verify=[&](auto&& self,unsigned i)->bool{if(i==vars){auto x=root(p),y=root(q);return x.finite==y.finite&&(x.finite?x.negative_zero==y.negative_zero:x.special==y.special);}if(!used[i])return self(self,i+1);for(unsigned k=0;k<(finite?4u:7u);++k){classes[i]=Class(k);if(!self(self,i+1))return false;}return true;};
    return verify(verify,0);
}
}
