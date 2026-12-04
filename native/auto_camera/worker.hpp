#pragma once
#include "camera.hpp"
#include <condition_variable>
#include <mutex>
#include <thread>

namespace endfield_map::auto_camera {
// One latest sample and one completed shot. Indexing and scoring never run on the render thread.
class Worker {
  public:
    struct Result {
        Shot shot;
        std::shared_ptr<const FloorPatch> floor;
        std::shared_ptr<const FloorColumn> column;
    };
    ~Worker();
    void reset();
    std::optional<Result> submit(std::shared_ptr<const assets::RenderMesh>, Point player,
                                 std::uint64_t sample_ms, Viewport, Shot seed);

  private:
    struct Input {
        std::shared_ptr<const assets::RenderMesh> mesh;
        Point player;
        std::uint64_t ms, epoch;
        Viewport view;
        Shot seed;
    };
    void run();
    std::thread background;
    std::mutex mutex;
    std::condition_variable wake;
    bool dirty = false, stopping = false;
    std::uint64_t epoch = 0, result_ms = 0;
    Point result_origin{};
    std::optional<Input> latest;
    std::optional<Result> result;
};
} // namespace endfield_map::auto_camera
