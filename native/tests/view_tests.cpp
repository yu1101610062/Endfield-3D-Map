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
void headings() {
    using endfield_map::HorizontalDirection;
    auto top = top_basis(false), inverse_top = top_basis(true);
    auto north = HorizontalDirection::from(0, 7), east = HorizontalDirection::from(5, 0);
    check(project_heading(top, north).y == -1 && project_heading(top, east).x == 1);
    check(project_heading(inverse_top, north).x == 1 && project_heading(inverse_top, east).y == 1);
    check(project_heading(section_basis, east).x == 1 &&
          project_heading(section_basis, north).mark == HeadingMark::away);
    check(project_heading(section_basis, {0, -1}).mark == HeadingMark::toward);
    check(project_heading(top, {}).mark == HeadingMark::unknown);
    check(!HorizontalDirection::from(.00001f, 0).known() && !HorizontalDirection::from(NAN, 0).known());
    // A north-facing player strafing west or backing south keeps the arrow pointing up.
    for (Point feet : {Point{}, Point{-3, 0, 0}, Point{-3, 0, -5}}) {
        View follow{{0, 0, 200, 150}, top, feet, 2};
        auto p = follow.project(feet);
        auto arrow = project_heading(follow.basis, north);
        check(p[0] == 100 && p[1] == 75 && arrow.mark == HeadingMark::arrow && arrow.y == -1);
    }
    for (auto orientation : {Quaternion{}, drag_rotation({}, 230, 160, 500, 300)}) {
        View iso{{10, 15, 320, 200}, iso_basis(orientation), {12, 5, -4}, 2};
        auto dir = HorizontalDirection::from(2, -3);
        auto end = add(iso.center, {dir.x, 0, dir.z});
        auto coords = iso.project(end), center = iso.project(iso.center);
        auto arrow = project_heading(iso.basis, dir);
        float dx = coords[0] - center[0], dy = coords[1] - center[1], n = std::hypot(dx, dy);
        check(arrow.mark == HeadingMark::arrow && close(arrow.x, dx / n) && close(arrow.y, dy / n));
        Rect target{1, 3, 500, 360};
        auto m = iso.matrix(target, 1);
        auto clip_x = m[0] * end.x + m[1] * end.y + m[2] * end.z + m[3];
        auto clip_y = m[4] * end.x + m[5] * end.y + m[6] * end.z + m[7];
        check(close(coords[0], target.x + (1 + clip_x) * .5f * target.w) &&
              close(coords[1], target.y + (1 - clip_y) * .5f * target.h));
    }
}
int main() {
    try {
        headings();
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
