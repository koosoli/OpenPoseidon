#include <Poseidon/Asset/Formats/Enfusion/EbinWorld.hpp>

#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>

namespace Poseidon::Asset::Formats::Enfusion
{
namespace
{

using EbinDetail::Cursor;
using EbinDetail::GuidToText;

//! The declaration accumulated ahead of a value or block: a class or property
//! name, an optional instance name, and an optional prefab reference.
struct Declaration
{
    std::string name;   //!< the last identifier seen -- the property or class name
    std::string prefab; //!< the GUID this entity declares as its type (tag 0x44 / 0x45)
    //! The GUID after a `:` in the declaration -- `Class : {prefabGUID} { ... }`.
    //!
    //! Kept apart from `prefab` because the two are not the same field and the
    //! declared type wins when both are present, which is the rule the textual form
    //! shows: `SCR_IndestructibleEnvironmentalEntity : "{29EA...}Granite_...02.et"`.
    std::string parent;

    //! What a placement here is an instance of.
    const std::string& Prefab() const { return prefab.empty() ? parent : prefab; }
};

class Reader
{
  public:
    Reader(Cursor cursor, EbinWorld& world) : _c(cursor), _world(world) {}

    //! Walks a record stream to `end`. `inherited` carries the enclosing $grp's
    //! class and prefab down, which is what makes a grouped instance resolvable.
    bool Records(size_t end, const Declaration& inherited, int depth)
    {
        if (depth > 64)
            return Refuse("record nesting deeper than 64");

        Declaration decl;
        while (_c.at < end)
        {
            if (!_c.Has(1))
                return Refuse("record stream ran past the buffer");
            const uint8_t tag = _c.U8();

            switch (tag)
            {
                case 0x0D: // identifier
                {
                    if (!_c.Has(2))
                        return Refuse("identifier index truncated");
                    const uint16_t index = _c.U16();
                    if (index >= _world.names.size())
                        return Refuse("identifier index out of range");
                    const std::string& name = _world.names[index];
                    if (name != ":")
                    {
                        decl.name = name;
                        continue;
                    }

                    // `:` is a decl token whose OPERAND is an ordinary value -- almost
                    // always tag 0x05, an interned GUID -- and that operand is the
                    // prefab reference. Reading `:` as a bare token and letting the
                    // operand fall through to the value handler ends the record: the
                    // declaration is cleared before the entity block that follows ever
                    // sees it. That is what left all 1,230,897 of Everon's placements
                    // with an empty prefabGuid while byte accounting still closed on
                    // 103 / 103 files -- consuming the right number of bytes is not the
                    // same as attributing them to the right field.
                    if (!_c.Has(1))
                        return Refuse("':' has no operand");
                    const uint8_t operand = _c.data[_c.at];
                    _c.at += 1;
                    if (operand == 0x05)
                    {
                        if (!_c.Has(2))
                            return Refuse("':' GUID index truncated");
                        const uint16_t guidIndex = _c.U16();
                        if (guidIndex >= _world.guids.size())
                            return Refuse("':' GUID index out of range");
                        if (decl.parent.empty())
                            decl.parent = _world.guids[guidIndex];
                        continue;
                    }
                    // Any other operand is walked for byte accounting and contributes
                    // no prefab reference. The declaration is deliberately NOT reset:
                    // the class name in front of the colon belongs to the record that
                    // follows.
                    if (!Value(operand, end, decl, inherited, depth))
                        return false;
                    continue;
                }
                case 0x43: // instance name
                {
                    if (!_c.Has(2))
                        return Refuse("instance name truncated");
                    const uint16_t length = _c.U16();
                    if (!_c.Has(length))
                        return Refuse("instance name runs past the buffer");
                    _c.Bytes(length);
                    continue;
                }
                case 0x44: // inline GUID
                {
                    if (!_c.Has(8))
                        return Refuse("inline GUID truncated");
                    decl.prefab = GuidToText(_c.data + _c.at);
                    _c.at += 8;
                    continue;
                }
                case 0x45: // interned GUID
                {
                    if (!_c.Has(2))
                        return Refuse("GUID index truncated");
                    const uint16_t index = _c.U16();
                    if (index >= _world.guids.size())
                        return Refuse("GUID index out of range");
                    decl.prefab = _world.guids[index];
                    continue;
                }
                default:
                    break;
            }

            if (!Value(tag, end, decl, inherited, depth))
                return false;
            decl = Declaration{};
        }
        return _c.at == end ? true : Refuse("record stream overran its block");
    }

    bool Done() const { return _c.at == _c.size; }
    size_t Position() const { return _c.at; }

  private:
    // Named Refuse rather than Fail: the Foundation PCH defines a Fail() logging
    // macro, and a method with that name expands into it.
    bool Refuse(const char* why)
    {
        char message[128];
        std::snprintf(message, sizeof(message), "%s at offset %zu", why, _c.at);
        _world.error = message;
        return false;
    }

    bool Value(uint8_t tag, size_t end, const Declaration& decl, const Declaration& inherited, int depth)
    {
        if ((tag & 0x80u) != 0)
            return Array(static_cast<uint8_t>(tag & 0x7Fu), decl, inherited, depth);

        switch (tag)
        {
            case 0x01: // i32
            {
                if (!_c.Has(4))
                    return Refuse("i32 truncated");
                const int32_t value = static_cast<int32_t>(_c.U32());
                // RFG-134: a river point's width mode (2 = its own FixedWidth).
                if (decl.name == "WidthOverride" && _carrier != nullptr && !_carrier->pointWidthModes.empty())
                    _carrier->pointWidthModes.back() = value;
                return true;
            }
            case 0x02: // two u32 -- EIGHT bytes; four was the census's decisive error
                // Only its PRESENCE is kept, and only on the entity that declares it:
                // it is what tells an importer whether `coords` Y is absolute or an
                // offset above the terrain. See EbinPlacement::hasFlags for the
                // measurement that establishes this.
                // RFG-130: and its two values, (bits set, bits cleared) over the prefab's own
                // flags -- EntityFlags.RELATIVE_Y (0x80000) is what decides the Y reading.
                if (decl.name == "Flags")
                    if (EbinPlacement* current = Current())
                    {
                        if (!_c.Has(8))
                            return Refuse("Flags truncated");
                        current->hasFlags = true;
                        current->flagsSet = _c.U32();
                        current->flagsClear = _c.U32();
                        return true;
                    }
                return Skip(8);
            case 0x05: // interned GUID as a value
            {
                if (!_c.Has(2))
                    return Refuse("interned GUID truncated");
                const uint16_t index = _c.U16();
                if (decl.name == "Material" && _roadIndex != kNoPlacement && index < _world.guids.size())
                    _world.placements[_roadIndex].materialGuid = _world.guids[index];
                else if (decl.name == "Material" && _riverActive && _carrier != nullptr && index < _world.guids.size())
                    _carrier->materialGuid = _world.guids[index];
                return true;
            }
            case 0x06: // f32
            {
                if (!_c.Has(4))
                    return Refuse("f32 truncated");
                const float value = _c.F32();
                if (decl.name == "scale")
                    if (EbinPlacement* current = Current())
                        current->scale = value;
                if (decl.name == "Width" && _roadIndex != kNoPlacement)
                    _world.placements[_roadIndex].width = value;
                // RFG-134: the river generator's own values, onto its spline.
                if (_riverActive && _carrier != nullptr)
                {
                    if (decl.name == "Width")
                        _carrier->width = value;
                    else if (decl.name == "SplineOffsetUp")
                        _carrier->splineOffsetUp = value;
                }
                if (decl.name == "FixedWidth" && _carrier != nullptr && !_carrier->pointWidths.empty())
                    _carrier->pointWidths.back() = value;
                return true;
            }
            case 0x07: // f32[2]
                return Skip(8);
            case 0x08: // f32[3]
            {
                if (!_c.Has(12))
                    return Refuse("f32[3] truncated");
                float v[3];
                v[0] = _c.F32();
                v[1] = _c.F32();
                v[2] = _c.F32();
                if (EbinPlacement* current = Current())
                {
                    if (decl.name == "coords")
                    {
                        current->position[0] = v[0];
                        current->position[1] = v[1];
                        current->position[2] = v[2];
                        current->hasPosition = true;
                    }
                    else if (decl.name == "angles")
                    {
                        current->angles[0] = v[0];
                        current->angles[1] = v[1];
                        current->angles[2] = v[2];
                    }
                }
                // RFG-027: a road's shape. Measured structure, not a guess:
                //
                //   RoadEntity { coords, SplinePoints { ShapePoint { Position } ... },
                //                IsClosedSpline, Type, Width, Material, VScale }
                //
                // Kept against `_roadIndex` and not `Current()` because a `ShapePoint`
                // is itself an entity block: by the time its `Position` is read, the
                // current entity is the point, not the road. Those point entities are
                // then dropped by the no-`coords` rule below, which is why 2,396 road
                // entities looked shapeless and why the class histogram names no point
                // class at all.
                if (decl.name == "Position" && _roadIndex != kNoPlacement)
                {
                    EbinPlacement& road = _world.placements[_roadIndex];
                    road.points.push_back(v[0]);
                    road.points.push_back(v[1]);
                    road.points.push_back(v[2]);
                }
                // RFG-134: a spline carrier's `Points { ShapePoint { Position } }`, kept for a
                // generator child (a river) to build on. Its width slots start "default".
                else if (decl.name == "Position" && _carrier != nullptr)
                {
                    _carrier->points.push_back(v[0]);
                    _carrier->points.push_back(v[1]);
                    _carrier->points.push_back(v[2]);
                    _carrier->pointWidths.push_back(0.0f);
                    _carrier->pointWidthModes.push_back(0);
                }
                return true;
            }
            case 0x09: // f32[4]
                return Skip(16);
            case 0x0B: // bool
            {
                if (!_c.Has(1))
                    return Refuse("bool truncated");
                const uint8_t value = _c.U8();
                if (decl.name == "IsClosedSpline" && _roadIndex != kNoPlacement)
                    _world.placements[_roadIndex].closedSpline = value != 0;
                if (decl.name == "ReverseFlow" && _riverActive && _carrier != nullptr)
                    _carrier->reverseFlow = value != 0;
                return true;
            }
            case 0x0C: // string
            {
                if (!_c.Has(2))
                    return Refuse("string length truncated");
                const uint16_t length = _c.U16();
                return Skip(length);
            }
            case 0x0E:
                return Block(decl, inherited, depth);
            // Never observed in the corpus; the widths are unverified guesses and a
            // file that uses one should say so rather than silently mis-walk.
            case 0x03:
            case 0x04:
            case 0x0A:
            case 0x0F:
                return Refuse("value tag never seen in the measured corpus");
            default:
                return Refuse("unknown value tag");
        }
    }

    bool Array(uint8_t elementTag, const Declaration& decl, const Declaration& inherited, int depth)
    {
        if (!_c.Has(4))
            return Refuse("array count truncated");
        const uint32_t count = _c.U32();

        for (uint32_t i = 0; i < count; ++i)
            if (!Value(elementTag, _c.size, decl, inherited, depth))
                return false;

        return true;
    }

    bool Block(const Declaration& decl, const Declaration& inherited, int depth)
    {
        if (!_c.Has(4))
            return Refuse("block size truncated");
        const size_t sizeAt = _c.at;
        const uint32_t declared = _c.U32();
        if (declared < 4)
            return Refuse("block declares fewer than its own four size bytes");
        const size_t end = sizeAt + declared; // the size includes itself
        if (end > _c.size)
            return Refuse("block runs past the buffer");
        _world.blocks++;

        if (_c.at >= end)
            return true; // an empty block
        const uint8_t first = _c.data[_c.at];

        if (first == 0x00)
        {
            // An entity block: three flag bytes, then a record stream. A placement
            // takes its class and prefab from its own declaration where it has
            // them and from the enclosing $grp where it does not.
            _world.entityBlocks++;
            if (!_c.Has(3))
                return Refuse("entity block header truncated");
            _c.at += 3;

            EbinPlacement placement;
            placement.className = decl.name.empty() ? inherited.name : decl.name;
            const bool isRoad = IsRoadSplineClass(placement.className);
            // RFG-120: only an ANONYMOUS block (a `$grp` instance) takes the enclosing
            // declaration's prefab. A NAMED child with no prefab of its own --
            // `GenericEntity { ID "5622A975337C5640" coords 0 0 -0.443 }` inside a placed
            // villa -- is an override of one of the PREFAB's own children, addressed by ID.
            // Inheriting the parent's prefab drew the whole villa again, nudged by the
            // override's offset: the doubled stair railings at 5009/3962, and 5,643 such
            // duplicate buildings across Everon.
            //
            // RFG-139: except a road generator. `RoadGeneratorEntity` inside a road prefab is not an
            // override of anything -- it draws from its own points -- and the enclosing prefab is
            // where its material comes from (`.et` -> `.emat`). Skipping it left 2,199 of Everon's
            // 2,398 roads on the flat fallback colour.
            if (!decl.Prefab().empty())
                placement.prefabGuid = decl.Prefab();
            else if (decl.name.empty() || isRoad || !EbinPrefabChildOverridesSkipped())
                placement.prefabGuid = inherited.Prefab();

            // A nested entity's transform is LOCAL to the entity that contains it,
            // so the enclosing one is captured BY VALUE here and composed onto the
            // child below. Reading a child's `coords` as world coordinates is what
            // stranded 4,186 of Everon's placements -- 671 of them within 30 m of
            // the map ORIGIN, including 128 houses and the church at 5153/3989 that
            // came out at (0, -114.2, 0). It is only 0.34% of the world, and it is
            // the 0.34% a player notices, because whole buildings go missing rather
            // than shifting slightly.
            //
            // Safe to read the parent here: measured over Everon, all 4,186 nested
            // children have their parent's `coords` record already consumed by the
            // time their block opens, so no second pass is needed.
            const size_t outerIndex = _currentIndex;
            bool parentPositioned = false;
            float parentPos[3] = {0.0f, 0.0f, 0.0f};
            float parentYawDeg = 0.0f;
            float parentScale = 1.0f;
            if (outerIndex != kNoPlacement)
            {
                const EbinPlacement& parent = _world.placements[outerIndex];
                parentPositioned = parent.hasPosition;
                parentPos[0] = parent.position[0];
                parentPos[1] = parent.position[1];
                parentPos[2] = parent.position[2];
                parentYawDeg = parent.angles[1];
                parentScale = parent.scale;
            }

            _world.placements.push_back(placement);
            const size_t index = _world.placements.size() - 1;
            _currentIndex = index;
            const size_t outerRoad = _roadIndex;
            const size_t subtreeStart = _world.placements.size();
            if (isRoad)
                _roadIndex = index;
            // RFG-134: rivers. A carrier's points belong to it; a RiverEntity inside one marks it.
            EbinRiver* const outerCarrier = _carrier;
            const bool outerRiver = _riverActive;
            EbinRiver pendingRiver;
            if (IsSplineCarrierClass(placement.className))
            {
                _carrier = &pendingRiver;
                _riverActive = false;
            }
            else if (placement.className == "RiverEntity" && _carrier != nullptr)
            {
                _riverActive = true;
                _carrier->isRiver = true;
            }
            else if (placement.className == "LakeGeneratorEntity" && _carrier != nullptr)
                _carrier->isLake = true; // RFG-163

            Declaration pass;
            pass.name = placement.className;
            pass.prefab = placement.prefabGuid;
            const bool ok = Records(end, pass, depth + 1);
            // RFG-165: the lake generator's own offset from its shore spline, read while its
            // `coords` are still local (the parent transform is composed just below).
            if (placement.className == "LakeGeneratorEntity" && _carrier != nullptr &&
                _world.placements[index].hasPosition)
                _carrier->lakeOffsetY = _world.placements[index].position[1];

            // push_back may have reallocated, so the entry is addressed by index.
            // RFG-027: a spline entity that declares no `coords` of its own sits AT
            // its parent, not at the world origin. That only started to matter once
            // roads stopped being erased for lacking a position -- before this, the
            // six longest roads on Everon came out at coordinates like [-1013, -561],
            // which is not merely wrong but off the island.
            if (parentPositioned && !_world.placements[index].hasPosition && !_world.placements[index].points.empty())
                _world.placements[index].hasPosition = true;
            if (parentPositioned && _world.placements[index].hasPosition)
            {
                EbinPlacement& child = _world.placements[index];
                // Yaw about Y, matching the basis the .wrp writer builds from the
                // same angle: world = x*aside + y*up + z*dir with aside=(c,0,-s)
                // and dir=(s,0,c). Getting the sign wrong here does not fail
                // loudly -- it scatters children in a ring around their parent.
                const float yaw = parentYawDeg * 0.01745329252f;
                const float c = std::cos(yaw);
                const float s = std::sin(yaw);
                const float lx = child.position[0] * parentScale;
                const float ly = child.position[1] * parentScale;
                const float lz = child.position[2] * parentScale;
                child.position[0] = parentPos[0] + c * lx + s * lz;
                child.position[1] = parentPos[1] + ly;
                child.position[2] = parentPos[2] - s * lx + c * lz;
                child.angles[1] += parentYawDeg;
                child.scale *= parentScale;
            }
            // RFG-134: a carrier that held a river hands it over with its own composed transform.
            if (IsSplineCarrierClass(placement.className) &&
                ((pendingRiver.isRiver && pendingRiver.points.size() >= 6) ||
                 (pendingRiver.isLake && !pendingRiver.isRiver && pendingRiver.points.size() >= 9)))
            {
                const EbinPlacement& carrier = _world.placements[index];
                pendingRiver.position[0] = carrier.position[0];
                pendingRiver.position[1] = carrier.position[1];
                pendingRiver.position[2] = carrier.position[2];
                pendingRiver.yawDeg = carrier.angles[1];
                _world.rivers.push_back(std::move(pendingRiver));
            }
            if (!_world.placements[index].hasPosition && _world.placements[index].points.empty())
                _world.placements.erase(_world.placements.begin() + static_cast<ptrdiff_t>(index));
            // Restoring an INDEX, not a pointer: the push_back above may have
            // reallocated the vector. `outerIndex` is always < index because the
            // parent was pushed first, so the erase cannot have moved it.
            _currentIndex = outerIndex;

            // RFG-027: a road's surface and width are declared on the OUTER
            // `RoadGeneratorEntity`, and the `RoadEntity` children that carry the
            // spline usually restate neither. Propagating on the way out rather than
            // inheriting on the way in is forced by the record order: `Material` and
            // `Width` come AFTER `SplinePoints`, so at the moment a child is read the
            // parent has not met them yet. Measured on Everon this is the difference
            // between 171 and 2,370 roads knowing their own tarmac.
            //
            // Indices are stable here and only here: the subtree is finished, so every
            // erase it was going to do has happened.
            if (isRoad && index < _world.placements.size())
            {
                const std::string material = _world.placements[index].materialGuid;
                const float width = _world.placements[index].width;
                for (size_t i = subtreeStart; i < _world.placements.size(); ++i)
                {
                    EbinPlacement& child = _world.placements[i];
                    if (child.points.empty())
                        continue;
                    if (child.materialGuid.empty())
                        child.materialGuid = material;
                    if (child.width <= 0.0f)
                        child.width = width;
                }
            }
            _roadIndex = outerRoad;
            _carrier = outerCarrier;
            _riverActive = outerRiver;
            return ok;
        }
        if (first == 0x0D || first == 0x43 || first == 0x44 || first == 0x45 || first == 0x0E)
            return Records(end, decl.name.empty() ? inherited : decl, depth + 1);
        if ((first & 0x80u) != 0)
        {
            const uint8_t elementTag = static_cast<uint8_t>(_c.U8() & 0x7Fu);
            if (!Array(elementTag, decl, inherited, depth))
                return false;
            _c.at = end;
            return true;
        }
        // An opaque payload -- every one in the corpus is a world's ASCII BSP tree.
        _world.opaqueBlobs++;
        _c.at = end;
        return true;
    }

    bool Skip(size_t bytes)
    {
        if (!_c.Has(bytes))
            return Refuse("value runs past the buffer");
        _c.at += bytes;
        return true;
    }

    Cursor _c;
    EbinWorld& _world;
    //! Index of the entity currently being read, or kNoPlacement outside one.
    //!
    //! An INDEX and not a pointer: `_world.placements` is a vector that grows while
    //! the walk recurses, so any pointer into it dies at the next push_back. The
    //! child-entity path already addressed its own entry by index for that reason;
    //! the enclosing entity was still being restored through a raw pointer that the
    //! same reallocation could dangle.
    static constexpr size_t kNoPlacement = static_cast<size_t>(-1);
    size_t _currentIndex = kNoPlacement;
    //! The road entity whose subtree is being walked, or kNoPlacement outside one.
    size_t _roadIndex = kNoPlacement;
    EbinRiver* _carrier = nullptr;      //!< RFG-134: the enclosing SplineShapeEntity's pending river
    bool _riverActive = false;           //!< RFG-134: inside its RiverEntity generator

    EbinPlacement* Current() { return _currentIndex == kNoPlacement ? nullptr : &_world.placements[_currentIndex]; }
};

} // namespace

EbinWorld ReadEbin(const void* data, size_t size)
{
    EbinWorld world;
    if (!data || size < 12)
    {
        world.error = "buffer shorter than an EBIN header";
        return world;
    }
    Cursor c{static_cast<const uint8_t*>(data), size, 0};
    if (std::memcmp(c.data, "EBIN", 4) != 0)
    {
        world.error = "not an EBIN container";
        return world;
    }
    c.at = 4;
    world.version = c.U32();
    const uint16_t nameCount = c.U16();
    const uint16_t guidCount = c.U16();

    world.names.reserve(nameCount);
    for (uint16_t i = 0; i < nameCount; ++i)
    {
        if (!c.Has(2))
        {
            world.error = "name table truncated";
            return world;
        }
        const uint16_t length = c.U16();
        if (!c.Has(length))
        {
            world.error = "name runs past the buffer";
            return world;
        }
        world.names.push_back(c.Bytes(length));
    }
    world.guids.reserve(guidCount);
    for (uint16_t i = 0; i < guidCount; ++i)
    {
        if (!c.Has(8))
        {
            world.error = "GUID table truncated";
            return world;
        }
        world.guids.push_back(GuidToText(c.data + c.at));
        c.at += 8;
    }

    Reader reader(c, world);
    Declaration root;
    if (!reader.Records(size, root, 0))
        return world;
    world.consumed = reader.Position();
    if (world.consumed != size)
        world.error = "record stream consumed " + std::to_string(world.consumed) + " of " + std::to_string(size);
    return world;
}

namespace
{
uint32_t WstBe32(const uint8_t* p)
{
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}
template <class T> T WstLe(const uint8_t* p)
{
    T v;
    std::memcpy(&v, p, sizeof(T));
    return v;
}
} // namespace

size_t AppendWorldStatics(const void* data, size_t size, EbinWorld& world, std::string& error)
{
    const auto* b = static_cast<const uint8_t*>(data);
    error.clear();
    if (size < 12 || std::memcmp(b, "FORM", 4) != 0 || std::memcmp(b + 8, "WSTR", 4) != 0)
    {
        error = "not a FORM/WSTR file";
        return 0;
    }
    const uint8_t* pref = nullptr;
    const uint8_t* head = nullptr;
    size_t prefSize = 0, headSize = 0, gridBegin = 0, gridEnd = 0;
    uint32_t version = 0;
    for (size_t o = 12; o + 8 <= size;)
    {
        const uint32_t chunk = WstBe32(b + o + 4);
        if (chunk > size - o - 8)
        {
            error = "chunk runs past the end of the file";
            return 0;
        }
        const uint8_t* body = b + o + 8;
        if (std::memcmp(b + o, "VERS", 4) == 0 && chunk >= 4)
            version = WstLe<uint32_t>(body);
        else if (std::memcmp(b + o, "PREF", 4) == 0)
            pref = body, prefSize = chunk;
        else if (std::memcmp(b + o, "HEAD", 4) == 0)
            head = body, headSize = chunk;
        else if (std::memcmp(b + o, "GRID", 4) == 0)
            gridBegin = o + 8, gridEnd = o + 8 + chunk;
        o += 8 + chunk;
    }
    if (version != 1)
    {
        error = "WSTR version " + std::to_string(version) + " (reader knows 1)";
        return 0;
    }
    if (!pref || !head || headSize < 24 || gridEnd == 0)
    {
        error = "missing PREF, HEAD or GRID";
        return 0;
    }
    // PREF: length-prefixed "{GUID}path\0" strings, indexed by the GRID's groups.
    std::vector<std::string> guids;
    for (size_t o = 0; o + 4 <= prefSize;)
    {
        const uint32_t n = WstLe<uint32_t>(pref + o);
        if (n > prefSize - o - 4)
        {
            error = "PREF entry runs past its chunk";
            return 0;
        }
        std::string s(reinterpret_cast<const char*>(pref + o + 4), n);
        while (!s.empty() && s.back() == '\0')
            s.pop_back();
        std::string guid;
        if (s.size() > 2 && s[0] == '{')
            if (const size_t close = s.find('}'); close != std::string::npos)
                guid = s.substr(1, close - 1);
        for (char& c : guid)
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        guids.push_back(std::move(guid));
        o += 4 + n;
    }
    // HEAD: int32 bounds minX minZ maxX maxZ, total instances, cell size (m), then per occupied
    // cell (key = z << 16 | x, prefab groups, instances, absolute file offset of its GRID data).
    const int32_t total = WstLe<int32_t>(head + 16);
    const size_t before = world.placements.size();
    if (total > 0)
        world.placements.reserve(before + size_t(total));
    for (size_t h = 24; h + 16 <= headSize; h += 16)
    {
        const uint32_t groups = WstLe<uint32_t>(head + h + 4);
        const uint32_t count = WstLe<uint32_t>(head + h + 8);
        const uint32_t at = WstLe<uint32_t>(head + h + 12);
        const uint64_t need = uint64_t(groups) * 8 + uint64_t(count) * 36;
        if (at < gridBegin || at > gridEnd || need > gridEnd - at)
        {
            error = "a cell's instances run outside the GRID chunk";
            world.placements.resize(before);
            return 0;
        }
        // Groups: (cumulative instance end, prefab index), then `count` 36-byte instances:
        // position xyz (absolute, Y up), uniform scale, rotation quaternion xyzw, flags.
        const uint8_t* g = b + at;
        const uint8_t* inst = g + size_t(groups) * 8;
        uint32_t first = 0;
        for (uint32_t k = 0; k < groups; ++k)
        {
            const uint32_t end = WstLe<uint32_t>(g + k * 8);
            const uint32_t prefab = WstLe<uint32_t>(g + k * 8 + 4);
            if (end < first || end > count || prefab >= guids.size())
            {
                error = "a cell's prefab group is out of range";
                world.placements.resize(before);
                return 0;
            }
            for (uint32_t i = first; i < end; ++i)
            {
                const uint8_t* r = inst + size_t(i) * 36;
                EbinPlacement p;
                p.className = "WorldStatic";
                p.prefabGuid = guids[prefab];
                p.position[0] = WstLe<float>(r);
                p.position[1] = WstLe<float>(r + 4);
                p.position[2] = WstLe<float>(r + 8);
                p.hasPosition = true;
                p.scale = WstLe<float>(r + 12);
                const double qx = WstLe<float>(r + 16), qy = WstLe<float>(r + 20), qz = WstLe<float>(r + 24),
                             qw = WstLe<float>(r + 28);
                // Textbook rotation of the quaternion (its tilt follows the slope under each tree,
                // the conjugate's does not -- 3,441 tilted Everon trees), decomposed into the
                // .ent's own convention: angles = (pitch X, yaw Y, roll Z) degrees with
                // R = Ry(yaw) Rx(pitch) Rz(roll), the textbook form the placement path rebuilds.
                const double r02 = 2 * (qx * qz + qy * qw), r22 = 1 - 2 * (qx * qx + qy * qy);
                const double r12 = 2 * (qy * qz - qx * qw);
                const double r10 = 2 * (qx * qy + qz * qw), r11 = 1 - 2 * (qx * qx + qz * qz);
                constexpr double toDeg = 57.29577951308232;
                p.angles[0] = float(std::asin(std::fmax(-1.0, std::fmin(1.0, -r12))) * toDeg);
                p.angles[1] = float(std::atan2(r02, r22) * toDeg);
                p.angles[2] = float(std::atan2(r10, r11) * toDeg);
                // The stored Y is absolute (Everon median 50.9 m, sea plants at -55 m): the same
                // answer the .ent gave these instances before they moved here (`Flags 0 0x80000`).
                p.hasFlags = true;
                p.flagsSet = 0;
                p.flagsClear = 0x80000u;
                world.placements.push_back(std::move(p));
            }
            first = end;
        }
    }
    return world.placements.size() - before;
}

} // namespace Poseidon::Asset::Formats::Enfusion
