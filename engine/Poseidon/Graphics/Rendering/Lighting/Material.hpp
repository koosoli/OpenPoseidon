#pragma once

#include <Poseidon/Graphics/Textures/TextureBank.hpp>
#include <Poseidon/Graphics/Core/TLVertex.hpp>
#include <Poseidon/Foundation/Types/RemoveLinks.hpp>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

// Surface material properties; primary consumer is ShapeSection.

namespace Poseidon
{
class TexMaterial: public RefCountWithLinks
{
	public:
	RStringB _name;

	// also stored in PolyProperties
	Ref<Texture> _tex;

	Color _emmisive; // shining polygons
	Color _ambient;
	Color _diffuse;
	Color _forcedDiffuse; // simulates half- or fully-lit polys
	Color _specular;
	// higher value means sharper highlight; zero means no highlight
	float _specularPower;

	Ref<Texture> _bumpmap;
	float _bumpmapFactor;

	Ref<Texture> _detailmap;
	float _detailmapFactor;

	// The per-texel specular map an Arma RVMAT names -- Super's Stage5 `_smdi`, as a
	// canonical path or a procedural `#(...)color(...,SMDI)` -- whose green channel
	// scales _specular texel by texel. Empty for OFP materials.
	std::string _specularMapName;
	mutable float _specularMapLevel = -1.0f; // resolved on first use; -1 = not yet

	// REFLECT-001: what an Arma RVMAT says about reflection, kept for the WGPU surface
	// classifier (engine/WgpuRenderer/ReflectMaterial.hpp). Empty/false for OFP materials.
	std::string _pixelShaderId;   // PixelShaderID, e.g. "Super", "Glass", "NormalMapSpecularMap"
	std::string _fresnelStage;    // the Fresnel stage's texture text: `#(ai,64,64,1)fresnel(N,K)` / `fresnelGlass()`
	bool _hasEnvMap = false;      // an environment-map stage is present

	TexMaterial();
	TexMaterial(const char *name);
	void Combine(TLMaterial &dst, const TLMaterial &src);
	// The mean of that map's specular channel, 1 when there is none: what a backend
	// that cannot sample the map should scale _specular by. Reads the map's header
	// (TAGG AVGC) the first time, so call it from the render thread.
	float SpecularMapLevel() const;
	const RStringB &GetName() const {return _name;} // required by BankArray

	// PERF (2026-10-14): answers that are pure functions of _name, memoised on the material.
	// The per-section classifiers (ShapeDraw's SectionMaterial*, EngineWgpu's GpuEmat*) each
	// built a std::string from the path and hashed it under a mutex for every draw, every
	// frame -- a few percent of a native world's main thread for no new information. They
	// still compute through their own path-keyed caches the first time, so what is read from
	// disk, and when, is unchanged. Four bits a slot: bit 0 known, bits 1-3 the value.
	enum MemoSlot
	{
		MemoSectionEmatBlends,
		MemoSectionCullNone,
		MemoSectionAlphaRoute,
		MemoGpuEmatBlends,
		MemoGpuEmatCullNone,
		MemoSlotCount
	};
	static_assert(MemoSlotCount <= 8, "eight four-bit slots in the memo word");
	template <class Compute>
	int Memo(MemoSlot slot, Compute&& compute) const
	{
		const uint32_t shift = static_cast<uint32_t>(slot) * 4;
		const uint32_t word = _nameMemo.load(std::memory_order_relaxed);
		if (word & (1u << shift))
			return static_cast<int>((word >> (shift + 1)) & 7u);
		const int value = compute();
		// Two threads racing here computed the same pure function, so either write is right.
		_nameMemo.fetch_or((1u | (static_cast<uint32_t>(value) & 7u) << 1) << shift, std::memory_order_relaxed);
		return value;
	}
	//! Unique per constructed material: a pointer-keyed cache can tell a recycled address
	//! from the material it remembers without comparing paths.
	uint64_t Serial() const {return _serial;}

	private:
	mutable std::atomic<uint32_t> _nameMemo{0};
	uint64_t _serial;
};

} // namespace Poseidon
#include <Poseidon/Asset/Cache/AssetCache.hpp>
#include <string>
#include <unordered_map>
#include <unordered_set>
namespace Poseidon
{

// Result of New / TextureToMaterial should be assigned to a
// Ref<TexMaterial>.  Materials persist in the cache until an explicit
// Clear() rather than being released when no external Ref holds them:
// per-mission count is small (~10) and per-instance cost negligible
// (colour + texture refs), so the residency buys unified cache
// semantics across asset types.
class TexMaterialBank
{
	public:
	TexMaterialBank();
	~TexMaterialBank();

	// Find-or-create.  Returns the existing material if `name` is
	// already cached; otherwise constructs `new TexMaterial(name)`,
	// inserts, and returns the fresh ref.
	Ref<TexMaterial> New(const char *name);

	// resolve a texture-driven material via CfgTextureToMaterial
	TexMaterial *TextureToMaterial(Texture *tex);

	// MAT-LEGACY-RVMAT: the same lookup for a legacy (SP3X) section, but only when the
	// entry names an .rvmat FILE. OFP's own CfgTextureToMaterial points at '#' CfgMaterials
	// classes that the legacy loader never applied; leaving those out keeps every retail
	// surface exactly as it drew before. Memoised per texture name (hits and misses).
	TexMaterial *TextureToRvMaterial(Texture *tex);

	// MAT-LEGACY-RVMAT-SKINNED: true when `material` is an .rvmat that TextureToRvMaterial handed out,
	// i.e. one an addon attached to a legacy texture through CfgTextureToMaterial. Lets the renderer
	// and the hiddenSelections swap act on exactly those materials and leave authored RVMATs (Arma
	// 1-3) and OFP's own '#' classes alone.
	bool IsTextureRvMaterial(const TexMaterial *material) const;

	// Free every cached material.  Called from world / mission teardown.
	void Clear();

	private:
	// RFG-CRASH (2026-11-17): every member is reached from the asset task pool, not only the
	// main thread -- FindShapeSections::Perform calls TextureToRvMaterial for each loaded shape,
	// and the native Enfusion load and the object-stream workers convert shapes on the pool.
	// Unsynchronised inserts into _rvByTexture corrupted its buckets and wedged the native
	// Reforger load: one pool worker looped for good hashing 80-character keys while the main
	// thread waited in ParallelFor (world.load watchdog, AppHang). Recursive: the lookups
	// call New().
	mutable std::recursive_mutex _mutex;
	::Poseidon::AssetCache<TexMaterial, Ref<TexMaterial>> _cache;
	std::unordered_map<std::string, Ref<TexMaterial>> _rvByTexture;
	std::unordered_set<const TexMaterial*> _rvMaterials; // every non-null _rvByTexture value
};

extern TexMaterialBank GTexMaterialBank;
} // namespace Poseidon
