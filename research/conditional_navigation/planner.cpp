#include "planner.hpp"
#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <map>
#include <queue>
#include <set>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace conditional_navigation {
Condition Condition::eq(std::size_t fact, std::int64_t value) {
    Condition c; c.kind=Kind::equals; c.fact=fact; c.value=value; return c;
}
Condition Condition::all(std::vector<Condition> children) {
    Condition c; c.kind=Kind::all; c.children=std::move(children); return c;
}
Condition Condition::any(std::vector<Condition> children) {
    Condition c; c.kind=Kind::any; c.children=std::move(children); return c;
}
Condition Condition::negate(Condition child) {
    Condition c; c.kind=Kind::negate; c.children.push_back(std::move(child)); return c;
}
Truth evaluate(const Condition &c, const Values &v) {
    if(c.kind==Condition::Kind::constant) return c.constant;
    if(c.kind==Condition::Kind::equals) {
        const auto &value=v.at(c.fact);
        return !value ? Truth::unknown : *value==c.value ? Truth::yes : Truth::no;
    }
    if(c.kind==Condition::Kind::negate) {
        if(c.children.size()!=1) throw std::invalid_argument("NOT needs one child");
        auto t=evaluate(c.children.front(),v);
        return t==Truth::unknown ? t : t==Truth::yes ? Truth::no : Truth::yes;
    }
    bool unknown=false;
    for(const auto &child:c.children) {
        const auto t=evaluate(child,v);
        if(c.kind==Condition::Kind::all && t==Truth::no) return Truth::no;
        if(c.kind==Condition::Kind::any && t==Truth::yes) return Truth::yes;
        unknown|=t==Truth::unknown;
    }
    if(unknown) return Truth::unknown;
    return c.kind==Condition::Kind::all ? Truth::yes : Truth::no;
}
namespace {
Truth combine(std::initializer_list<Truth> terms) {
    bool unknown=false;
    for(auto t:terms) {
        if(t==Truth::no) return Truth::no;
        unknown|=t==Truth::unknown;
    }
    return unknown?Truth::unknown:Truth::yes;
}
Truth truth(Evidence e) {
    return e==Evidence::verified?Truth::yes:e==Evidence::rejected?Truth::no:Truth::unknown;
}
Truth active(const Model &m, std::size_t node, const Values &v) {
    return combine({evaluate(m.nodes.at(node).active,v),truth(m.nodes.at(node).geometry)});
}
bool legal_value(const Fact &fact, const Value &value) {
    return !value || std::find(fact.domain.begin(),fact.domain.end(),*value)!=fact.domain.end();
}
void validate(const Model &m) {
    if(m.observed.size()!=m.facts.size() || m.start>=m.nodes.size() || m.goal>=m.nodes.size())
        throw std::invalid_argument("Invalid initial model dimensions");
    for(std::size_t i=0;i<m.facts.size();++i)
        if(m.facts[i].domain.empty() || !legal_value(m.facts[i],m.observed[i]))
            throw std::invalid_argument("Initial fact outside finite domain");
    for(const auto &node:m.nodes) (void)evaluate(node.active,m.observed);
    const auto transition=[&](std::size_t from,std::size_t to,double cost) {
        if(from>=m.nodes.size() || to>=m.nodes.size() || !std::isfinite(cost) || cost<0)
            throw std::invalid_argument("Invalid transition");
    };
    for(const auto &e:m.edges) {
        transition(e.from,e.to,e.cost); (void)evaluate(e.guard,m.observed);
    }
    for(const auto &a:m.actions) {
        transition(a.entry,a.exit,a.cost); (void)evaluate(a.precondition,m.observed);
        std::set<std::size_t> written;
        for(const auto &e:a.effects) {
            if(e.fact>=m.facts.size() || !legal_value(m.facts[e.fact],e.value) ||
               !written.insert(e.fact).second)
                throw std::invalid_argument("Invalid or duplicate effect");
            if(m.facts[e.fact].external)
                throw std::invalid_argument("Local action cannot modify external quest/inventory fact");
        }
    }
}
Truth move(const Model &m,const Edge &e,const Values &v) {
    return combine({active(m,e.from,v),evaluate(e.guard,v),active(m,e.to,v),truth(e.geometry)});
}
Truth operate(const Model &m,const Action &a,const Values &before,Values &after) {
    const auto pre=combine({active(m,a.entry,before),evaluate(a.precondition,before),
                           truth(a.interaction),truth(a.effect_evidence),truth(a.exit_geometry),
                           a.temporal_or_held?Truth::unknown:Truth::yes});
    if(pre!=Truth::yes) return pre;
    after=before;
    for(const auto &e:a.effects) after[e.fact]=e.value;
    // The operator must provide an actual resulting position. Do not allow a
    // disappearing support to leave the actor suspended in an impossible state.
    return active(m,a.exit,after);
}
struct Key {
    std::size_t node;
    Values values;
    bool operator<(const Key &other) const { return std::tie(node,values)<std::tie(other.node,other.values); }
};
struct Label {
    Key state;
    double cost;
    std::size_t parent;
    Step step;
};
constexpr auto none=std::numeric_limits<std::size_t>::max();
}
Result plan(const Model &m,Options options) {
    validate(m);
    Result result;
    const auto initial=active(m,m.start,m.observed);
    if(initial!=Truth::yes) {
        result.status=initial==Truth::unknown?Status::unconfirmed:Status::no_route_within_model;
        return result;
    }
    std::vector<std::vector<std::size_t>> movements(m.nodes.size()),operations(m.nodes.size());
    std::vector<std::vector<std::size_t>> reverse(m.nodes.size());
    for(std::size_t i=0;i<m.edges.size();++i) {
        const auto &e=m.edges[i]; movements[e.from].push_back(i); reverse[e.to].push_back(e.from);
    }
    for(std::size_t i=0;i<m.actions.size();++i) {
        const auto &a=m.actions[i]; operations[a.entry].push_back(i); reverse[a.exit].push_back(a.entry);
    }
    // All effect-dependent edges are explicitly supplied by this prototype's
    // model. This pruning is valid only within that declared graph, never as a
    // proof that missing real game geometry cannot create another connection.
    std::vector<bool> relevant(m.nodes.size(),false);
    std::vector<std::size_t> todo{m.goal}; relevant[m.goal]=true;
    for(std::size_t i=0;i<todo.size();++i)
        for(auto n:reverse[todo[i]]) if(!relevant[n]) { relevant[n]=true; todo.push_back(n); }
    if(!relevant[m.start]) return result;
    std::vector<Label> labels;
    std::map<Key,double> best;
    using Item=std::pair<double,std::size_t>;
    std::priority_queue<Item,std::vector<Item>,std::greater<Item>> queue;
    auto offer=[&](Key key,double cost,std::size_t parent,Step step) {
        if(!relevant[key.node]) return;
        auto found=best.find(key);
        if(found!=best.end() && found->second<=cost) return;
        best[key]=cost;
        const auto id=labels.size();
        labels.push_back({std::move(key),cost,parent,std::move(step)});
        queue.emplace(cost,id);
    };
    offer({m.start,m.observed},0,none,{});
    bool encountered_unknown=false;
    while(!queue.empty()) {
        auto [cost,id]=queue.top(); queue.pop();
        // Copy because new labels can reallocate the vector.
        const auto current=labels[id];
        if(best.at(current.state)!=cost) continue;
        if(current.state.node==m.goal) {
            result.status=Status::found;
            result.cost=cost;
            result.final_values=current.state.values;
            for(auto k=id;labels[k].parent!=none;k=labels[k].parent)
                result.steps.push_back(labels[k].step);
            std::reverse(result.steps.begin(),result.steps.end());
            for(const auto &step:result.steps) result.conditional|=step.manual;
            return result;
        }
        if(result.expanded>=options.max_expanded) {
            result.status=Status::budget_exceeded; return result;
        }
        ++result.expanded;
        for(auto index:movements[current.state.node]) {
            const auto &e=m.edges[index];
            if(!relevant[e.to]) continue;
            auto t=move(m,e,current.state.values);
            encountered_unknown|=t==Truth::unknown;
            if(t!=Truth::yes) continue;
            Step step{Step::Kind::move,index,e.from,e.to,e.name,false,current.state.values,current.state.values};
            offer({e.to,current.state.values},cost+e.cost,id,std::move(step));
        }
        for(auto index:operations[current.state.node]) {
            const auto &a=m.actions[index];
            if(!relevant[a.exit]) continue;
            Values after;
            auto t=operate(m,a,current.state.values,after);
            encountered_unknown|=t==Truth::unknown;
            if(t!=Truth::yes) continue;
            Step step{Step::Kind::operation,index,a.entry,a.exit,a.name,a.manual,current.state.values,after};
            offer({a.exit,std::move(after)},cost+a.cost,id,std::move(step));
        }
    }
    result.status=encountered_unknown?Status::unconfirmed:Status::no_route_within_model;
    return result;
}
bool verify_witness(const Model &m,const Result &r) {
    try {
        validate(m);
        if(r.status!=Status::found || active(m,m.start,m.observed)!=Truth::yes) return false;
        auto values=m.observed;
        auto node=m.start;
        bool manual=false;
        double cost=0;
        for(const auto &s:r.steps) {
            if(s.from!=node || s.before!=values) return false;
            if(s.kind==Step::Kind::move) {
                const auto &e=m.edges.at(s.index);
                if(e.from!=node || e.to!=s.to || s.manual || move(m,e,values)!=Truth::yes || s.after!=values)
                    return false;
                node=e.to; cost+=e.cost;
            } else {
                const auto &a=m.actions.at(s.index);
                Values after;
                if(a.entry!=node || a.exit!=s.to || a.manual!=s.manual ||
                   operate(m,a,values,after)!=Truth::yes || after!=s.after) return false;
                node=a.exit; values=std::move(after); cost+=a.cost; manual|=a.manual;
            }
        }
        return node==m.goal && values==r.final_values && manual==r.conditional &&
               std::abs(cost-r.cost)<1.e-9 && active(m,node,values)==Truth::yes;
    } catch(const std::exception &) { return false; }
}
const char *status_name(Status s) {
    switch(s) {
    case Status::found:return "Found";
    case Status::unconfirmed:return "Unconfirmed";
    case Status::no_route_within_model:return "NoRouteWithinModel";
    case Status::budget_exceeded:return "BudgetExceeded";
    }
    return "Invalid";
}
} // namespace conditional_navigation
