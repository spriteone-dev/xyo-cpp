#include "fp_proof.hpp"
#include <iostream>
#include <random>
using namespace saikyo;
void require(bool ok,const char* msg){if(!ok)throw std::runtime_error(msg);}
U canonical(U x){return ieee::is_nan(x)?ieee::nan:x;}
void same(const char* text,const char* expected,bool finite=false){
    Arena a;auto x=parse(a,text);fp::algebra::Simplify s(a,finite);auto got=s.run(x);auto want=parse(a,expected);
    if(got!=want)throw std::runtime_error(std::string("simplify: ")+text+" -> "+a.str(got)+", expected "+a.str(want));
}
int main(){auto check=[](const char* p,const char* q,bool finite,bool expected){Arena a;auto x=parse(a,p),y=parse(a,q);if(fp::algebra::prove(a,x,y,finite)!=expected)throw std::runtime_error(p);};
check("x+x","2*x",false,true);check("x*1","x",false,true);check("x-x","0",true,true);check("x-x","0",false,false);check("x+0","x",false,false);check("0*x","0",true,false);check("x^6","x^4*x^2",true,false);

same("x*1","x");same("x-0","x");same("x+x","2*x");same("(x+x)+(x+x)","4*x");
same("x-(-1*x)","2*x");same("(-1*x)-x","-2*x");same("(-1*x)*(-1*y)","x*y");
same("2*(4*x)","8*x");same("2+3*4","14");same("x-x","0",true);same("x+(-1*x)","0",true);
same("x*(0.5*2)","x");same("0.5*0.5","0.25");same("x-0.0","x");same("x*(2.0)","2*x");

// x-(-0.0) is x+0, NOT x: the rewrite must not fire. Evaluate both sides at x=-0.
{Arena a;auto e=parse(a,"x-(-0.0)");fp::algebra::Simplify sz(a,false);auto rw=sz.run(e);Input in{};in[0]=ieee::sign;require(a.eval(rw,in)==a.eval(e,in)&&a.eval(e,in)==0,"x-(-0) must keep exact signed-zero behavior");}

{Arena a;auto z=parse(a,"0*(0+-1)");fp::algebra::Simplify sz(a,false);auto folded=sz.run(z);Input zero{};require(a.eval(folded,zero)==ieee::sign,"constant folding must preserve negative zero");}

std::mt19937_64 rng(912);std::vector<U> edge{0,ieee::sign,1,ieee::sign|1,0x3ff0000000000000ULL,ieee::sign|0x3ff0000000000000ULL,0x0010000000000000ULL,0x7fefffffffffffffULL,ieee::inf,ieee::sign|ieee::inf,ieee::nan,ieee::sign|ieee::nan};
for(unsigned round=0;round<180;++round){Arena a;std::vector<Id> ids{a.v(0),a.v(1),a.v(2),a.v(3),a.c(0),a.c(1),a.c(2),a.c(-1),a.c(4),parse(a,"0.5"),parse(a,"0.1"),parse(a,"-0.0"),parse(a,"1e10")};
    for(unsigned i=0;i<9;++i){Id x=ids[rng()%ids.size()],y=ids[rng()%ids.size()];ids.push_back(a.make(Op(2+rng()%3),x,y));}
    Id original=ids.back();fp::algebra::Simplify s(a,false);Id rewritten=s.run(original);
    for(unsigned k=0;k<240;++k){Input in{};for(auto& v:in)v=k<edge.size()?edge[(k+round)%edge.size()]:rng();
        if(canonical(a.eval(original,in))!=canonical(a.eval(rewritten,in))){std::cerr<<"unsound round="<<round<<" k="<<k<<" expr="<<a.str(original)+" rewritten="<<a.str(rewritten)<<" in="<<std::hex<<in[0]<<" "<<in[1]<<" "<<in[2]<<" "<<in[3]<<" got="<<canonical(a.eval(original,in))<<" want="<<canonical(a.eval(rewritten,in))<<"\n";throw std::runtime_error("unsound exact simplification");}}
}

{
    Arena a;auto p=parse(a,"((x+x)+(x+x))*y"),q=parse(a,"(4*x)*y");auto r=fp::prove(a,p,q,false,1000,false,true);
    require(r.status==fp::Result::Proved&&r.method=="exact algebraic rewrite","nested exact rewrite was not proved before sampling/SAT");
}
{
    Arena a;auto p=parse(a,"((x+y)-(x-y))*((z+w)-(z-w))+((x+y)+(x-y))*((z+w)+(z-w))"),q=parse(a,"((z+w)+(z-w))*((y+x)-(y-x))+((z+w)-(z-w))*((y+x)+(y-x))");
    auto r=fp::prove(a,p,q,false,1000,true,true);require(r.status==fp::Result::Disproved,"final boss should be disproved");require(r.method=="edge-class concrete witness","final boss did not stop before SAT");require(r.work==0,"final boss reached SAT");
}
{
    // Decimal literals round once to nearest binary64. Scaling a subnormal
    // underflows, so this real-valued identity is false in binary64.
    Arena a;auto p=parse(a,"((x*0.5)*0.5)*4"),q=parse(a,"x");auto r=fp::prove(a,p,q,false,1000,true,true);
    require(r.status==fp::Result::Disproved,"subnormal scaling identity must fail");require(r.work==0,"witness should appear before SAT");require(r.witness[0]==1||r.witness[0]==(ieee::sign|1),"expected minimum subnormal witness");
}
{
    // Huge integers that are not exactly representable still fail fast.
    Arena a;bool rejected=false;try{parse(a,"9007199254740993");}catch(const std::invalid_argument&){rejected=true;}require(rejected,"inexact integer literal must be rejected");
    auto exactly=parse(a,"9007199254740992");require(ieee::integer_value(a.nodes[exactly].bits)==int64_t(9007199254740992LL),"exact integer literal changed value");
}
std::cout<<"Single-round algebra and exact pre-SAT checks passed\n";
}
