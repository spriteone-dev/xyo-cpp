#pragma once
#include "saturation.hpp"

namespace saikyo::superopt {
namespace A = analysis;

// Automatic superoptimization over the same binary64 expression language as
// Arena. The enumerative mode generates candidates in DAG-cost order; the
// stochastic mode mutates candidates with simulated-annealing-style acceptance.
// In both modes concrete fingerprints are only a necessary-condition filter,
// and admission requires an exact reduced-product proof in the input domain.
enum class Mode { enumerative, stochastic };
struct Limits {
    std::optional<unsigned> max_cost; // default: original DAG cost - 1
    unsigned samples=19;
    size_t nodes=4096;
    U pair_budget=200000;
    bool seed_constants=true;
    bool include_negative_one=false;
    U sat_budget=0;
    Mode mode=Mode::enumerative;
    U stochastic_iterations=20000;
    uint64_t stochastic_seed=0x5a1700deULL;
    double initial_temperature=8.0;
    unsigned mutation_depth=3;
    unsigned stochastic_target_cost=0;
};
struct Statistics {
    unsigned leaves=0,generated=0,activated=0,fingerprint_matches=0,proofs=0,rejected_proofs=0;
    U pair_checks=0,fingerprint_evals=0;
    U stochastic_iterations=0,stochastic_accepted=0,stochastic_restarts=0;
    bool truncated=false;
};
enum class Status { improved, optimal, incomplete };
struct Result {
    Status status=Status::incomplete;
    Id original=0,replacement=0;
    unsigned before=0,after=0;
    A::Certificate certificate;
    Statistics stats;
    bool optimal=false;
};

namespace detail {
inline uint64_t splitmix(uint64_t& s) {
    s += 0x9e3779b97f4a7c15ULL;
    uint64_t z=s;
    z=(z^(z>>30))*0xbf58476d1ce4e5b9ULL;
    z=(z^(z>>27))*0x94d049bb133111ebULL;
    return z^(z>>31);
}
inline double exp_negative(double x) {
    // Deterministic IEEE arithmetic approximation of exp(-x), avoiding
    // platform-dependent libm implementations in reproducible search tests.
    if(x>=40.0)return 0.0;
    double sum=1.0,term=1.0;
    for(unsigned n=1;n<=100;++n) {
        term*=x/double(n);
        sum+=term;
    }
    return 1.0/sum;
}
inline std::vector<Input> sample_inputs(const A::Inputs& domains,unsigned count) {
    if(count<3||count>64)throw std::invalid_argument("superopt sample count");
    std::vector<Input> out;
    out.reserve(count);
    for(const auto& d:domains)if(d.empty)return out;
    uint64_t seed=0x51e571a7b0b5f00dULL;
    for(unsigned s=0;s<count;++s) {
        Input in{};
        for(unsigned v=0;v<vars;++v) {
            auto d=domains[v];
            I lo=d.range.lo,hi=d.range.hi,m=d.congruence.modulus;
            I value=lo;
            if(m==0) value=d.congruence.residue;
            else {
                I n=(hi-lo)/m+1;
                if(s==1)value=hi;
                else if(s==2)value=lo+(n/2)*m;
                else if(s>=3) {
                    W bits=(W(splitmix(seed))<<64)|W(splitmix(seed));
                    value=lo+I(bits%W(n))*m;
                }
            }
            if(value< -(I{1}<<53)||value>(I{1}<<53))throw std::invalid_argument("sample outside exact integer range");
            in[v]=ieee::from_int(int64_t(value));
        }
        out.push_back(in);
    }
    return out;
}
} // namespace detail

class Search {
    Arena& arena_;
    const std::vector<Input>& inputs_;
    size_t samples_;
    unsigned max_cost_;
    Limits lim_;
    Statistics stats_;
    std::vector<unsigned> costs_;
    std::vector<unsigned char> cost_ready_,queued_,active_;
    std::vector<std::vector<U>> fingerprints_;
    std::vector<Id> active_nodes_;
    std::vector<std::vector<Id>> levels_;

    void ensure(Id i) {
        if(costs_.size()<=i) {
            size_t n=std::max<size_t>(arena_.nodes.size(),i+1);
            costs_.resize(n);
            cost_ready_.resize(n);
            queued_.resize(n);
            active_.resize(n);
            fingerprints_.resize(n);
        }
    }
    unsigned cost(Id root) {
        ensure(root);
        if(cost_ready_[root])return costs_[root];
        std::set<Id> seen;
        auto walk=[&](auto&& self,Id x)->void {
            if(arena_.leaf(x)||!seen.insert(x).second)return;
            self(self,arena_.nodes[x].a);
            self(self,arena_.nodes[x].b);
        };
        walk(walk,root);
        costs_[root]=unsigned(seen.size());
        cost_ready_[root]=1;
        return costs_[root];
    }
    const std::vector<U>& fingerprint(Id root) {
        ensure(root);
        auto& out=fingerprints_[root];
        if(!out.empty())return out;
        auto n=arena_.nodes[root];
        out.assign(samples_,0);
        if(n.op==Op::var) {
            for(size_t i=0;i<samples_;++i)out[i]=inputs_[i][n.a];
        } else if(n.op==Op::constant) {
            for(size_t i=0;i<samples_;++i)out[i]=n.bits;
        } else {
            const auto& x=fingerprint(n.a);
            const auto& y=fingerprint(n.b);
            for(size_t i=0;i<samples_;++i) {
                out[i]=n.op==Op::add?ieee::add(x[i],y[i]):n.op==Op::sub?ieee::sub(x[i],y[i]):ieee::mul(x[i],y[i]);
                ++stats_.fingerprint_evals;
            }
        }
        return out;
    }
    void consider(Op op,Id x,Id y) {
        if(stats_.pair_checks>=lim_.pair_budget) {
            stats_.truncated=true;
            return;
        }
        ++stats_.pair_checks;
        // Even with perfect sub-DAG sharing, a new root needs one more node
        // than the larger operand DAG. Do not materialize impossible nodes:
        // arena growth itself is part of the deterministic resource budget.
        if(std::max(cost(x),cost(y))+1>max_cost_)return;
        if(arena_.nodes.size()>=lim_.nodes) {
            stats_.truncated=true;
            return;
        }
        Id z=arena_.make(op,x,y);
        ensure(z);
        if(queued_[z])return;
        unsigned c=cost(z);
        if(c>max_cost_)return;
        queued_[z]=1;
        levels_[c].push_back(z);
        ++stats_.generated;
    }
public:
    Search(Arena& arena,const std::vector<Input>& inputs,unsigned max_cost,Limits lim)
        :arena_(arena),inputs_(inputs),samples_(inputs.size()),max_cost_(max_cost),lim_(lim) {
        if(!lim.nodes||lim.nodes>65536||lim.pair_budget>20000000)throw std::invalid_argument("superopt resource limits");
        levels_.resize(max_cost+1);
    }
    const Statistics& statistics()const{return stats_;}
    Statistics& mutable_stats(){return stats_;}
    void seed(Id leaf) {
        ensure(leaf);
        if(queued_[leaf])return;
        queued_[leaf]=1;
        levels_[0].push_back(leaf);
        ++stats_.generated;
    }
    void activate(Id x) {
        ensure(x);
        if(active_[x])return;
        active_[x]=1;
        for(Id y:active_nodes_) {
            consider(Op::add,x,y);
            consider(Op::sub,x,y);
            consider(Op::sub,y,x);
            consider(Op::mul,x,y);
        }
        consider(Op::add,x,x);
        consider(Op::sub,x,x);
        consider(Op::mul,x,x);
        active_nodes_.push_back(x);
        ++stats_.activated;
    }
    const std::vector<Id>& level(unsigned c)const{return levels_[c];}
    bool matches(Id x,Id original) {
        if(x==original)return false;
        const auto& a=fingerprint(original);
        const auto& b=fingerprint(x);
        return a==b;
    }
};

inline void collect_leaves(const Arena& a,Id root,std::set<Id>& leaves) {
    auto walk=[&](auto&& self,Id x)->void {
        if(a.leaf(x)) {
            leaves.insert(x);
            return;
        }
        self(self,a.nodes[x].a);
        self(self,a.nodes[x].b);
    };
    walk(walk,root);
}

namespace detail {
class StochasticSearch {
public:
    struct Quality {
        unsigned cost=0,mismatches=0;
        double error=0,energy=0;
    };
private:
    Arena& arena_;
    const std::vector<Input>& inputs_;
    Limits lim_;
    Statistics stats_;
    uint64_t rng_;
    std::vector<Id> leaves_;
    std::vector<std::vector<U>> fingerprints_;
    std::vector<unsigned> costs_;
    std::vector<unsigned char> cost_ready_;
    Id target_=0;

    void ensure(Id i) {
        if(fingerprints_.size()<=i) {
            size_t n=std::max<size_t>(arena_.nodes.size(),i+1);
            fingerprints_.resize(n);
            costs_.resize(n);
            cost_ready_.resize(n);
        }
    }
    size_t uniform(size_t n){return size_t(splitmix(rng_)%n);}
    double uniform01(){return double(splitmix(rng_)>>11)*(1.0/9007199254740992.0);}
    Op random_op() {
        switch(uniform(3)) {
        case 0:return Op::add;
        case 1:return Op::sub;
        default:return Op::mul;
        }
    }
    Id random_leaf(){return leaves_[uniform(leaves_.size())];}
    Id random_expr(unsigned depth) {
        if(!depth||uniform(10)<4)return random_leaf();
        Op op=random_op();
        return arena_.make(op,random_expr(depth-1),random_expr(depth-1));
    }
    static bool integer_constant(const Arena& a,Id x,int64_t v) {
        if(a.nodes[x].op!=Op::constant)return false;
        auto k=ieee::integer_value(a.nodes[x].bits);
        return k&&*k==v;
    }
    void collect(Id root,std::vector<Id>& out) {
        std::set<Id> seen;
        auto walk=[&](auto&& self,Id x)->void {
            if(!seen.insert(x).second)return;
            out.push_back(x);
            if(arena_.leaf(x))return;
            self(self,arena_.nodes[x].a);
            self(self,arena_.nodes[x].b);
        };
        walk(walk,root);
    }
    Id replace(Id root,Id target,Id replacement) {
        std::map<Id,Id> memo;
        auto walk=[&](auto&& self,Id x)->Id {
            if(x==target)return replacement;
            if(auto it=memo.find(x);it!=memo.end())return it->second;
            if(arena_.leaf(x))return memo[x]=x;
            auto n=arena_.nodes[x];
            Id left=self(self,n.a),right=self(self,n.b);
            return memo[x]=arena_.make(n.op,left,right);
        };
        return walk(walk,root);
    }
    std::vector<Id> rewrites(Id x) {
        std::vector<Id> out;
        if(arena_.leaf(x))return out;
        auto n=arena_.nodes[x];
        Id zero=arena_.c(0);
        auto lzero=[&](Id v){return integer_constant(arena_,v,0);};
        auto lone=[&](Id v){return integer_constant(arena_,v,1);};
        if(n.op==Op::add) {
            if(lzero(n.a))out.push_back(n.b);
            if(lzero(n.b))out.push_back(n.a);
            auto left=arena_.nodes[n.a],right=arena_.nodes[n.b];
            if(left.op==Op::add)out.push_back(arena_.add(left.a,arena_.add(left.b,n.b)));
            if(right.op==Op::add)out.push_back(arena_.add(arena_.add(n.a,right.a),right.b));
            if(left.op==Op::mul&&right.op==Op::mul) {
                Id factor=0,other_a=0,other_b=0;
                bool shared_factor=true;
                if(left.a==right.a){factor=left.a;other_a=left.b;other_b=right.b;}
                else if(left.a==right.b){factor=left.a;other_a=left.b;other_b=right.a;}
                else if(left.b==right.a){factor=left.b;other_a=left.a;other_b=right.b;}
                else if(left.b==right.b){factor=left.b;other_a=left.a;other_b=right.a;}
                else shared_factor=false;
                if(shared_factor)out.push_back(arena_.mul(factor,arena_.add(other_a,other_b)));
            }
        } else if(n.op==Op::sub) {
            if(lzero(n.b))out.push_back(n.a);
            if(n.a==n.b)out.push_back(zero);
            auto left=arena_.nodes[n.a];
            if(left.op==Op::add) {
                if(left.a==n.b)out.push_back(left.b);
                if(left.b==n.b)out.push_back(left.a);
            }
            if(left.op==Op::sub)out.push_back(arena_.sub(left.a,arena_.add(left.b,n.b)));
        } else if(n.op==Op::mul) {
            if(lzero(n.a)||lzero(n.b))out.push_back(zero);
            if(lone(n.a))out.push_back(n.b);
            if(lone(n.b))out.push_back(n.a);
            auto left=arena_.nodes[n.a],right=arena_.nodes[n.b];
            if(left.op==Op::mul)out.push_back(arena_.mul(left.a,arena_.mul(left.b,n.b)));
            if(right.op==Op::mul)out.push_back(arena_.mul(arena_.mul(n.a,right.a),right.b));
            if(left.op==Op::add)out.push_back(arena_.add(arena_.mul(left.a,n.b),arena_.mul(left.b,n.b)));
            if(right.op==Op::add)out.push_back(arena_.add(arena_.mul(n.a,right.a),arena_.mul(n.a,right.b)));
        }
        return out;
    }
public:
    StochasticSearch(Arena& arena,const std::vector<Input>& inputs,Limits lim,std::vector<Id> leaves,Id target)
        :arena_(arena),inputs_(inputs),lim_(lim),rng_(lim.stochastic_seed),leaves_(std::move(leaves)),target_(target) {
        if(!lim_.nodes||lim_.nodes>65536)throw std::invalid_argument("superopt resource limits");
        if(!lim_.stochastic_iterations||lim_.stochastic_iterations>2000000)throw std::invalid_argument("stochastic iteration limit");
        if(!std::isfinite(lim_.initial_temperature)||lim_.initial_temperature<=0||lim_.initial_temperature>1000)throw std::invalid_argument("stochastic temperature");
        if(!lim_.mutation_depth||lim_.mutation_depth>6)throw std::invalid_argument("stochastic mutation depth");
        if(leaves_.empty()||leaves_.size()>16)throw std::invalid_argument("superopt leaf limit");
        ensure(target_);
    }
    Statistics& mutable_stats(){return stats_;}
    const Statistics& statistics()const{return stats_;}
    unsigned cost(Id root) {
        ensure(root);
        if(cost_ready_[root])return costs_[root];
        std::set<Id> seen;
        auto walk=[&](auto&& self,Id x)->void {
            if(arena_.leaf(x)||!seen.insert(x).second)return;
            self(self,arena_.nodes[x].a);
            self(self,arena_.nodes[x].b);
        };
        walk(walk,root);
        costs_[root]=unsigned(seen.size());
        cost_ready_[root]=1;
        return costs_[root];
    }
    const std::vector<U>& fingerprint(Id root) {
        ensure(root);
        auto& out=fingerprints_[root];
        if(!out.empty())return out;
        auto n=arena_.nodes[root];
        out.assign(inputs_.size(),0);
        if(n.op==Op::var) {
            for(size_t i=0;i<inputs_.size();++i)out[i]=inputs_[i][n.a];
        } else if(n.op==Op::constant) {
            for(size_t i=0;i<inputs_.size();++i)out[i]=n.bits;
        } else {
            const auto& x=fingerprint(n.a);
            const auto& y=fingerprint(n.b);
            for(size_t i=0;i<inputs_.size();++i) {
                out[i]=n.op==Op::add?ieee::add(x[i],y[i]):n.op==Op::sub?ieee::sub(x[i],y[i]):ieee::mul(x[i],y[i]);
                ++stats_.fingerprint_evals;
            }
        }
        return out;
    }
    Quality quality(Id root) {
        Quality q;
        q.cost=cost(root);
        const auto& want=fingerprint(target_);
        const auto& got=fingerprint(root);
        U bit_distance=0;
        for(size_t i=0;i<want.size();++i) {
            if(want[i]!=got[i]) {
                ++q.mismatches;
                bit_distance+=unsigned(std::popcount(want[i]^got[i]));
            }
        }
        double mismatch_score=double(q.mismatches)/want.size();
        double bit_score=double(bit_distance)/(64.0*want.size());
        q.error=0.7*mismatch_score+0.3*bit_score;
        q.energy=30.0*q.error+double(q.cost);
        return q;
    }
    Id mutate(Id root) {
        std::vector<Id> nodes;
        collect(root,nodes);
        Id target=nodes[uniform(nodes.size())];
        std::optional<Id> replacement;
        unsigned choice=uniform(100);
        if(choice<25&&!arena_.leaf(target)) {
            auto rw=rewrites(target);
            if(!rw.empty())replacement=rw[uniform(rw.size())];
        }
        if(!replacement) {
            if(choice<42)replacement=random_leaf();
            else if(choice<67)replacement=random_expr(lim_.mutation_depth);
            else if(choice<82&&!arena_.leaf(target)) {
                auto n=arena_.nodes[target];
                Op op=random_op();
                if(op==n.op)op=n.op==Op::add?Op::sub:Op::add;
                replacement=arena_.make(op,n.a,n.b);
            } else {
                Op op=random_op();
                if(op==Op::sub&&uniform(2))replacement=arena_.make(op,random_leaf(),target);
                else replacement=arena_.make(op,target,random_leaf());
            }
        }
        return replace(root,target,*replacement);
    }
    Id random_candidate(){return random_expr(lim_.mutation_depth);}
    bool accept(const Quality& current,const Quality& next,double temperature) {
        if(next.energy<=current.energy)return true;
        double p=detail::exp_negative((next.energy-current.energy)/temperature);
        return uniform01()<p;
    }
    // Greedy exact-neighborhood descent. This is still only a heuristic:
    // fingerprint equality selects the move, while the caller independently
    // proves the final candidate before using it.
    Id simplify_exact(Id root) {
        Id current=root;
        for(unsigned round=0;round<64;++round) {
            unsigned current_cost=cost(current);
            std::vector<Id> nodes;
            collect(current,nodes);
            Id best=current;
            unsigned best_cost=current_cost;
            for(Id target:nodes) {
                for(Id replacement:rewrites(target)) {
                    Id candidate=replace(current,target,replacement);
                    unsigned c=cost(candidate);
                    if(c<best_cost&&fingerprint(candidate)==fingerprint(target_)) {
                        best=candidate;
                        best_cost=c;
                    }
                }
            }
            if(best==current)return current;
            current=best;
        }
        return current;
    }
};
} // namespace detail

inline Result optimize_stochastic(Arena& a,A::Request request,Limits limits) {
    A::validate_request(a,request);
    if(request.left!=request.right)throw std::invalid_argument("superopt expects one expression root");
    Id original=request.left;
    unsigned before=a.cost(original);
    unsigned max_cost=limits.max_cost.value_or(before?before-1:0);
    if(before)max_cost=std::min(max_cost,before-1);
    unsigned target_cost=std::min(limits.stochastic_target_cost,max_cost);
    if(limits.samples<3||limits.samples>64)throw std::invalid_argument("superopt sample count");

    Result result;
    result.original=result.replacement=original;
    result.before=result.after=before;
    result.certificate={request};

    std::set<Id> leaf_ids;
    collect_leaves(a,original,leaf_ids);
    if(limits.seed_constants) {
        leaf_ids.insert(a.c(0));
        leaf_ids.insert(a.c(1));
        leaf_ids.insert(a.c(2));
        if(limits.include_negative_one)leaf_ids.insert(a.c(-1));
    }
    std::vector<Id> leaves(leaf_ids.begin(),leaf_ids.end());
    auto inputs=detail::sample_inputs(request.inputs,limits.samples);
    if(inputs.empty())throw std::invalid_argument("superopt empty input domain");
    detail::StochasticSearch search(a,inputs,limits,std::move(leaves),original);
    search.mutable_stats().leaves=unsigned(leaf_ids.size());

    auto prove_candidate=[&](Id candidate)->bool {
        auto proof=request;
        proof.left=original;
        proof.right=candidate;
        proof.sat_budget=limits.sat_budget;
        return saturation::replay(a,proof);
    };

    Id current=original;
    auto current_quality=search.quality(current);
    unsigned best_cost=before;
    std::set<Id> attempted_proofs;
    for(U iteration=0;iteration<limits.stochastic_iterations;++iteration) {
        ++search.mutable_stats().stochastic_iterations;
        if(a.nodes.size()>=limits.nodes) {
            search.mutable_stats().truncated=true;
            break;
        }
        bool restart=(iteration&&(iteration%257==0));
        Id proposal=restart?search.random_candidate():search.mutate(current);
        if(restart)++search.mutable_stats().stochastic_restarts;
        auto next=search.quality(proposal);
        double position=limits.stochastic_iterations==1?1.0:double(iteration)/double(limits.stochastic_iterations-1);
        double temperature=limits.initial_temperature*(1.0-position)+0.02;
        bool take=restart||search.accept(current_quality,next,temperature);
        if(take) {
            current=proposal;
            current_quality=next;
            ++search.mutable_stats().stochastic_accepted;
        }
        if(next.mismatches)continue;
        proposal=search.simplify_exact(proposal);
        next=search.quality(proposal);
        if(next.cost>max_cost||next.cost>=best_cost||proposal==original||attempted_proofs.count(proposal))continue;
        attempted_proofs.insert(proposal);
        ++search.mutable_stats().fingerprint_matches;
        ++search.mutable_stats().proofs;
        if(!prove_candidate(proposal)) {
            ++search.mutable_stats().rejected_proofs;
            continue;
        }
        best_cost=next.cost;
        current=proposal;
        current_quality=next;
        result.status=Status::improved;
        result.replacement=proposal;
        result.after=next.cost;
        result.certificate.request.right=proposal;
        result.certificate.request.sat_budget=limits.sat_budget;
        if(next.cost<=target_cost)break;
    }
    result.stats=search.statistics();
    return result;
}

inline Result optimize(Arena& a,A::Request request,Limits limits={}) {
    if(limits.mode==Mode::stochastic)return optimize_stochastic(a,std::move(request),limits);
    A::validate_request(a,request);
    if(request.left!=request.right)throw std::invalid_argument("superopt expects one expression root");
    Id original=request.left;
    unsigned before=a.cost(original);
    unsigned requested_max_cost=limits.max_cost.value_or(before?before-1:0);
    unsigned max_cost=requested_max_cost;
    if(before)max_cost=std::min(max_cost,before-1);
    if(max_cost>12)throw std::invalid_argument("superopt cost limit");
    if(limits.samples<3||limits.samples>64)throw std::invalid_argument("superopt sample count");

    Result result;
    result.original=result.replacement=original;
    result.before=result.after=before;
    result.certificate={request};

    bool fingerprint_complete=request.assumptions.empty();
    bool cost_complete=!before||requested_max_cost>=before-1;

    std::set<Id> leaf_ids;
    collect_leaves(a,original,leaf_ids);
    if(limits.seed_constants) {
        leaf_ids.insert(a.c(0));
        leaf_ids.insert(a.c(1));
        leaf_ids.insert(a.c(2));
        if(limits.include_negative_one)leaf_ids.insert(a.c(-1));
    }
    if(leaf_ids.empty()||leaf_ids.size()>16)throw std::invalid_argument("superopt leaf limit");

    auto inputs=detail::sample_inputs(request.inputs,limits.samples);
    if(inputs.empty())throw std::invalid_argument("superopt empty input domain");
    Search search(a,inputs,max_cost,limits);
    for(Id x:leaf_ids)search.seed(x);
    search.mutable_stats().leaves=unsigned(leaf_ids.size());
    // Control flow stays outside Search so every admitted candidate goes
    // through the independent proof path.
    auto prove_candidate=[&](Id candidate)->bool {
        auto proof=request;
        proof.left=original;
        proof.right=candidate;
        proof.sat_budget=limits.sat_budget;
        return saturation::replay(a,proof);
    };
    auto scan=[&](unsigned cost)->std::optional<Id> {
        for(Id candidate:search.level(cost)) {
            if(cost>=before)continue;
            if(!search.matches(candidate,original))continue;
            ++search.mutable_stats().fingerprint_matches;
            ++search.mutable_stats().proofs;
            if(!prove_candidate(candidate)) {
                ++search.mutable_stats().rejected_proofs;
                continue;
            }
            return candidate;
        }
        return {};
    };
    if(auto leaf=scan(0)) {
        result.status=Status::improved;
        result.replacement=*leaf;
        result.after=0;
        result.certificate.request.right=*leaf;
        result.certificate.request.sat_budget=limits.sat_budget;
        result.optimal=fingerprint_complete;
        result.stats=search.statistics();
        return result;
    }

    for(Id leaf:search.level(0))search.activate(leaf);
    for(unsigned c=1;c<=max_cost;++c) {
        if(auto found=scan(c)) {
            result.status=Status::improved;
            result.replacement=*found;
            result.after=c;
            result.certificate.request.right=*found;
            result.certificate.request.sat_budget=limits.sat_budget;
            // Generation is cost-ordered. A truncated later level cannot affect
            // the minimality of this cost, but conservatively report any cutoff.
            result.optimal=fingerprint_complete&&!search.statistics().truncated;
            result.stats=search.statistics();
            return result;
        }
        for(Id candidate:search.level(c))search.activate(candidate);
    }
    result.stats=search.statistics();
    if(fingerprint_complete&&cost_complete&&!result.stats.truncated) {
        result.status=Status::optimal;
        result.optimal=true;
    }
    return result;
}

} // namespace saikyo::superopt
