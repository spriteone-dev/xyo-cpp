#pragma once
#include "saturation.hpp"

namespace saikyo::superopt {
namespace A = analysis;

// Bounded enumerative superoptimization over the same binary64 expression
// language as Arena. Candidates are generated automatically in DAG-cost order,
// pruned by deterministic concrete fingerprints, and admitted only after an
// exact reduced-product proof in the immutable input domain.
struct Limits {
    std::optional<unsigned> max_cost; // default: original DAG cost - 1
    unsigned samples=19;
    size_t nodes=4096;
    U pair_budget=200000;
    bool seed_constants=true;
    bool include_negative_one=false;
    U sat_budget=0;
};
struct Statistics {
    unsigned leaves=0,generated=0,activated=0,fingerprint_matches=0,proofs=0,rejected_proofs=0;
    U pair_checks=0,fingerprint_evals=0;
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

inline Result optimize(Arena& a,A::Request request,Limits limits={}) {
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
