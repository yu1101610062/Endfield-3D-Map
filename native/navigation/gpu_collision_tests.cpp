#include "gpu_collision.hpp"
#include <iostream>
#include <random>
using namespace endfield_map;
int main() {
    try {
        static_assert(sizeof(auto_camera::Terrain::ComputeNode) == 48);
        static_assert(sizeof(auto_camera::Terrain::ComputeTriangle) == 48);
        static_assert(sizeof(navigation::CollisionRay) == 32);
        std::vector<assets::Vertex> geometry;
        for (int x = 0; x < 12; x++) {
            float a = -1800.f + x * 1.7f;
            for (auto p :
                 {assets::Point{a, 230, -1900}, assets::Point{a, 250, -1900}, assets::Point{a, 230, -1890},
                  assets::Point{a, 250, -1900}, assets::Point{a, 250, -1890}, assets::Point{a, 230, -1890}})
                geometry.push_back({p, 0});
        }
        auto_camera::Terrain solid({}, geometry);
        std::vector<assets::Vertex> floor{
            {{-1810, 229, -1910}, 0}, {{-1770, 229, -1910}, 0}, {{-1790, 229, -1870}, 0}};
        auto_camera::Terrain deck(floor);
        std::vector<auto_camera::Terrain::ComputeNode> nodes;
        std::vector<auto_camera::Terrain::ComputeTriangle> triangles;
        solid.append_compute(nodes, triangles);
        deck.append_compute(nodes, triangles);
        std::unique_ptr<navigation::GpuCollision> gpu;
        try {
            gpu = std::make_unique<navigation::GpuCollision>();
        } catch (const std::exception &e) {
            std::cout << "SKIP: " << e.what() << '\n';
            return 77;
        }
        gpu->upload(nodes, triangles, {});
        std::mt19937 random(20261204);
        std::uniform_real_distribution<float> d(-15, 15);
        std::vector<navigation::CollisionRay> rays;
        for (int i = 0; i < 16384; i++) {
            assets::Point a{-1790 + d(random), 235 + d(random), -1895 + d(random)},
                b{-1790 + d(random), 235 + d(random), -1895 + d(random)};
            if (i % 17 == 0)
                b = a;
            if (i % 13 == 0)
                b.y = a.y;
            if (i % 11 == 0)
                b.x = a.x;
            rays.push_back({a, 0, b, 0});
        }
        rays.push_back({{-1800, 235, -1895}, 0, {-1800, 235, -1895.00001f}, 0});
        rays.push_back({{-1801, 235, -1895}, 0, {-1800, 235, -1895}, 0});
        rays.push_back({{-1801, 230, -1900}, 0, {-1799, 230, -1900}, 0});
        auto hits = gpu->trace(rays, {});
        for (size_t i = 0; i < rays.size(); i++) {
            auto r = rays[i];
            bool expected = solid.intersects_segment(r.a, r.b) || deck.intersects_segment(r.a, r.b);
            assets::require(bool(hits[i]) == expected, "GPU/CPU collision mismatch");
        }
        bool cancelled = false;
        try {
            gpu->trace(rays, [] { return true; });
        } catch (...) {
            cancelled = true;
        }
        assets::require(cancelled, "GPU cancellation was ignored");
        cancelled = false;
        int calls = 0;
        std::vector<navigation::CollisionRay> many;
        for (int i = 0; i < 8; i++)
            many.insert(many.end(), rays.begin(), rays.end());
        try {
            gpu->trace(many, [&] { return ++calls >= 4; });
        } catch (...) {
            cancelled = true;
        }
        assets::require(cancelled && calls >= 4, "in-flight batch cancellation was ignored");
        auto again = gpu->trace(std::span<const navigation::CollisionRay>(rays).first(10), {});
        assets::require(std::equal(again.begin(), again.end(), hits.begin()),
                        "GPU not reusable after cancellation");
        std::cout << "GPU collision oracle: " << rays.size() << " rays, " << gpu->stats().device
                  << ", batches " << gpu->stats().batches << ", GPU ms " << gpu->stats().gpu_ms << '\n';
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
