// SPDX-License-Identifier: GPL-3.0-or-later
// EarthQueuedMesh.hpp: Earth streaming meshes made and freed on the render thread (no producer-window wait).
#include "EarthQueuedMesh.hpp"
#include "EngineWgpu.hpp"

namespace Poseidon::EarthQueued
{
std::shared_ptr<Mesh> Create(EngineWgpu& engine, std::vector<WgrMeshVertex> vertices, std::vector<uint32_t> indices)
{
    auto m = std::make_shared<Mesh>();
    m->count = uint32_t(indices.size());
    m->vertices = std::move(vertices);
    m->indices = std::move(indices);
    engine.QueueRendererCallback([m](WgrRenderer* renderer) {
        if (renderer && !m->indices.empty())
            m->mesh = wgr_mesh_create(renderer, WgrSlice<WgrMeshVertex>(m->vertices), WgrSlice<uint32_t>(m->indices));
        std::vector<WgrMeshVertex>().swap(m->vertices);
        std::vector<uint32_t>().swap(m->indices);
        m->done = true;
    });
    return m;
}

std::shared_ptr<Texture> CreateTexture(EngineWgpu& engine, uint32_t width, uint32_t height, std::vector<uint8_t> rgba)
{
    auto t = std::make_shared<Texture>();
    t->width = width;
    t->height = height;
    t->rgba = std::move(rgba);
    engine.QueueRendererCallback([t](WgrRenderer* renderer) {
        if (renderer && t->rgba.size() == size_t(t->width) * t->height * 4)
            t->texture = wgr_texture_create(renderer, t->width, t->height, WGR_TEXTURE_RGBA8, 1, 0, t->rgba.data(),
                                            uint32_t(t->rgba.size()));
        std::vector<uint8_t>().swap(t->rgba);
        t->done = true;
    });
    return t;
}

void DestroyTextures(EngineWgpu& engine, std::vector<WgrTexture> textures)
{
    if (textures.empty())
        return;
    engine.QueueRendererCallback([textures = std::move(textures)](WgrRenderer* renderer) {
        if (renderer)
            for (WgrTexture t : textures)
                if (t)
                    wgr_texture_destroy(renderer, t);
    });
}

void Destroy(EngineWgpu& engine, std::vector<WgrMesh> meshes)
{
    if (meshes.empty())
        return;
    engine.QueueRendererCallback([meshes = std::move(meshes)](WgrRenderer* renderer) {
        if (renderer)
            for (WgrMesh m : meshes)
                if (m)
                    wgr_mesh_destroy(renderer, m);
    });
}
} // namespace Poseidon::EarthQueued
