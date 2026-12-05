// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// EARTH-TRAFFIC (WGR_EARTH_TRAFFIC=1, off by default): cars driving the OSM roads of the Whole World near patch.
// The lane graph comes from EARTH-ROADS2 (EarthRoads2::TrafficWay, built on the feature worker); a lane-following
// simulation (IDM car following, turns at shared nodes) runs on its own thread at 20 Hz, and the main thread draws
// the cars within ~1 km as small meshes (SmartImposter's procedural car bodies, src/city.rs `car`, MIT), each car
// extrapolated from the last tick. Lamps glow from dusk. Armed (thread started) only when the switch is set at all.
#include "EarthRoads2.hpp"
#include "include/wgpu_renderer.hpp"
#include <atomic>
#include <memory>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

namespace Poseidon
{
class EngineWgpu;

class EarthTraffic
{
  public:
    static bool Armed(); // WGR_EARTH_TRAFFIC set at all
    static bool On();    // WGR_EARTH_TRAFFIC=1 now
    EarthTraffic(EngineWgpu& engine, WgrRenderer* renderer);
    ~EarthTraffic();
    // the roads of a new feature mesh (its frame); the cars are spawned on them afresh
    void SetWays(std::vector<EarthRoads2::TrafficWay> ways);
    void Clear();
    // main thread: the cars near the camera
    void Draw(float cameraX, float cameraY, float cameraZ);
    // main thread, while the cars are not drawn: where the simulation should keep them
    void SetCamera(float cameraX, float cameraY, float cameraZ);
    // the cars of the last Draw (EARTH-FLICKER trace)
    size_t Cars() const { return _draw.size(); }

    struct Pose
    {
        float x, y, z, fx, fy, fz, v;
        uint8_t kind, paint;
    };

  private:
    void Run();
    void EnsureMeshes();
    EngineWgpu& _engine;
    WgrRenderer* _renderer;
    std::thread _worker;
    std::mutex _mutex;
    std::condition_variable _wake;
    bool _stop = false;
    // handed to the worker
    std::vector<EarthRoads2::TrafficWay> _incoming;
    bool _hasIncoming = false;
    float _camera[3] = {0, 0, 0};
    // handed back: the cars near the camera at the last tick
    std::vector<Pose> _poses;
    std::chrono::steady_clock::time_point _posesAt{};
    std::vector<Pose> _draw;
    // [kind * Paints + paint] body meshes, [kind] lamp meshes
    bool _built = false;
    // the meshes are made on the render thread (EngineWgpu::QueueRendererCallback): no producer-window wait here
    std::shared_ptr<std::atomic<bool>> _ready;
    std::vector<WgrMesh> _bodies, _lamps;
    std::vector<uint32_t> _bodyIndices, _lampIndices;
    WgrTexture _palette = 0;
};
} // namespace Poseidon
