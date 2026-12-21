#include "saikyo_api.hpp"
#include <iostream>
#include <random>
using namespace saikyo;
namespace A=analysis; namespace C=catalog;
void check(bool b,const char* why){if(!b)throw std::runtime_error(why);}
Input point(int64_t x,int64_t y=0,int64_t z=0,int64_t w=0){return {ieee::from_int(x),ieee::from_int(y),ieee::from_int(z),ieee::from_int(w)};}
U native(const Arena& a,Id root,const Input& in){std::vector<double> v(root+1);for(Id i=0;i<=root;++i){auto n=a.nodes[i];switch(n.op){case Op::var:v[i]=std::bit_cast<double>(in[n.a]);break;case Op::constant:v[i]=std::bit_cast<double>(n.bits);break;case Op::add:v[i]=v[n.a]+v[n.b];break;case Op::sub:v[i]=v[n.a]-v[n.b];break;case Op::mul:v[i]=v[n.a]*v[n.b];break;}}return std::bit_cast<U>(v[root]);}
A::Inputs positive(){return A::integer_inputs(1,64);}
int main(){
    check(C::compiled().size()>=500,"catalog size");
    for(const auto& rule:C::compiled()){
        check((rule.right_vars&~rule.left_vars)==0,"catalog RHS variable outside LHS");
        auto proof=C::validate_rule(rule);
        check(proof.status==Proof::proved,(std::string("catalog schema proof: ")+rule.spec->name).c_str());
    }
    {
        Arena a;Id root=parse(a,"x*x+2*x+1");auto out=C::optimize(a,root,positive());
        check(out.improved()&&out.after==2&&a.str(out.replacement)=="((x+1)*(x+1))","catalog square");
        check(out.rules.size()==1&&out.rules[0]=="square-plus-one","catalog rule report");
        check(saturation::replay(a,out.certificate.request),"catalog square certificate");
        for(int x=1;x<=64;++x)check(native(a,root,point(x))==native(a,out.replacement,point(x)),"catalog square bits");
    }
    {
        Arena a;Id root=parse(a,"x*y+x*z");auto out=C::optimize(a,root,positive());
        check(out.improved()&&out.after==2&&a.str(out.replacement)=="(x*(y+z))","catalog factoring");
        check(saturation::replay(a,out.certificate.request),"catalog factoring certificate");
    }
    {
        Arena a;Id root=parse(a,"(x+y)-x");auto out=C::optimize(a,root,positive());
        check(out.improved()&&out.after==0&&a.str(out.replacement)=="y","catalog cancellation");
    }
    {
        Arena a;Id root=parse(a,"((x+1)+2)+3");auto out=C::optimize(a,root,positive());
        check(out.improved()&&out.after==1&&a.str(out.replacement)=="(x+6)","catalog cascading constants");
        check(out.rules.size()>=2,"catalog cascading rule count");
    }
    {
        Arena a;Id root=parse(a,"(x+9007199254740992)+1");auto in=A::integer_inputs(0,0);in[0]=A::box(4,1000000000000LL,0,4);
        auto out=C::optimize(a,root,in);
        check(out.improved()&&a.str(out.replacement)=="(x+9007199254740992)","catalog rounding");
        check(saturation::replay(a,out.certificate.request),"catalog rounding certificate");
        for(int64_t x=4;x<10000;x+=4)check(native(a,root,point(x))==native(a,out.replacement,point(x)),"catalog rounding bits");
    }
    {
        Arena a;Id root=parse(a,"(x+9007199254740992)+1");auto in=A::integer_inputs(0,0);in[0]=A::box(2,1000000000000LL,2,4);
        auto out=C::optimize(a,root,in);
        check(!out.improved(),"catalog rounding residue side condition");
    }
    {
        Arena a;Id root=parse(a,"(x-y)+0");auto in=A::integer_inputs(0,64);
        auto out=C::optimize(a,root,in);
        check(!out.improved(),"negative-zero side condition");
    }
    {
        Arena a;Id root=parse(a,"x*x-3*x+2");auto in=A::integer_inputs(3,64);
        auto out=C::optimize(a,root,in);
        check(out.improved()&&a.str(out.replacement)=="((x-1)*(x-2))","positive restricted quadratic");
    }
    {
        Arena a;Id root=parse(a,"x*x-3*x+2");auto in=A::integer_inputs(1,64);
        auto out=C::optimize(a,root,in);
        bool forbidden=a.str(out.replacement)=="((x-1)*(x-2))";
        check(!forbidden,"signed-zero schema must not apply at x=1");
    }
    {
        Arena a;Id root=parse(a,"x*y-x*z");auto in=A::integer_inputs(0,64);
        auto out=C::optimize(a,root,in);
        check(!out.improved(),"zero multiplication side condition");
    }
    {
        Arena a;Id root=parse(a,"7*x+8*x");auto out=C::optimize(a,root,positive());
        check(out.improved()&&out.after==1&&a.str(out.replacement)=="(x*15)","generated coefficient schema");
        check(saturation::replay(a,out.certificate.request),"generated coefficient certificate");
    }
    {
        Arena a;Id root=parse(a,"x*x+9*x+20");auto out=C::optimize(a,root,positive());
        check(out.improved()&&a.str(out.replacement)=="((x+4)*(x+5))","generated quadratic schema");
    }
    {
        Arena a;Id root=parse(a,"x*x*x*x*x*x*x*x");auto out=C::optimize(a,root,positive());
        check(out.improved()&&out.after==3,"generated power schema");
    }
    {
        std::mt19937_64 rng(123456);
        for(int tc=0;tc<200;++tc){
            Arena a;std::vector<Id> pool{a.v(0),a.v(1),a.c(0),a.c(1),a.c(2),a.c(3)};
            std::uniform_int_distribution<int> leaf(0,int(pool.size()-1)),opick(0,2),width(2,5);
            int n=width(rng);
            for(int i=0;i<n;++i){
                auto x=pool[leaf(rng)%pool.size()],y=pool[leaf(rng)%pool.size()];
                int op=opick(rng);pool.push_back(op==0?a.add(x,y):op==1?a.sub(x,y):a.mul(x,y));
            }
            Id root=pool.back();auto in=A::integer_inputs(tc%2?0:1,64);
            auto out=C::optimize(a,root,in,8);
            if(!out.improved())continue;
            for(int x:{0,1,2,3,17,64})for(int y:{0,1,2,5,31,64}){
                if(!in[0].contains(x)||!in[1].contains(y))continue;
                Input v=point(x,y);
                check(a.eval(root,v)==a.eval(out.replacement,v),"catalog randomized bitwise equality");
            }
        }
    }
    std::cout<<"catalog checks passed\n";
}
