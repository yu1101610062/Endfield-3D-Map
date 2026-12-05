#pragma once
#include "archive.hpp"

namespace endfield_map::assets {
// Decode the installation's authored MVSC graph. Field counts, union tags and
// full consumption are checked; an unknown format never yields partial shapes.
Json parse_effect_states(View, const std::function<std::string(unsigned)> &lookup);

// Project a single static model layer under explicitly supplied future facts.
// No interaction, entity creation or client state mutation occurs. Each result
// is one complete, stable state; mutually exclusive states are never merged.
// verified, reason, shapes[{state, active_nodes, movable_surfaces}]
Json resolve_effect_shapes(const Json &model, const Json &facts);
// Finite integer values actually named in this model's conditions. These are
// projection candidates, never a declaration that an unobserved state is live.
std::vector<int> effect_integer_state_candidates(const Json &model, const std::string &key);
// Current owner state cannot prove a delayed physical form has settled.
bool effect_current_state_immediate(const Json &model, const Json &facts);
// Interpret explicit add/remove navigation obstacles through the complete
// state graph. Clips may run on the path; runtime must still wait for the
// reported stable view state. This does not project animation collider poses.
Json resolve_gate_projection(const Json &model, const Json &closed_facts, const Json &open_facts);
} // namespace endfield_map::assets
