#include "presentation/view.hpp"
#include <iostream>
using namespace endfield_map::presentation;
void check(bool b) {
    if (!b)
        throw std::runtime_error("View invariant failed");
}
bool close(float a, float b) {
    return std::abs(a - b) < .002f;
}
int main() {
    try {
        View view{{100, 50, 500, 400}, iso_basis({}), {15, 8, -20}, 2, 1000};
        float x = 480, y = 170;
        auto anchor =
            add(view.center, add(mul(view.basis.right, (x - 350) / 2), mul(view.basis.up, -(y - 250) / 2)));
        view.zoom_at(x, y, 2);
        auto screen = view.project(anchor);
        check(close(screen[0], x) && close(screen[1], y));
        auto q = drag_rotation({}, 2000, 0, 1000, 800);
        auto b = iso_basis(q), a = iso_basis({});
        check(close(a.right.x, b.right.x) && close(a.up.y, b.up.y));
        auto inverted = iso_basis(drag_rotation({}, 0, 800, 1000, 800));
        check(inverted.up.y < 0);
        for (auto orientation :
             {Quaternion{}, drag_rotation({}, 0, 300, 500, 300), drag_rotation({}, 700, 410, 500, 300)}) {
            auto front = iso_basis(orientation).forward;
            for (auto delta : {std::array<float, 2>{30, 0}, {-30, 0}, {0, 25}, {0, -25}, {20, 15}}) {
                View changed{{0, 0, 500, 300},
                             iso_basis(drag_rotation(orientation, delta[0], delta[1], 500, 300)),
                             {},
                             1,
                             1000};
                auto point = changed.project(front);
                if (delta[0])
                    check((point[0] - 250) * delta[0] > 0);
                if (delta[1])
                    check((point[1] - 150) * delta[1] > 0);
            }
        }
        Orbit orbit;
        orbit.observe({1, 2, 3});
        orbit.center = {10, 20, 30};
        orbit.zoom = 3;
        orbit.orientation = {.5f, .5f, .5f, .5f};
        orbit.observe({1, 2, 3});
        check(orbit.center.x == 10);
        orbit.observe({2, 2, 3});
        check(orbit.center.x == 2 && orbit.zoom == 3 && orbit.orientation.x == .5f);
        std::cout << "Mouse anchoring, unrestricted rotation and movement follow passed\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what();
        return 1;
    }
}
