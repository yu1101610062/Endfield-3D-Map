#pragma once
#include "scene.hpp"

namespace endfield_map::assets {
// A distinct directional operation, never the platform's open/closed identity.
inline std::uint64_t manual_transport_operation_id(std::uint64_t platform,std::uint64_t button,
                                                  int from_state,int to_state) {
    std::uint64_t hash=14695981039346656037ull;
    for(auto value:std::array<std::uint64_t,5>{0x4d414e55414c5452ull,platform,button,
                    std::uint64_t(std::uint32_t(from_state)),std::uint64_t(std::uint32_t(to_state))})
        for(unsigned byte=0;byte<8;++byte){hash^=(value>>(byte*8))&255;hash*=1099511628211ull;}
    return hash | (std::uint64_t(1)<<63);
}
// Configuration association: script ownership + exclusive referenced platform
// + distinct docking volumes + unambiguous shore controls. No server action
// replay is required. Unknown or conflicting configuration emits no route.
void bind_manual_transports(Scene &,const Cancel & = {});
}
