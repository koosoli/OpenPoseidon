#pragma once

// OFP-MATERIALS (WGR_OFP_MATERIALS=1): the retained path's material for an OFP section that names no RVMAT.
// See OfpMaterial.hpp for the families and the packing, EngineWgpuOfpMaterial.cpp for the curated table.

#include "OfpMaterial.hpp"

#include <string_view>

namespace Poseidon
{
//! WGR_OFP_MATERIALS, default ON since 2026-11-25 (=0 off). The shader side is compiled in with the
//! same switch (shaders/mod.rs OFP_MATERIALS); without it the lanes are filled for nothing, so this gates both.
bool OfpMaterialsEnabled();

//! The family preset for a texture on a model, after the curated table (op_ground_materials\ofp_materials.json:
//! exact texture entries first, then its token rules, then OfpMaterial::Classify, then its family overrides).
OfpMaterial::Params ResolveOfpMaterial(std::string_view texturePath, std::string_view modelPath, bool isVehicle);

//! A family's preset after the curated table's overrides.
OfpMaterial::Params OfpFamilyPreset(OfpMaterial::Family family);
} // namespace Poseidon
