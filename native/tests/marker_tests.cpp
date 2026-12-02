#include "presentation/marker_layout.hpp"
#include <iostream>
using namespace endfield_map::presentation;
void check(bool condition, const char *message) {
    if (!condition)
        throw std::runtime_error(message);
}
int main() {
    try {
        View view{{0, 0, 400, 400}, {{1, 0, 0}, {0, 0, 1}, {0, 1, 0}}, {}, 1, 1000};
        std::vector<Marker> marks = {{{0, 20, 0}, 2, "lift", "lift"}, {{40, 0, 0}, 1, "door", "door"}};
        MarkerLayout layout;
        layout.update(marks, view, {}, 1, 1);
        check(layout.entries.size() == 2, "An upstairs route disappeared from the plan");
        check(layout.entries[0].same_floor != layout.entries[1].same_floor, "Floor emphasis was lost");
        marks.push_back({{0, 0, 0}, 1, "switch", "switch"});
        layout.update(marks, view, {}, 1, 1);
        bool combined = false;
        for (const auto &e : layout.entries)
            if (e.count == 2) {
                combined = true;
                check(e.index == 2 && e.same_floor, "Cluster did not prefer the current floor");
            }
        check(combined, "Overlapping devices were not clustered");
        marks = {{{0, 0, 0}, -1, "device", "unknown"}, {{8, 0, 0}, -1, "puzzle", "puzzle"}};
        view.rect = {0, 0, 396, 396};
        layout.update(marks, view, {}, -1, 1);
        check(layout.entries.size() == 1, "Dense devices did not aggregate");
        view.scale = 4;
        layout.update(marks, view, {}, -1, 1);
        check(layout.entries.size() == 2, "Zoom did not reveal individual devices");
        check(layout.update(marks, view, {}, -1, 1, 10), "New scene revision did not refresh markers");
        check(!layout.update(marks, view, {}, -1, 1, 10), "Stationary labels were rebuilt unnecessarily");
        marks[1].position.x = 0;
        check(layout.update(marks, view, {}, -1, 1, 11) && layout.entries.size() == 1,
              "Replaced scene reused stale marker positions");
        marks = {{{0, 0, 90}, -1, "exit", "exit"}};
        view.basis = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
        layout.update(marks, view, {}, -1, 2);
        check(layout.entries.empty(), "Section showed markers outside its geometry slice");
        marks.clear();
        for (int z = -180; z < 180; ++z)
            for (int x = -180; x < 180; ++x)
                marks.push_back({{float(x), 0, float(z)}, -1, "device", "device"});
        view.scale = 1;
        view.basis = {{1, 0, 0}, {0, 0, 1}, {0, 1, 0}};
        layout.update(marks, view, {}, -1, 1);
        check(layout.entries.size() < 1000, "Glyph count was not bounded for dense scenes");
        std::cout << "Other-floor routes, clustering, zoom detail and bounded draw work passed\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
