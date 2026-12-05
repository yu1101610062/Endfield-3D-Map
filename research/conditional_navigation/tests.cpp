#include "planner.hpp"
#include <algorithm>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace conditional_navigation;
namespace {
void check(bool value,const char *message) {
    if(!value) throw std::runtime_error(message);
}
Model basic(std::size_t nodes=3) {
    Model m;
    m.facts={{"bridge",{0,1},false}};
    m.observed={0};
    for(std::size_t n=0;n<nodes;++n) m.nodes.push_back({"region-"+std::to_string(n),{},Evidence::verified});
    m.start=0; m.goal=nodes-1;
    return m;
}
void edge(Model &m,std::size_t a,std::size_t b,Condition guard={},double cost=1,
          Evidence evidence=Evidence::verified,const char *name="walk") {
    m.edges.push_back({name,a,b,std::move(guard),evidence,cost});
}
void operation(Model &m,std::size_t at,std::vector<Effect> effects,Condition condition={},
               const char *name="operate",double cost=1) {
    m.actions.push_back({name,at,at,std::move(condition),std::move(effects),true,
                         Evidence::verified,Evidence::verified,Evidence::verified,false,cost});
}
Model same_side() {
    auto m=basic();
    edge(m,0,1); edge(m,1,0); edge(m,0,2,Condition::eq(0,1));
    operation(m,1,{{0,1}});
    return m;
}
Result found(const Model &m) {
    const auto input=m.observed;
    auto r=plan(m);
    check(r.status==Status::found,"expected an established abstract plan");
    check(verify_witness(m,r),"plan witness failed independent replay");
    check(input==m.observed,"search modified original observations");
    return r;
}
std::size_t operations(const Result &r) {
    return std::count_if(r.steps.begin(),r.steps.end(),[](const Step &s){return s.kind==Step::Kind::operation;});
}
}
int main() {
    std::size_t passed=0;
    const auto test=[&](const char *name,const std::function<void()> &run) {
        run(); ++passed; std::cout<<"PASS "<<name<<'\n';
    };
    try {
        test("omitted evidence defaults never authorize a route",[] {
            auto m=basic(2);
            m.nodes[0]=Node{"unproven start"};
            edge(m,0,1);
            check(plan(m).status==Status::unconfirmed,"default node geometry was accepted");
            m=basic(2);
            m.edges.push_back(Edge{"unproven movement",0,1});
            check(plan(m).status==Status::unconfirmed,"default movement geometry was accepted");
            m=same_side();
            Action a;
            a.name="unproven operation"; a.entry=a.exit=1; a.effects={{0,1}};
            m.actions[0]=a;
            check(plan(m).status==Status::unconfirmed,"default action evidence was accepted");
        });
        test("switch on this side is visited before bridge",[] {
            auto m=same_side(); auto r=found(m);
            check(r.conditional && operations(r)==1 && r.steps.size()==4,"lost manual operation or detour");
            check(r.steps[0].to==1 && r.steps[1].kind==Step::Kind::operation &&
                  r.steps[2].to==0 && r.steps.back().to==2,"incorrect physical switch order");
            check(m.observed[0]==0 && r.final_values[0]==1,"predicted state leaked into observations");
        });
        test("manual puzzle may be the only known route",[] {
            auto m=same_side(); m.actions[0].name="user solves drawing puzzle";
            auto r=found(m);
            check(r.conditional && r.steps[1].name=="user solves drawing puzzle","puzzle was rejected or auto-completed");
        });
        test("switch on opposite side cannot justify its own approach",[] {
            auto m=basic();
            edge(m,0,1,Condition::eq(0,1)); edge(m,1,2);
            operation(m,1,{{0,1}});
            check(plan(m).status==Status::no_route_within_model,"circular unlock accepted");
        });
        test("unfinished quest blocks local puzzle",[] {
            auto m=same_side(); m.facts.push_back({"quest",{0,1},true}); m.observed.push_back(0);
            m.actions[0].precondition=Condition::eq(1,1);
            check(plan(m).status==Status::no_route_within_model,"unfinished external quest assumed complete");
        });
        test("unknown quest remains distinct from false",[] {
            auto m=same_side(); m.facts.push_back({"quest",{0,1},true}); m.observed.push_back(std::nullopt);
            m.actions[0].precondition=Condition::eq(1,1);
            check(plan(m).status==Status::unconfirmed,"unknown quest collapsed into closed/no-route");
        });
        test("already solved puzzle uses existing bridge",[] {
            auto m=same_side(); m.observed[0]=1;
            auto r=found(m);
            check(!r.conditional && operations(r)==0 && r.steps.size()==1,"unnecessary repeated puzzle");
        });
        test("two switches preserve dependency order",[] {
            auto m=basic(); m.facts.push_back({"second bridge",{0,1},false}); m.observed.push_back(0);
            edge(m,0,1,Condition::eq(0,1)); edge(m,1,2,Condition::eq(1,1));
            operation(m,0,{{0,1}}, {},"first switch"); operation(m,1,{{1,1}}, {},"second switch");
            auto r=found(m);
            check(operations(r)==2 && r.steps[0].name=="first switch" && r.steps[2].name=="second switch",
                  "dependent switches were activated out of order");
        });
        test("opening A can close B; effects are not a growing unlock set",[] {
            auto m=basic(); m.facts.push_back({"B",{0,1},false}); m.observed.push_back(1);
            edge(m,0,1,Condition::eq(0,1)); edge(m,1,2,Condition::eq(1,1));
            operation(m,0,{{0,1},{1,0}});
            check(plan(m).status==Status::no_route_within_model,"mutually exclusive passages were unioned");
        });
        test("phase-dependent surfaces cannot coexist",[] {
            auto m=basic(4);
            m.nodes[1].active=Condition::eq(0,0); m.nodes[2].active=Condition::eq(0,1);
            edge(m,0,1); edge(m,1,2); edge(m,2,3);
            operation(m,0,{{0,1}});
            check(plan(m).status==Status::no_route_within_model,"different phase surfaces combined");
        });
        test("operation cannot delete the actor's standing surface",[] {
            auto m=basic(2); m.nodes[0].active=Condition::eq(0,0);
            edge(m,0,1,Condition::eq(0,1)); operation(m,0,{{0,1}});
            check(plan(m).status==Status::no_route_within_model,"actor remained on vanished ground");
        });
        test("unknown movement geometry is not a confirmed connection",[] {
            auto m=basic(2); edge(m,0,1,{},1,Evidence::unknown);
            check(plan(m).status==Status::unconfirmed,"unknown geometry accepted or called definitely impossible");
        });
        test("automatic platform is an ordinary proved motion transition",[] {
            auto m=basic(2); edge(m,0,1,{},3,Evidence::verified,"ride automatic platform");
            auto r=found(m);
            check(!r.conditional && operations(r)==0,"automatic platform forced a puzzle step");
        });
        test("one-way drop does not create a reverse climb",[] {
            auto m=basic(2); edge(m,0,1,{},1,Evidence::verified,"drop"); found(m);
            std::swap(m.start,m.goal);
            check(plan(m).status==Status::no_route_within_model,"drop incorrectly made bidirectional");
        });
        test("multiple puzzle controls need a reachable ordered witness",[] {
            auto m=basic(4); m.facts[0].domain={0,1,2};
            edge(m,0,1); edge(m,1,2,Condition::eq(0,1)); edge(m,2,3,Condition::eq(0,2));
            operation(m,1,{{0,1}},Condition::eq(0,0),"first puzzle station");
            operation(m,2,{{0,2}},Condition::eq(0,1),"second puzzle station");
            auto r=found(m);
            check(operations(r)==2 && r.steps[1].from==1 && r.steps[3].from==2,"multi-point witness skipped a station");
            m.edges[1].guard=Condition::eq(0,2);
            check(plan(m).status==Status::no_route_within_model,"unreachable later puzzle station accepted");
        });
        test("state budget exhaustion is incomplete",[] {
            auto m=same_side(); auto r=plan(m,{1});
            check(r.status==Status::budget_exceeded && r.steps.empty(),"budget exhaustion called no route");
        });
        test("known manual plan beats an unknown shortcut",[] {
            auto m=same_side(); edge(m,0,2,{},.01,Evidence::unknown,"unconfirmed shortcut");
            auto r=found(m);
            check(r.conditional && operations(r)==1 && r.cost==4,"unknown shortcut displaced known conditional route");
        });
        test("unknown action effect cannot manufacture a bridge",[] {
            auto m=same_side(); m.actions[0].effect_evidence=Evidence::unknown;
            check(plan(m).status==Status::unconfirmed,"unknown effects were assumed successful");
        });
        test("timed or pressure-held effect is not permanent",[] {
            auto m=same_side(); m.actions[0].temporal_or_held=true;
            check(plan(m).status==Status::unconfirmed,"unsupported timer/pressure action became permanent unlock");
        });
        test("three-valued AND OR NOT do not turn unknown into true",[] {
            Values v={std::nullopt,0,1};
            check(evaluate(Condition::negate(Condition::eq(0,1)),v)==Truth::unknown,"NOT unknown became true");
            check(evaluate(Condition::all({Condition::eq(0,1),Condition::eq(1,1)}),v)==Truth::no,"AND false was unknown");
            check(evaluate(Condition::any({Condition::eq(0,1),Condition::eq(2,1)}),v)==Truth::yes,"OR true was unknown");
            check(evaluate(Condition::all({Condition::eq(0,1),Condition::eq(2,1)}),v)==Truth::unknown,"AND unknown was accepted");
        });
        test("external quest facts cannot be forged by an operator",[] {
            auto m=same_side(); m.facts[0].external=true;
            bool rejected=false;
            try { (void)plan(m); } catch(const std::invalid_argument &) { rejected=true; }
            check(rejected,"local operator could rewrite external quest state");
        });
        test("witness rejects skipping the switch approach",[] {
            auto m=same_side(); auto r=found(m);
            r.steps.erase(r.steps.begin());
            check(!verify_witness(m,r),"tampered witness activated a remote switch");
        });
        test("forgetting a state does not imply an unlocked state",[] {
            auto m=same_side(); m.actions[0].effects[0].value=std::nullopt;
            check(plan(m).status==Status::unconfirmed,"forgotten fact treated as positive unlock");
        });
        std::cout<<"RESULT {\"passed\":"<<passed<<",\"failed\":0,\"scope\":\"abstract-model-only\"}\n";
        return 0;
    } catch(const std::exception &e) {
        std::cerr<<"FAIL after "<<passed<<" cases: "<<e.what()<<'\n'; return 1;
    }
}
