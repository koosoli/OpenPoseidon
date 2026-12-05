#pragma once

// REFLECT-001 phase B: per-section surface class lanes for WgrDraw3D (see EngineWgpuReflect.cpp).

#include <wgpu_renderer.hpp>

namespace Poseidon
{
class Object;
class Texture;
class TexMaterial;

//! REFLECT-001 R.5: the reflection quality level, 0..4 = Off / Low / Medium / High / Very high.
//! The Graphics options row sets it (EngineWgpu::SetReflectionQuality); the environment can pin
//! it for tests: WGR_REFLECT_QUALITY=0..4, or WGR_REFLECT / WGR_REFLECT_DEBUG != 0 = Very high,
//! WGR_REFLECT=0 = Off.
void SetReflectionQualityLevel(int level);
int ReflectionQualityLevel();

//! True when the level is above Off (the lanes are filled).
bool ReflectLanesEnabled();

//! True when WGR_WINDOW_GLASS asks for building window panes to be classified (with or
//! without WGR_REFLECT; on its own nothing else is).
bool WindowGlassEnabled();

//! Fill d.mat_reflect0/1 for one draw section; leaves them zero when both switches are off.
void FillReflectLanes(WgrDraw3D& d, const Object* owner, const Texture* texture, const TexMaterial* material);
} // namespace Poseidon
