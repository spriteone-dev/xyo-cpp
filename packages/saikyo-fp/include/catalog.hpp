#pragma once
#include "analysis.hpp"

namespace saikyo::catalog {
namespace A=analysis;

// Schema variables are independent exact integers in a small bounded domain.
// A concrete match is admitted only when every matched subexpression is already
// certified to lie inside the corresponding schema variable domain. This makes
// a once-proved schema reusable without quantifying over expression shapes.
enum class Tier { positive64, positive3, positive4, nonnegative64, rounding53_mod4_r0, rounding53_mod4_r1, rounding53_mod4_r3 };
struct Spec { std::string name,left,right; Tier tier=Tier::positive64; };

inline A::Inputs tier_inputs(Tier t){
    if(t==Tier::rounding53_mod4_r0||t==Tier::rounding53_mod4_r1||t==Tier::rounding53_mod4_r3){
        I residue=t==Tier::rounding53_mod4_r0?0:t==Tier::rounding53_mod4_r1?1:3;
        A::Inputs d;for(auto& x:d)x=A::box(4,1000000000000LL,residue,4);return d;
    }
    if(t==Tier::positive3)return A::integer_inputs(3,64);
    if(t==Tier::positive4)return A::integer_inputs(4,64);
    return A::integer_inputs(t==Tier::positive64?1:0,64);
}

inline const std::vector<Spec>& specs(){
    static const std::vector<Spec> s=[]{
        std::vector<Spec> v={
        {"add-zero-right","x+0","x",Tier::nonnegative64},
        {"add-zero-left","0+x","x",Tier::nonnegative64},
        {"sub-zero","x-0","x",Tier::nonnegative64},
        {"mul-one-right","x*1","x",Tier::nonnegative64},
        {"mul-one-left","1*x","x",Tier::nonnegative64},
        {"mul-zero-right","x*0","0",Tier::nonnegative64},
        {"mul-zero-left","0*x","0",Tier::nonnegative64},
        {"sub-self","x-x","0",Tier::nonnegative64},

        {"triple-add","x+x+x","3*x",Tier::nonnegative64},
        {"quad-add","x+x+x+x","4*x",Tier::nonnegative64},
        {"one-plus-two-coeff","x+2*x","3*x",Tier::nonnegative64},
        {"one-plus-three-coeff","x+3*x","4*x",Tier::nonnegative64},
        {"one-plus-four-coeff","x+4*x","5*x",Tier::nonnegative64},
        {"two-plus-three-coeff","2*x+3*x","5*x",Tier::nonnegative64},
        {"two-plus-four-coeff","2*x+4*x","6*x",Tier::nonnegative64},
        {"two-plus-five-coeff","2*x+5*x","7*x",Tier::nonnegative64},
        {"three-plus-four-coeff","3*x+4*x","7*x",Tier::nonnegative64},
        {"three-plus-five-coeff","3*x+5*x","8*x",Tier::nonnegative64},
        {"four-plus-five-coeff","4*x+5*x","9*x",Tier::nonnegative64},
        {"two-minus-one-coeff","2*x-x","x",Tier::nonnegative64},
        {"three-minus-one-coeff","3*x-x","2*x",Tier::nonnegative64},
        {"three-minus-two-coeff","3*x-2*x","x",Tier::nonnegative64},
        {"four-minus-two-coeff","4*x-2*x","2*x",Tier::nonnegative64},
        {"four-minus-three-coeff","4*x-3*x","x",Tier::nonnegative64},
        {"five-minus-two-coeff","5*x-2*x","3*x",Tier::nonnegative64},
        {"five-minus-three-coeff","5*x-3*x","2*x",Tier::nonnegative64},
        {"five-minus-four-coeff","5*x-4*x","x",Tier::nonnegative64},

        {"add-one-one","(x+1)+1","x+2",Tier::nonnegative64},
        {"add-one-two","(x+1)+2","x+3",Tier::nonnegative64},
        {"add-one-three","(x+1)+3","x+4",Tier::nonnegative64},
        {"add-two-one","(x+2)+1","x+3",Tier::nonnegative64},
        {"add-two-two","(x+2)+2","x+4",Tier::nonnegative64},
        {"add-three-one","(x+3)+1","x+4",Tier::nonnegative64},
        {"add-three-three","(x+3)+3","x+6",Tier::nonnegative64},
        {"add-four-four","(x+4)+4","x+8",Tier::nonnegative64},
        {"add-one-negative-combine","(x-1)+3","x+2",Tier::nonnegative64},
        {"add-two-negative-combine","(x-2)+4","x+2",Tier::nonnegative64},
        {"sub-one-add-one","(x-1)+1","x",Tier::nonnegative64},
        {"sub-one-add-two","(x-1)+2","x+1",Tier::nonnegative64},
        {"add-one-sub-one","(x+1)-1","x",Tier::nonnegative64},
        {"add-two-sub-one","(x+2)-1","x+1",Tier::nonnegative64},
        {"add-two-sub-two","(x+2)-2","x",Tier::nonnegative64},
        {"sub-one-sub-one","(x-1)-1","x-2",Tier::nonnegative64},
        {"sub-one-sub-two","(x-1)-2","x-3",Tier::nonnegative64},
        {"sub-two-sub-one","(x-2)-1","x-3",Tier::nonnegative64},
        {"sub-two-sub-two","(x-2)-2","x-4",Tier::nonnegative64},

        {"mul-two-two","(x*2)*2","x*4",Tier::nonnegative64},
        {"mul-two-three","(x*2)*3","x*6",Tier::nonnegative64},
        {"mul-two-four","(x*2)*4","x*8",Tier::nonnegative64},
        {"mul-three-two","(x*3)*2","x*6",Tier::nonnegative64},
        {"mul-three-three","(x*3)*3","x*9",Tier::nonnegative64},
        {"mul-four-two","(x*4)*2","x*8",Tier::nonnegative64},

        {"factor-two-sum","2*x+2*y","2*(x+y)",Tier::nonnegative64},
        {"factor-three-sum","3*x+3*y","3*(x+y)",Tier::nonnegative64},
        {"factor-four-sum","4*x+4*y","4*(x+y)",Tier::nonnegative64},
        {"factor-two-diff","2*x-2*y","2*(x-y)",Tier::nonnegative64},
        {"factor-three-diff","3*x-3*y","3*(x-y)",Tier::nonnegative64},
        {"factor-product-sum","x*y+x*z","x*(y+z)"},
        {"factor-product-diff","x*y-x*z","x*(y-z)"},
        {"factor-product-self-add","x*y+x","x*(y+1)"},
        {"factor-product-self-sub","x*y-x","x*(y-1)"},
        {"factor-shared-right-sum","x*z+y*z","z*(x+y)"},
        {"factor-shared-right-diff","x*z-y*z","z*(x-y)"},
        {"factor-product-three-sum","x*y+x*z+x*w","x*(y+z+w)"},
        {"factor-product-three-pps","x*y+x*z-x*w","x*(y+z-w)"},
        {"factor-product-three-psp","x*y-x*z+x*w","x*(y-z+w)"},
        {"factor-three-linear","2*x+2*y+2*z","2*(x+y+z)",Tier::nonnegative64},

        {"cancel-add-left","(x+y)-x","y",Tier::nonnegative64},
        {"cancel-add-right","(x+y)-y","x",Tier::nonnegative64},
        {"cancel-sub-add","(x-y)+y","x",Tier::nonnegative64},
        {"cancel-nested-sub","x-(x-y)","y",Tier::nonnegative64},
        {"cancel-three-x","(x+y+z)-x","y+z",Tier::nonnegative64},
        {"cancel-three-y","(x+y+z)-y","x+z",Tier::nonnegative64},
        {"cancel-three-z","(x+y+z)-z","x+y",Tier::nonnegative64},
        {"cancel-add-add","(x+y)-(x+z)","y-z",Tier::nonnegative64},
        {"cancel-common-right","(x+z)-(y+z)","x-y",Tier::nonnegative64},

        {"const-add-one-one","(x+1)+(y+1)","x+y+2",Tier::nonnegative64},
        {"const-add-one-two","(x+1)+(y+2)","x+y+3",Tier::nonnegative64},
        {"const-sub-add-cancel","(x-1)+(y+1)","x+y",Tier::nonnegative64},
        {"const-sub-sub","(x-1)+(y-1)","x+y-2",Tier::nonnegative64},
        {"const-diff-one-one","(x+1)-(y+1)","x-y",Tier::nonnegative64},
        {"const-diff-two-one","(x+2)-(y+1)","x-y+1",Tier::nonnegative64},
        {"const-diff-sub-sub","(x-1)-(y-1)","x-y",Tier::nonnegative64},
        {"const-diff-sub-add","(x-1)-(y+1)","x-y-2",Tier::nonnegative64},

        {"square-plus-one","x*x+2*x+1","(x+1)*(x+1)"},
        {"square-minus-one","x*x-2*x+1","(x-1)*(x-1)"},
        {"square-plus-two","x*x+4*x+4","(x+2)*(x+2)"},
        {"square-minus-two","x*x-4*x+4","(x-2)*(x-2)",Tier::positive3},
        {"square-plus-three","x*x+6*x+9","(x+3)*(x+3)"},
        {"square-minus-three","x*x-6*x+9","(x-3)*(x-3)",Tier::positive4},
        {"factor-quadratic-plus","x*x+3*x+2","(x+1)*(x+2)"},
        {"factor-quadratic-minus","x*x-3*x+2","(x-1)*(x-2)",Tier::positive3},
        {"factor-quadratic-plus-six","x*x+5*x+6","(x+2)*(x+3)"},
        {"factor-quadratic-minus-six","x*x-5*x+6","(x-2)*(x-3)",Tier::positive4},
        {"square-plus-linear","x*x+2*x","x*(x+2)"},
        {"square-minus-linear","x*x-2*x","x*(x-2)"},
        {"square-plus-self","x*x+x","x*(x+1)"},
        {"square-minus-self","x*x-x","x*(x-1)"},
        {"square-plus-product","x*x+x*y","x*(x+y)"},
        {"square-minus-product","x*x-x*y","x*(x-y)"},
        {"product-plus-square","x*y+y*y","y*(x+y)"},
        {"product-minus-square","x*y-y*y","y*(x-y)"},
        {"sum-square","x*x+2*x*y+y*y","(x+y)*(x+y)"},
        {"difference-of-squares","x*x-y*y","(x+y)*(x-y)"},

        {"cube-plus-one","x*x*x+3*x*x+3*x+1","(x+1)*(x+1)*(x+1)"},
        {"cube-minus-one","x*x*x-3*x*x+3*x-1","(x-1)*(x-1)*(x-1)"},
        {"cube-plus-two","x*x*x+6*x*x+12*x+8","(x+2)*(x+2)*(x+2)"},
        {"cube-minus-two","x*x*x-6*x*x+12*x-8","(x-2)*(x-2)*(x-2)",Tier::positive3},
        {"cube-plus-square","x*x*x+x*x","x*x*(x+1)"},
        {"cube-minus-square","x*x*x-x*x","x*x*(x-1)"},
        {"fourth-power-square","x*x*x*x","(x*x)*(x*x)"},
        {"sixth-power-squares","x*x*x*x*x*x","(x*x)*(x*x)*(x*x)"},

        {"nested-product-add","x*y*z+x*z","x*z*(y+1)"},
        {"nested-product-add-y","x*y*z+y*z","y*z*(x+1)"},
        {"nested-product-add-xy","x*y*z+x*y","x*y*(z+1)"},
        {"nested-product-sub","x*y*z-x*z","x*z*(y-1)"},

        {"round53-add-one-r0","(x+9007199254740992)+1","x+9007199254740992",Tier::rounding53_mod4_r0},
        {"round53-add-one-r1","(x+9007199254740992)+1","x+9007199254740992",Tier::rounding53_mod4_r1},
        {"round53-add-one-r3","(x+9007199254740992)+1","x+9007199254740992",Tier::rounding53_mod4_r3},
        {"round53-sub-one-r0","(x+9007199254740992)-1","x+9007199254740992",Tier::rounding53_mod4_r0},
        {"round53-sub-one-r1","(x+9007199254740992)-1","x+9007199254740992",Tier::rounding53_mod4_r1},
        {"round53-sub-one-r3","(x+9007199254740992)-1","x+9007199254740992",Tier::rounding53_mod4_r3}
    };
        std::set<std::string> names;
        for(const auto& x:v)names.insert(x.name);
        auto add=[&](std::string name,std::string left,std::string right,Tier tier=Tier::positive64){
            if(names.insert(name).second)v.push_back({std::move(name),std::move(left),std::move(right),tier});
        };
        auto num=[](int x){return std::to_string(x);};
        auto linear=[&](int k){
            if(!k)return std::string("x");
            return std::string("x")+(k>0?"+":"-")+num(k>0?k:-k);
        };

        // Generated coefficient families. Keeping these as schemas avoids a
        // hand-written special case for every small exact integer coefficient.
        for(int a=1;a<=8;++a)for(int b=1;b<=8;++b){
            add("gen-coeff-add-"+num(a)+"-"+num(b),num(a)+"*x+"+num(b)+"*x",num(a+b)+"*x",Tier::nonnegative64);
            if(a>b)add("gen-coeff-sub-"+num(a)+"-"+num(b),num(a)+"*x-"+num(b)+"*x",num(a-b)+"*x",Tier::nonnegative64);
        }
        for(int c=1;c<=8;++c)for(int d=1;d<=8;++d){
            add("gen-const-pp-"+num(c)+"-"+num(d),"(x+"+num(c)+")+"+num(d),linear(c+d),Tier::nonnegative64);
            add("gen-const-pm-"+num(c)+"-"+num(d),"(x+"+num(c)+")-"+num(d),linear(c-d),Tier::nonnegative64);
            add("gen-const-mp-"+num(c)+"-"+num(d),"(x-"+num(c)+")+"+num(d),linear(d-c),Tier::nonnegative64);
            add("gen-const-mm-"+num(c)+"-"+num(d),"(x-"+num(c)+")-"+num(d),linear(-c-d),Tier::nonnegative64);
        }
        for(int c=2;c<=9;++c)for(int d=2;d<=9;++d)
            add("gen-mul-reassoc-"+num(c)+"-"+num(d),"(x*"+num(c)+")*"+num(d),"x*"+num(c*d),Tier::nonnegative64);
        for(int c=1;c<=8;++c){
            add("gen-factor-coeff-sum-"+num(c),num(c)+"*x+"+num(c)+"*y",num(c)+"*(x+y)",Tier::nonnegative64);
            add("gen-factor-coeff-diff-"+num(c),num(c)+"*x-"+num(c)+"*y",num(c)+"*(x-y)",Tier::nonnegative64);
        }
        for(int c=1;c<=6;++c)for(int d=c;d<=6;++d){
            int coefficient=c+d,constant=c*d;
            add("gen-quadratic-plus-"+num(c)+"-"+num(d),"x*x+"+num(coefficient)+"*x+"+num(constant),
                "(x+"+num(c)+")*(x+"+num(d)+")",Tier::nonnegative64);
        }
        add("gen-power-five","x*x*x*x*x","x*(x*x)*(x*x)",Tier::nonnegative64);
        add("gen-power-six","x*x*x*x*x*x","(x*x)*(x*x)*(x*x)",Tier::nonnegative64);
        add("gen-power-seven","x*x*x*x*x*x*x","x*(x*x)*(x*x)*(x*x)",Tier::nonnegative64);
        add("gen-power-eight","x*x*x*x*x*x*x*x","((x*x)*(x*x))*((x*x)*(x*x))",Tier::nonnegative64);
        return v;
    }();
    return s;
}

struct Compiled {
    const Spec* spec=nullptr;
    Arena arena;
    Id left=0,right=0;
    A::Inputs inputs;
    unsigned left_vars=0,right_vars=0;
};

inline unsigned expression_vars(const Arena& a,Id root){
    unsigned out=0;std::set<Id> seen;
    auto rec=[&](auto&& self,Id x)->void{
        if(!seen.insert(x).second)return;
        auto n=a.nodes[x];
        if(n.op==Op::var){out|=1u<<n.a;return;}
        if(n.op==Op::constant)return;
        self(self,n.a);self(self,n.b);
    };
    rec(rec,root);
    return out;
}

inline const std::vector<Compiled>& compiled(){
    static const auto* rules=[]{
        auto* out=new std::vector<Compiled>;
        out->reserve(specs().size());
        for(const auto& s:specs()){
            Compiled c;c.spec=&s;c.left=parse(c.arena,s.left);c.right=parse(c.arena,s.right);c.inputs=tier_inputs(s.tier);
            c.left_vars=expression_vars(c.arena,c.left);c.right_vars=expression_vars(c.arena,c.right);
            out->push_back(std::move(c));
        }
        return out;
    }();
    return *rules;
}

inline bool domain_subset(A::DomainFact a,A::DomainFact b){
    if(a.empty)return true;
    if(b.empty)return false;
    if(a.range.lo<b.range.lo||a.range.hi>b.range.hi)return false;
    if(b.congruence.modulus==1)return true;
    if(a.congruence.modulus==0)return b.contains(a.congruence.residue);
    if(b.congruence.modulus==0)return false;
    if(a.congruence.modulus%b.congruence.modulus!=0)return false;
    return A::mod(a.congruence.residue-b.congruence.residue,b.congruence.modulus)==0;
}

struct Match { std::array<Id,vars> expr{}; unsigned present=0; };

inline void match_collect(const Arena& pattern,Id p,const Arena& a,Id x,Match m,std::vector<Match>& out,unsigned depth=0){
    if(depth>32||out.size()>=16)return;
    auto pn=pattern.nodes[p];
    if(pn.op==Op::var){
        unsigned bit=1u<<pn.a;
        if(m.present&bit){
            if(m.expr[pn.a]==x)out.push_back(m);
            return;
        }
        m.expr[pn.a]=x;m.present|=bit;out.push_back(m);return;
    }
    if(x>=a.nodes.size())return;
    auto xn=a.nodes[x];
    if(pn.op!=xn.op)return;
    if(pn.op==Op::constant){
        if(pn.bits==xn.bits)out.push_back(m);
        return;
    }
    auto ordered=[&](Id pa,Id xa,Id pb,Id xb){
        std::vector<Match> left;
        match_collect(pattern,pa,a,xa,m,left,depth+1);
        for(const auto& lm:left)match_collect(pattern,pb,a,xb,lm,out,depth+1);
    };
    ordered(pn.a,xn.a,pn.b,xn.b);
    if(pn.op==Op::add||pn.op==Op::mul)ordered(pn.a,xn.b,pn.b,xn.a);
}

inline bool match_node(const Arena& pattern,Id p,const Arena& a,Id x,Match& m){
    std::vector<Match> matches;
    match_collect(pattern,p,a,x,Match{},matches);
    if(matches.empty())return false;
    m=matches.front();
    return true;
}

inline Id instantiate(Arena& a,const Arena& pattern,Id p,const Match& m){
    std::map<Id,Id> memo;
    auto rec=[&](auto&& self,Id x)->Id{
        if(auto it=memo.find(x);it!=memo.end())return it->second;
        auto n=pattern.nodes[x];Id out;
        if(n.op==Op::var)out=m.expr[n.a];
        else if(n.op==Op::constant)out=a.cb(n.bits);
        else out=a.make(n.op,self(self,n.a),self(self,n.b));
        memo[x]=out;return out;
    };
    return rec(rec,p);
}

inline Id replace_node(Arena& a,Id root,Id target,Id replacement){
    if(root==target)return replacement;
    if(a.leaf(root))return root;
    auto n=a.nodes[root];
    Id l=replace_node(a,n.a,target,replacement),r=replace_node(a,n.b,target,replacement);
    return a.make(n.op,l,r);
}

inline bool side_conditions(const Compiled& c,const Match& m,const A::State& state){
    for(unsigned v=0;v<vars;++v){
        if(!(c.left_vars&(1u<<v)))continue;
        Id x=m.expr[v];
        if(x>=state.facts.size())return false;
        const auto& fact=state.facts[x];
        if(!fact.value||!domain_subset(*fact.value,c.inputs[v]))return false;
        if(fact.value->contains(0)&&fact.may_negative_zero)return false;
    }
    return true;
}


inline Id copy_expression(Arena& dst,const Arena& src,Id root){
    std::map<Id,Id> memo;
    auto rec=[&](auto&& self,Id x)->Id{
        if(auto it=memo.find(x);it!=memo.end())return it->second;
        auto n=src.nodes[x];Id out;
        if(n.op==Op::var)out=dst.v(n.a);
        else if(n.op==Op::constant)out=dst.cb(n.bits);
        else out=dst.make(n.op,self(self,n.a),self(self,n.b));
        memo[x]=out;return out;
    };
    return rec(rec,root);
}

struct Application { Id candidate=0; const Compiled* rule=nullptr; };
struct Result {
    Id original=0,replacement=0;
    unsigned before=0,after=0,passes=0,applications=0;
    std::vector<std::string> rules;
    A::Certificate certificate;
    bool improved()const{return replacement!=original&&after<before;}
};

inline std::optional<Application> find(Arena& a,Id root,const A::Inputs& inputs,unsigned scan_limit=4096){
    // Analyze a freshly sliced arena. The user arena accumulates nodes discarded
    // by earlier rewrites; treating those unreachable nodes as constraints would
    // strengthen the input domain unsoundly.
    Arena work;
    Id work_root=copy_expression(work,a,root);
    A::Request request;request.inputs=inputs;request.left=work_root;request.right=work_root;
    auto state=A::analyze(work,request);
    if(state.infeasible)return {};
    std::vector<Id> nodes;std::set<Id> seen;
    auto collect=[&](auto&& self,Id x)->void{
        if(nodes.size()>=scan_limit||!seen.insert(x).second)return;
        nodes.push_back(x);
        if(work.leaf(x))return;
        auto n=work.nodes[x];self(self,n.a);self(self,n.b);
    };
    collect(collect,work_root);
    std::sort(nodes.begin(),nodes.end(),[&](Id p,Id q){return work.cost(p)>work.cost(q);});
    unsigned base=work.cost(work_root),best_cost=base;
    Id best_candidate=work_root;
    const Compiled* best_rule=nullptr;
    for(Id target:nodes){
        for(const auto& rule:compiled()){
            Match m;
            if(!match_node(rule.arena,rule.left,work,target,m))continue;
            if(!side_conditions(rule,m,state))continue;
            Id replacement=instantiate(work,rule.arena,rule.right,m);
            Id candidate=replace_node(work,work_root,target,replacement);
            unsigned candidate_cost=work.cost(candidate);
            if(candidate!=work_root&&candidate_cost<best_cost){
                best_cost=candidate_cost;
                best_candidate=candidate;
                best_rule=&rule;
            }
        }
    }
    if(!best_rule)return {};
    return Application{copy_expression(a,work,best_candidate),best_rule};
}

inline Result optimize(Arena& a,Id root,A::Inputs inputs,unsigned passes=32){
    Result out;out.original=root;out.replacement=root;out.before=a.cost(root);out.after=out.before;
    Id current=root;
    for(unsigned pass=0;pass<passes;++pass){
        auto app=find(a,current,inputs);
        if(!app)break;
        Id next=app->candidate;
        if(next==current||a.cost(next)>=a.cost(current))break;
        current=next;++out.passes;++out.applications;out.rules.push_back(app->rule->spec->name);
    }
    out.replacement=current;out.after=a.cost(current);
    out.certificate.request.left=root;out.certificate.request.right=current;out.certificate.request.inputs=inputs;
    return out;
}

inline A::Result validate_rule(const Compiled& c){
    A::Request r;r.left=c.left;r.right=c.right;r.inputs=c.inputs;r.passes=8;
    return A::prove(c.arena,r);
}

} // namespace saikyo::catalog
