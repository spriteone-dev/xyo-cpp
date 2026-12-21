#include "saikyo_api.hpp"
#include <iostream>
#include <random>
using namespace saikyo;
namespace A=analysis; namespace SO=superopt;
void check(bool b,const char* why){if(!b)throw std::runtime_error(why);}
Input point(int64_t x,int64_t y=0,int64_t z=0,int64_t w=0){return {ieee::from_int(x),ieee::from_int(y),ieee::from_int(z),ieee::from_int(w)};}
U native(const Arena& a,Id root,const Input& in){std::vector<double> v(root+1);for(Id i=0;i<=root;++i){auto n=a.nodes[i];switch(n.op){case Op::var:v[i]=std::bit_cast<double>(in[n.a]);break;case Op::constant:v[i]=std::bit_cast<double>(n.bits);break;case Op::add:v[i]=v[n.a]+v[n.b];break;case Op::sub:v[i]=v[n.a]-v[n.b];break;case Op::mul:v[i]=v[n.a]*v[n.b];break;}}return std::bit_cast<U>(v[root]);}
A::Request req(Id root,int64_t lo,int64_t hi){A::Request r;r.left=r.right=root;r.inputs=A::integer_inputs(lo,hi);return r;}
int main(){
    {
        Arena a;Id root=parse(a,"(x+y)-x");auto r=req(root,1,20);auto out=api::superoptimize_expression(a,r);
        check(out.status==SO::Status::improved&&out.after==0&&a.str(out.replacement)=="y","cancellation search");
        check(out.optimal&&saturation::replay(a,out.certificate.request),"cancellation certificate");
        for(int x=1;x<=20;++x)for(int y=1;y<=20;++y)check(native(a,root,point(x,y))==native(a,out.replacement,point(x,y)),"cancellation bits");
    }
    {
        Arena a;Id root=parse(a,"x*x+2*x+1");auto r=req(root,1,20);auto out=api::superoptimize_expression(a,r);
        check(out.status==SO::Status::improved&&out.after==2&&a.str(out.replacement)=="((x+1)*(x+1))","square search");
        check(out.optimal&&saturation::replay(a,out.certificate.request),"square certificate");
        check(out.stats.fingerprint_matches==1&&out.stats.proofs==1,"fingerprint gate");
    }
    {
        Arena a;auto x=a.v(0);auto base=a.add(x,a.c(9007199254740992LL));auto root=a.add(base,a.c(1));
        auto r=req(root,0,0);r.inputs[0]=A::box(0,1000000000000LL,0,4);auto out=api::superoptimize_expression(a,r);
        check(out.status==SO::Status::improved&&out.replacement==base&&out.after==1,"rounding-aware search");
        check(out.optimal&&saturation::replay(a,out.certificate.request),"rounding certificate");
        for(int64_t x=0;x<10000;x+=4)check(native(a,root,point(x))==native(a,out.replacement,point(x)),"rounding bits");
    }
    {
        Arena a;Id root=parse(a,"x+1");auto r=req(root,1,20);auto out=api::superoptimize_expression(a,r);
        check(out.status==SO::Status::optimal&&out.replacement==root&&out.optimal,"optimal original");
    }
    {
        Arena a;Id root=parse(a,"(x+y)-x");auto r=req(root,1,20);r.assumptions={{root,A::box(1,20)}};
        SO::Limits lim;lim.max_cost=1;auto out=api::superoptimize_expression(a,r,lim);
        check(!out.optimal,"path assumptions are not fingerprint-complete");
    }
    {
        Arena a;Id root=parse(a,"x*x+2*x+1");auto r=req(root,1,20);
        SO::Limits lim;lim.mode=SO::Mode::stochastic;lim.stochastic_iterations=5000;lim.stochastic_target_cost=2;
        auto out=api::superoptimize_expression(a,r,lim);
        check(out.status==SO::Status::improved&&out.after==2&&a.str(out.replacement)=="((x+1)*(x+1))","stochastic square search");
        check(!out.optimal&&saturation::replay(a,out.certificate.request),"stochastic certificate");
        check(out.stats.stochastic_iterations&&out.stats.stochastic_accepted&&out.stats.fingerprint_matches,"stochastic statistics");
    }
    {
        Arena a;auto x=a.v(0);auto base=a.add(x,a.c(9007199254740992LL));auto root=a.add(base,a.c(1));
        auto r=req(root,0,0);r.inputs[0]=A::box(0,1000000000000LL,0,4);
        SO::Limits lim;lim.mode=SO::Mode::stochastic;lim.stochastic_iterations=5000;lim.stochastic_target_cost=1;
        auto out=api::superoptimize_expression(a,r,lim);
        check(out.status==SO::Status::improved&&out.replacement==base&&out.after==1,"stochastic rounding-aware search");
        check(saturation::replay(a,out.certificate.request),"stochastic rounding certificate");
        for(int64_t x=0;x<10000;x+=4)check(native(a,root,point(x))==native(a,out.replacement,point(x)),"stochastic rounding bits");
    }
    std::cout<<"superopt checks passed\n";
}
