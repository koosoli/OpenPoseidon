// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Earth streaming meshes made and freed on the render thread at its resource drain (EngineWgpu::QueueRendererCallback),
// so the main thread never waits for the producer window to upload them (EARTH-FACADES, EARTH-HORIZON-TREES: those
// waits were 2-5 ms a frame while a set streamed in). A mesh is usable once `done`; it is never drawn before.
#include "include/wgpu_renderer.hpp"

#include <atomic>
#include <memory>
#include <vector>

namespace Poseidon
{
class EngineWgpu;
}
namespace Poseidon::EarthQueued
{
struct Mesh
{
    std::vector<WgrMeshVertex> vertices;
    std::vector<uint32_t> indices;
    uint32_t count = 0;
    std::atomic<WgrMesh> mesh{0};
    std::atomic<bool> done{false};
};

std::shared_ptr<Mesh> Create(EngineWgpu& engine, std::vector<WgrMeshVertex> vertices, std::vector<uint32_t> indices);

// An RGBA8 texture (one level) made the same way.
struct Texture
{
    std::vector<uint8_t> rgba;
    uint32_t width = 0, height = 0;
    std::atomic<WgrTexture> texture{0};
    std::atomic<bool> done{false};
};
std::shared_ptr<Texture> CreateTexture(EngineWgpu& engine, uint32_t width, uint32_t height, std::vector<uint8_t> rgba);
void DestroyTextures(EngineWgpu& engine, std::vector<WgrTexture> textures);
// Frees meshes no draw of this frame uses any more (the drain runs before the frame's draws, after the last frame that
// drew them has rendered).
void Destroy(EngineWgpu& engine, std::vector<WgrMesh> meshes);
} // namespace Poseidon::EarthQueued
