#pragma once
#include "fp_symbolic.hpp"
#include "engine.hpp"
#include "fp_algebra.hpp"
#include <chrono>
#include <random>
namespace saikyo::fp {
struct Result {enum Status {Proved,Disproved,Unknown} status=Unknown;std::string method;Input witness{};U left=0,right=0,work=0,conflicts=0,clauses=0,samples=0,rewrites=0;double math_ms=0,build_ms=0,solve_ms=0,rup_ms=0;};
inline U canon(U x){return ieee::is_nan(x)?ieee::nan:x;}
inline Result prove(const Arena& g,Id p,Id q,bool finite=false,U budget=50000000,bool sample=true,bool math=true){
    Result r;Arena work=g;
    if(math){auto t=std::chrono::steady_clock::now();auto simplified=algebra::simplify(work,p,q,finite);p=simplified.left;q=simplified.right;r.rewrites=simplified.rewrites;
        if(p==q){r.status=Result::Proved;r.method=r.rewrites?"exact algebraic rewrite":"structural equality";r.math_ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t).count();return r;}
        bool ok=algebra::prove(work,p,q,finite);r.math_ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t).count();if(ok){r.status=Result::Proved;r.method="single-round polynomial + IEEE class partition";return r;}}
    struct Eval {
        const Arena& a;std::vector<U> v;explicit Eval(const Arena& a_):a(a_){}
        std::pair<U,U> operator()(Id p,Id q,const Input& in){Id hi=std::max(p,q);if(v.size()<=hi)v.resize(hi+1);
            for(Id i=0;i<=hi;++i){const auto n=a.nodes[i];U x=0;switch(n.op){case Op::var:x=in[n.a];break;case Op::constant:x=n.bits;break;default:{U l=v[n.a],h=v[n.b];x=n.op==Op::add?ieee::add(l,h):n.op==Op::sub?ieee::sub(l,h):ieee::mul(l,h);break;}}v[i]=x;}return {v[p],v[q]};}
    } evaluate(work);
    auto check=[&](const Input& in){auto [aa,bb]=evaluate(p,q,in);U a=canon(aa),b=canon(bb);if(a==b)return false;r.status=Result::Disproved;r.witness=in;r.left=a;r.right=b;return true;};
    if(sample){
        const U one=0x3ff0000000000000ULL,two=0x4000000000000000ULL,three=0x4008000000000000ULL,maxfin=0x7fefffffffffffffULL,minnorm=0x0010000000000000ULL,roughly11=0x3ff199999999999aULL,pow52=0x4330000000000000ULL;
        std::vector<U> edge{0,ieee::sign,one,ieee::sign|one,two,ieee::sign|two,three,ieee::sign|three,1,ieee::sign|1,minnorm,ieee::sign|minnorm,maxfin,ieee::sign|maxfin,roughly11,ieee::sign|roughly11,pow52,ieee::sign|pow52};
        if(!finite){edge.push_back(ieee::inf);edge.push_back(ieee::sign|ieee::inf);edge.push_back(ieee::nan);edge.push_back(ieee::sign|ieee::nan);}
        std::array<bool,vars> need{};auto mark=[&](auto&& self,Id x)->void{const auto n=work.nodes[x];if(n.op==Op::var)need[n.a]=true;if(!work.leaf(x)){self(self,n.a);self(self,n.b);}};mark(mark,p);mark(mark,q);
        std::vector<unsigned> active;for(unsigned i=0;i<vars;++i)if(need[i])active.push_back(i);
        U total=1;for(size_t i=0;i<active.size();++i){if(total>250000/edge.size()){total=0;break;}total*=edge.size();}
        if(total&&total<=250000){for(U index=0;index<total;++index){Input in{};U rest=index;for(unsigned variable:active){in[variable]=edge[rest%edge.size()];rest/=edge.size();}++r.samples;if(check(in)){r.method="edge-class concrete witness";return r;}}}
        std::mt19937_64 rng(41);for(unsigned i=0;i<512;++i){Input in{};for(unsigned j=0;j<vars;++j){if(i<128){int64_t small=int64_t(rng()%17)-8;in[j]=ieee::from_int(small);}else{in[j]=rng();if(finite&&(in[j]&ieee::abs)>=ieee::inf)in[j]=ieee::from_int(int64_t(rng()%17)-8);}}++r.samples;if(check(in)){r.method="concrete witness";return r;}}}
    try {auto now=[](){return std::chrono::steady_clock::now();};auto elapsed=[](auto a,auto b){return std::chrono::duration<double,std::milli>(b-a).count();};auto start=now();word::Cnf cn;Float f(cn);std::array<Bits,vars> in;std::vector<Bits> memo(work.nodes.size());
        auto visit=[&](auto&& self,Id i)->Bits {if(!memo.at(i).empty())return memo[i];auto n=work.nodes[i];Bits b;if(n.op==Op::var){auto& v=in[n.a];if(v.empty()){for(unsigned k=0;k<64;++k)v.push_back(cn.c.s.var());if(finite)cn.c.s.add({-f.eq(f.slice(v,52,11),f.c(11,2047))});}b=v;}else if(n.op==Op::constant)b=f.c(64,n.bits);else{auto a=self(self,n.a),c=self(self,n.b);b=n.op==Op::add?f.plus(a,c):n.op==Op::sub?f.minus(a,c):f.mul(a,c);}return memo[i]=b;};
        auto a=f.canonical(visit(visit,p)),b=f.canonical(visit(visit,q));cn.c.s.add({-f.eq(a,b)});r.build_ms=elapsed(start,now());cn.c.s.budget=budget;start=now();auto s=cn.c.s.solve();r.solve_ms=elapsed(start,now());r.work=cn.c.s.work;r.conflicts=cn.c.s.conflicts;r.clauses=cn.c.s.clauses.size();
        if(s==sat::Solver::UNSAT){start=now();bool ok=cn.c.s.verify_unsat_fast();r.rup_ms=elapsed(start,now());r.method=ok?"CNF + RUP":"RUP budget or verification failure";if(ok)r.status=Result::Proved;}
        else if(s==sat::Solver::SAT){Input model{};for(unsigned j=0;j<vars;++j)for(unsigned k=0;k<in[j].size();++k)if(cn.c.s.lit(in[j][k])>0)model[j]|=U{1}<<k;r.method="SAT witness replay";if(!check(model))r.method="SAT witness failed replay";}
        else r.method="SAT budget";
    }catch(const word::Limit&){r.method="circuit gate budget";}return r;
}
}
