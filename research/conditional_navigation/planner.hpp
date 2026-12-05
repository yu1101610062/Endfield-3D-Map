#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace conditional_navigation {
using Value = std::optional<std::int64_t>;
using Values = std::vector<Value>;
enum class Truth { no, unknown, yes };
enum class Evidence { rejected, unknown, verified };
struct Condition {
    enum class Kind { constant, equals, all, any, negate };
    Kind kind = Kind::constant;
    Truth constant = Truth::yes;
    std::size_t fact = 0;
    std::int64_t value = 0;
    std::vector<Condition> children;
    static Condition eq(std::size_t fact, std::int64_t value);
    static Condition all(std::vector<Condition> children);
    static Condition any(std::vector<Condition> children);
    static Condition negate(Condition child);
};
Truth evaluate(const Condition &, const Values &);
struct Fact {
    std::string name;
    std::vector<std::int64_t> domain;
    bool external = false; // quest/inventory facts cannot be rewritten by a local operation
};
struct Node {
    std::string name;
    Condition active;
    Evidence geometry = Evidence::unknown;
};
struct Edge {
    std::string name;
    std::size_t from = 0, to = 0;
    Condition guard;
    Evidence geometry = Evidence::unknown;
    double cost = 1;
};
struct Effect {
    std::size_t fact = 0;
    Value value; // assignment replaces the old value; nullopt explicitly forgets it
};
struct Action {
    std::string name;
    std::size_t entry = 0, exit = 0;
    Condition precondition;
    std::vector<Effect> effects;
    bool manual = true;
    Evidence interaction = Evidence::unknown;
    Evidence effect_evidence = Evidence::unknown;
    Evidence exit_geometry = Evidence::unknown;
    bool temporal_or_held = false; // deliberately unsupported; never promoted to permanent unlock
    double cost = 1;
};
struct Model {
    std::vector<Fact> facts;
    Values observed;
    std::vector<Node> nodes;
    std::vector<Edge> edges;
    std::vector<Action> actions;
    std::size_t start = 0, goal = 0;
};
enum class Status { found, unconfirmed, no_route_within_model, budget_exceeded };
struct Step {
    enum class Kind { move, operation };
    Kind kind = Kind::move;
    std::size_t index = 0;
    std::size_t from = 0, to = 0;
    std::string name;
    bool manual = false;
    Values before, after; // explicit per-step state witness, including planned effects
};
struct Result {
    Status status = Status::no_route_within_model;
    std::vector<Step> steps;
    Values final_values;
    bool conditional = false; // at least one user operation remains to be carried out
    double cost = 0;
    std::size_t expanded = 0;
};
struct Options { std::size_t max_expanded = 50000; };
Result plan(const Model &, Options = {});
// Replays each movement/operation, proving the operation entry is reached
// before its effects are applied. This is abstract graph evidence only.
bool verify_witness(const Model &, const Result &);
const char *status_name(Status);
} // namespace conditional_navigation
