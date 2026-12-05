#include <Poseidon/World/Entities/Infantry/SoldierOldCommon.hpp>
#include <Poseidon/World/Entities/Infantry/ManAnimSets.hpp>
#include <Poseidon/Dev/Diag/OpDiag.hpp> // OpDiag hooks (from Open Malprave), empty unless POSEIDON_DIAG
#include <Poseidon/IO/ParamFileExt.hpp>
#include <algorithm>
#include <map>
#include <Poseidon/Game/Compat/Arma1Compat.hpp>
#include <Poseidon/World/Weather/MudField.hpp>
#include <Poseidon/Graphics/Rendering/Effects/MuzzleBurst.hpp> // BOOM-005
#include <Poseidon/World/Weather/SandField.hpp>
#include <Poseidon/Core/Application.hpp>
#include <Poseidon/Input/InputSubsystem.hpp>
#include <Poseidon/UI/Settings/AspectRatio.hpp>
#include <Poseidon/Foundation/Algorithms/Qsort.hpp>
#include <Poseidon/Foundation/Common/FltOpts.hpp>
#include <Poseidon/Foundation/Containers/Array.hpp>
#include <Poseidon/Foundation/Containers/BankArray.hpp>
#include <Poseidon/Foundation/Containers/StaticArray.hpp>
#include <Poseidon/Foundation/Enums/EnumNames.hpp>
#include <Poseidon/Foundation/Framework/DebugLog.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Foundation/Math/Math3D.hpp>
#include <Poseidon/Foundation/Math/Math3DP.hpp>
#include <Poseidon/Foundation/Math/MathDefs.hpp>
#include <Poseidon/Foundation/Memory/FastAlloc.hpp>
#include <Poseidon/Foundation/Strings/RString.hpp>
#include <Poseidon/Foundation/Time/Time.hpp>
#include <Poseidon/Foundation/Types/Pointers.hpp>
#include <Poseidon/Foundation/Types/RemoveLinks.hpp>
#include <Poseidon/Foundation/platform.hpp>
#include <Random/randomGen.hpp>


#include <cctype>
#include <chrono>
#include <cstring>
#include <cstdint>
#include <set>
#include <unordered_map>
#include <string>
#include <Poseidon/World/Entities/Weapons/RecoilTuning.hpp>

namespace Poseidon
{
using namespace Foundation;
using Foundation::EnumName;

static bool A3GearReachesNeck(const LODShape* gear); // below, with AllVerticesWeighted

bool Man::CastProxyShadow(int level, int index) const
{
    return true;
}

namespace
{
// A held item (rifle, launcher, binocular) is drawn with a DIFFERENT model than the proxy
// placeholder it replaces. The proxy's matrix already carries the placeholder's own
// source-origin offset (ShapeAdapter); undo it here, and add the drawn model's
// (HeldModelSourceOrigin). Both are zero for every OFP/CWA model, so nothing changes there;
// an Arma ODOL model is stored around its bounding centre, and the corepatch M16A4 (centre
// 0.98 m up, 0.48 m along) was drawn at its bearer's feet without this.
Matrix4 HeldModelPlaceholderUndo(const ProxyObject& proxy)
{
    const LODShapeWithShadow* placeholder = proxy.obj ? proxy.obj->GetShape() : nullptr;
    if (!placeholder || placeholder->AnimationOrigin().SquareSize() < 1e-8f)
        return MIdentity;
    return Matrix4(MTranslation, placeholder->AnimationOrigin());
}

Matrix4 HeldModelSourceOrigin(const LODShapeWithShadow* drawn)
{
    if (!drawn || drawn->AnimationOrigin().SquareSize() < 1e-8f)
        return MIdentity;
    return Matrix4(MTranslation, -drawn->AnimationOrigin());
}

// Does a proxy's name end with `tail` (lower case, "weapon_slots\top"), whatever its case?
bool ProxyNameEndsWith(const char* name, const RString& tail)
{
    const size_t n = name ? std::strlen(name) : 0, t = tail.GetLength();
    if (t == 0 || n < t)
        return false;
    const char* end = name + (n - t);
    for (size_t i = 0; i < t; i++)
        if (std::tolower(static_cast<unsigned char>(end[i])) != static_cast<unsigned char>(tail.Data()[i]))
            return false;
    return n == t || end[-1] == '\\' || end[-1] == '/';
}

// OP_A2_PROXYLOG=1, first person: where the view-pilot LOD's arms, fingers and collar land
// against the same bones of LOD 0 posed with the same palette, what sits in front of the eye,
// and which textures the LOD draws with. The Arma 2 first-person view showed spread pink
// fingers (USMC) or a piece of gear filling the bottom of the screen (FR, ACR), while the
// same soldiers looked right from outside.
void LogViewLodPose(LODShapeWithShadow* lshape, const WeightInfo& weights, int level, const Matrix4Array& matrix,
                    Vector3Par eye)
{
    static const bool enabled = [] {
        const char* e = std::getenv("OP_A2_PROXYLOG");
        return e && *e == '1';
    }();
    if (!enabled || !lshape)
        return;
    static DWORD last = 0;
    static bool texturesLogged = false;
    const DWORD now = Poseidon::Foundation::GlobalTickCount();
    if (now - last < 2000)
        return;
    last = now;
    Shape* view = lshape->Level(level);
    if (!view)
        return;
    // posed centroid of a named selection, from the palette (weights as AnimationRT applies them)
    const auto posed = [&](int lod, const char* name, Vector3& out, int& count, float& weightSum) -> bool
    {
        Shape* s = lshape->Level(lod);
        if (!s)
            return false;
        const int si = s->FindNamedSel(name);
        if (si < 0)
            return false;
        const NamedSelection& sel = s->NamedSel(si);
        const AnimationRTWeights& w = weights[lod];
        Vector3 sum = VZero;
        count = 0;
        weightSum = 0;
        for (int i = 0; i < sel.Size(); i++)
        {
            const int v = sel[i];
            const Vector3 orig = s->OriginalPosValid() ? s->OrigPos(v) : s->Pos(v);
            const AnimationRTWeight& wg = w[v];
            Vector3 p = VZero;
            float ws = 0;
            for (int k = 0; k < wg.Size(); k++)
            {
                const int bone = wg[k].GetSel();
                if (bone < 0 || bone >= matrix.Size())
                    continue;
                p += matrix[bone].FastTransform(orig) * wg[k].GetWeight();
                ws += wg[k].GetWeight();
            }
            if (ws <= 0)
                continue;
            sum += p;
            weightSum += ws;
            count++;
        }
        if (count > 0)
        {
            out = sum / float(count);
            weightSum /= float(count);
        }
        return count > 0;
    };
    LOG_INFO(Graphics, "A2 view LOD: level {} res {} of {} bones {} eye {:.2f},{:.2f},{:.2f} verts {} (lod 0: {})", level,
             lshape->Resolution(level), (const char*)lshape->GetName(), matrix.Size(), eye.X(), eye.Y(), eye.Z(), view->NPos(),
             lshape->Level(0) ? lshape->Level(0)->NPos() : 0);
    static const char* const names[] = {"head",          "neck1",          "spine3",         "leftshoulder",
                                        "leftforearm",   "lefthand",       "lefthandindex3", "lefthandthumb3",
                                        "rightforearm",  "righthand",      "righthandindex3", "weapon"};
    for (const char* name : names)
    {
        Vector3 a = VZero, b = VZero;
        int na = 0, nb = 0;
        float wa = 0, wb = 0;
        const bool hasA = posed(level, name, a, na, wa);
        const bool hasB = posed(0, name, b, nb, wb);
        if (!hasA && !hasB)
            continue;
        LOG_INFO(Graphics,
                 "A2 view LOD bone {}: view {} verts at {:.2f},{:.2f},{:.2f} (weight {:.2f}) | lod 0 {} verts at "
                 "{:.2f},{:.2f},{:.2f} (weight {:.2f}) | apart {:.2f} m",
                 name, na, a.X(), a.Y(), a.Z(), wa, nb, b.X(), b.Y(), b.Z(), wb, hasA && hasB ? a.Distance(b) : -1.0f);
    }
    // what the drawn (CPU-skinned) view LOD puts in front of the eye: model +z is forward
    int ahead = 0, unweighted = 0;
    Vector3 nearest = VZero;
    float nearestD = 1e9f;
    Vector3 mn(1e9f, 1e9f, 1e9f), mx(-1e9f, -1e9f, -1e9f);
    const AnimationRTWeights& vw = weights[level];
    for (int v = 0; v < view->NPos(); v++)
    {
        if (vw[v].Size() <= 0)
            unweighted++;
        const Vector3 d = view->Pos(v) - eye;
        if (d.Z() < 0.03f || fabs(d.X()) > d.Z() * 0.8f || fabs(d.Y()) > d.Z() * 0.5f)
            continue;
        ahead++;
        mn = Vector3(std::min(mn.X(), d.X()), std::min(mn.Y(), d.Y()), std::min(mn.Z(), d.Z()));
        mx = Vector3(std::max(mx.X(), d.X()), std::max(mx.Y(), d.Y()), std::max(mx.Z(), d.Z()));
        if (d.Size() < nearestD)
        {
            nearestD = d.Size();
            nearest = d;
        }
    }
    LOG_INFO(Graphics,
             "A2 view LOD in view of the eye: {} of {} vertices (unweighted {}), relative box {:.2f},{:.2f},{:.2f} .. "
             "{:.2f},{:.2f},{:.2f}, nearest {:.2f},{:.2f},{:.2f}",
             ahead, view->NPos(), unweighted, mn.X(), mn.Y(), mn.Z(), mx.X(), mx.Y(), mx.Z(), nearest.X(), nearest.Y(),
             nearest.Z());
    if (!texturesLogged)
    {
        texturesLogged = true;
        for (int i = 0; i < view->NSections(); i++)
        {
            const ShapeSection& sec = view->GetSection(i);
            Texture* tex = sec.properties.GetTexture();
            LOG_INFO(Graphics, "A2 view LOD section {}: texture {} special {:x}", i,
                     tex ? (const char*)tex->GetName() : "(none)", sec.properties.Special());
        }
    }
}
} // namespace

Object* Man::GetProxy(LODShapeWithShadow*& shape, int level, Matrix4& transform, Matrix4& invTransform,
                      const FrameBase& parentPos, int i) const
{
    // draw visible guns / weapons
    Shape* sShape = _shape->LevelOpaque(level);
    const ManType* type = Type();

    const WeightInfo& weights = type->GetWeights();
    const AnimationRTWeights& wgt = weights[level];

    if (Type()->_nvGogglesProxyIndex[level] == i)
    {
        // night vision
        // check if night vision should be shown
        if (!IsNVWanted() || !IsNVEnabled())
        {
            return nullptr;
        }
    }
    const ProxyObject& proxy = sShape->Proxy(i);
    if (proxy.selection < 0 || proxy.selection >= sShape->NNamedSel())
        return nullptr;
    const NamedSelection& sel = sShape->NamedSel(proxy.selection);
    if (sel.Size() <= 0)
        return nullptr;
    int point = sel[0];
    if (point < 0 || point >= wgt.Size() || wgt[point].Size() <= 0)
        return nullptr; // see DrawProxies: an Arma 2 proxy without skeleton weight
    const AnimationRTWeight& wg = wgt[point];
    int matIndex = wg[0].GetSel();

    const WeaponType* weapon = nullptr;
    LODShapeWithShadow* pshape = nullptr;
    if (matIndex == type->_rpgMatIndex)
    {
        if (!_showSecondaryWeapon)
        {
            return nullptr;
        }

        int index = FindWeaponType(MaskSlotSecondary, MaskSlotPrimary);
        if (index >= 0)
        {
            weapon = GetWeaponSystem(index);
            pshape = weapon->_model;
            if (_currentWeapon >= 0 && _currentWeapon < NMagazineSlots())
            {
                const MagazineSlot& slot = GetMagazineSlot(_currentWeapon);
                if (slot._weapon == weapon && slot._magazine && slot._magazine->_ammo > 0)
                {
                    LODShapeWithShadow* special = slot._magazine->_type->_model;
                    if (special)
                    {
                        pshape = special;
                    }
                }
            }
            weapon = nullptr; // store only primary weapon
        }
    }
    else if (matIndex == type->_gunMatIndex)
    {
        if (!_showPrimaryWeapon)
        {
            return nullptr;
        }

        int index = FindWeaponType(MaskSlotPrimary);
        if (index >= 0)
        {
            weapon = GetWeaponSystem(index);
            pshape = weapon->_model;
            if (_currentWeapon >= 0 && _currentWeapon < NMagazineSlots())
            {
                const MagazineSlot& slot = GetMagazineSlot(_currentWeapon);
                if (slot._weapon == weapon && slot._magazine && slot._magazine->_ammo > 0)
                {
                    LODShapeWithShadow* special = slot._magazine->_type->_model;
                    if (special)
                    {
                        pshape = special;
                    }
                }
            }
        }
    }
    else if (matIndex == type->_handMatIndex)
    {
        if (ShowItemInHand())
        {
            const WeaponType* weapon = Poseidon::FindBinocularWeapon(_weapons);
            if (weapon)
            {
                pshape = weapon->_model;
            }
        }
    }
    else if (matIndex == type->_rightHandMatIndex)
    {
        if (ShowItemInRightHand())
        {
            const WeaponType* weapon = Poseidon::FindBinocularWeapon(_weapons);
            if (weapon)
            {
                pshape = weapon->_model;
            }
        }
        if (ShowHandGun())
        {
            const WeaponType* weapon = nullptr;
            for (int i = 0; i < NWeaponSystems(); i++)
            {
                if (GetWeaponSystem(i)->_weaponType & MaskSlotHandGun)
                {
                    weapon = GetWeaponSystem(i);
                    break;
                }
            }
            if (weapon)
            {
                pshape = weapon->_model;
            }
        }
    }

    if (!pshape)
    {
        return nullptr;
    }

    Matrix4 animTransform = AnimateProxyMatrix(level, proxy);

    animTransform.Orthogonalize();
    transform = transform * animTransform * HeldModelPlaceholderUndo(proxy);

    // if shape is reversed, reverse orientation
    if (pshape->Remarks() & REM_REVERSED)
    {
        Matrix4 swapM(MScale, -1, +1, -1);
        transform = transform * swapM;
    }
    transform = transform * HeldModelSourceOrigin(pshape);
    invTransform = transform.InverseScaled();

    shape = pshape;
    return proxy.obj;
}

int Man::GetProxyComplexity(int level, const FrameBase& pos, float dist2) const
{
    int nFaces = base::GetProxyComplexity(level, pos, dist2);
    // Note: calculate weapons complexity
    return nFaces;
}

namespace
{
// Once per model and LOD: which proxy could not be placed, so a missing weapon names itself.
void ReportUnweightedProxy(const LODShapeWithShadow* shape, int level, const ProxyObject& proxy, const char* why)
{
    static std::set<std::string> reported;
    const std::string key = std::string(shape ? (const char*)shape->Name() : "?") + "#" + std::to_string(level) + "#" +
                            std::string((const char*)proxy.name);
    if (reported.insert(key).second)
        LOG_WARN(Graphics, "Man proxy '{}' on {} level {} not drawn: {}", (const char*)proxy.name,
                 shape ? (const char*)shape->Name() : "?", level, why);
}
} // namespace

Matrix4 Man::HeldModelPointCorrection(const ProxyObject& proxy, const WeaponType* weapon) const
{
    // DrawProxies draws the weapon with AnimateProxyMatrix * PlaceholderUndo * [reversed] *
    // SourceOrigin. GetWeaponPoint used AnimateProxyMatrix alone, so on an Arma 1 rifle stored
    // about its bounding centre the flash sat that far off the barrel (the owner: M16A4,
    // M4A1 QDS, MK12 SPR "too far inward"). A reversed model's memory points are already in
    // the turned frame, so its origin shift is turned with it (R * O * R, R its own inverse).
    Matrix4 out = HeldModelPlaceholderUndo(proxy);
    const LODShapeWithShadow* model = weapon ? weapon->_model.GetRef() : nullptr;
    const Matrix4 origin = HeldModelSourceOrigin(model);
    if (model && (model->Remarks() & REM_REVERSED))
    {
        const Matrix4 swap(MScale, -1, +1, -1);
        out = out * (swap * origin * swap);
    }
    else
        out = out * origin;
    return out;
}

bool Man::HeldWeaponTransform(int level, const WeaponType* weapon, Matrix4& out) const
{
    if (!weapon || !weapon->_model || level < 0 || level >= _shape->NLevels())
        return false;
    const ManType* type = Type();
    // a pistol is drawn on the right hand's proxy (DrawProxies, ShowHandGun): without it the
    // Arma 1 M9's 3D sight found no weapon and the view showed none (owner, 2026-10-25)
    const int wantMat = (weapon->_weaponType & MaskSlotPrimary)     ? type->_gunMatIndex
                        : (weapon->_weaponType & MaskSlotSecondary) ? type->_rpgMatIndex
                        : (weapon->_weaponType & MaskSlotHandGun)   ? type->_rightHandMatIndex
                                                                    : -1;
    if (wantMat < 0)
        return false;
    const Shape* sShape = _shape->LevelOpaque(level);
    const AnimationRTWeights& wgt = type->GetWeights()[level];
    for (int i = 0; i < sShape->NProxies(); i++)
    {
        const ProxyObject& proxy = sShape->Proxy(i);
        if (proxy.selection < 0 || proxy.selection >= sShape->NNamedSel())
            continue;
        const NamedSelection& sel = sShape->NamedSel(proxy.selection);
        if (sel.Size() <= 0)
            continue;
        const int point = sel[0];
        if (point < 0 || point >= wgt.Size() || wgt[point].Size() <= 0 || wgt[point][0].GetSel() != wantMat)
            continue;
        // DrawProxies' chain for this proxy, less the man's world transform
        Matrix4 t = AnimateProxyMatrix(level, proxy) * HeldModelPlaceholderUndo(proxy);
        if (weapon->_model->Remarks() & REM_REVERSED)
            t = t * Matrix4(MScale, -1, +1, -1);
        out = t * HeldModelSourceOrigin(weapon->_model);
        return true;
    }
    return false;
}

void Man::DrawProxies(int level, ClipFlags clipFlags, const Matrix4& transform, const Matrix4& invTransform,
                      float dist2, float z2, const LightList& lights)
{
    base::DrawProxies(level, clipFlags, transform, invTransform, dist2, z2, lights);

    Shape* sShape = _shape->LevelOpaque(level);
    const ManType* type = Type();

    const WeightInfo& weights = type->GetWeights();
    const AnimationRTWeights& wgt = weights[level];

    for (int i = 0; i < sShape->NProxies(); i++)
    {
        if (Type()->_nvGogglesProxyIndex[level] == i)
        {
            // night vision
            // check if night vision should be shown
            if (!IsNVWanted() || !IsNVEnabled() || !_showHead)
            {
                continue;
            }
        }
        const ProxyObject& proxy = sShape->Proxy(i);
        // A proxy whose selection has no point, or whose point carries no skeleton weight,
        // cannot be placed on the skeleton. OFP models never do this; Arma 2 ODOL can (its
        // skinning lives in per-vertex bone references), and indexing past the end here was
        // the first-frame 0xC0000005 with Arma 2 soldiers. Such a proxy is not drawn.
        if (proxy.selection < 0 || proxy.selection >= sShape->NNamedSel())
            continue;
        const NamedSelection& sel = sShape->NamedSel(proxy.selection);
        if (sel.Size() <= 0)
        {
            ReportUnweightedProxy(_shape, level, proxy, "selection has no point");
            continue;
        }
        int point = sel[0];
        if (point < 0 || point >= wgt.Size() || wgt[point].Size() <= 0)
        {
            ReportUnweightedProxy(_shape, level, proxy, "point has no skeleton weight");
            continue;
        }
        const AnimationRTWeight& wg = wgt[point];
        int matIndex = wg[0].GetSel();

        const WeaponType* weapon = nullptr;
        const WeaponType* held = nullptr; // the weapon drawn here, for its Arma 3 attachments
        LODShapeWithShadow* pshape = nullptr;
        const AnimationAnimatedTexture* animFire = nullptr;
        const int gearSlot = type->A3GearSlotOf(level, i);
        if (gearSlot >= 0)
        {
            // Arma 3: the head and what the class wears. In first person neither the head
            // nor the helmet is drawn in front of the eye.
            const bool onHead = gearSlot == ManType::A3GearHead || gearSlot == ManType::A3GearHeadgear ||
                                gearSlot == ManType::A3GearGoggles || gearSlot == ManType::A3GearNVG;
            if (onHead && (!_showHead || level == type->_insideView))
                continue;
            // A body without an \proxies\nvg placeholder (C_man_1's poloshirt, the arsenal man) showed no night
            // vision goggles at all: there they are skinned to his head bones, drawn once with his head.
            if (gearSlot == ManType::A3GearHead)
            {
                bool nvgSlot = false;
                for (int k = 0; k < sShape->NProxies() && !nvgSlot; k++)
                    nvgSlot = type->A3GearSlotOf(level, k) == ManType::A3GearNVG;
                LODShapeWithShadow* nvg = _a3GearSet[ManType::A3GearNVG] ? _a3GearShape[ManType::A3GearNVG].GetRef()
                                                                         : type->_a3Gear[ManType::A3GearNVG].GetRef();
                if (!nvgSlot && nvg)
                {
                    const bool drawn = DrawSkinnedA3Gear(ManType::A3GearNVG, nvg, level, transform, dist2, z2, lights);
                    static int told = 0;
                    if (told < 8)
                    {
                        ++told;
                        LOG_INFO(Graphics, "Arma 3: {} has no NVG placeholder at level {}; {} skinned to the head: {}",
                                 (const char*)_shape->GetName(), level, (const char*)nvg->GetName(), drawn);
                    }
                }
            }
            // the head of his face (CfgFaces >> head) where he has one, else the class's
            pshape = gearSlot == ManType::A3GearHead ? (_a2Head ? _a2Head.GetRef() : proxy.obj->GetShape())
                     : _a3GearSet[gearSlot]           ? _a3GearShape[gearSlot].GetRef()
                                                      : type->_a3Gear[gearSlot].GetRef();
            if (!pshape)
                continue; // nothing worn there
            // OP_A3_GEARLOG=1: once per worn model, where it lies against the body and the head (Arma 3 helmets sat
            // 4-5 cm low when skinned, goggles inside the head; rigid, the goggles did not show at all)
            static const bool gearLog = [] {
                const char* e = std::getenv("OP_A3_GEARLOG");
                return e && *e == '1';
            }();
            if (gearLog)
            {
                static std::set<const LODShape*> told;
                if (told.insert(pshape).second && told.size() < 40)
                {
                    const Matrix4 at = AnimateProxyMatrix(level, proxy);
                    const auto v = [](Vector3Par x) { return fmt::format("{:.3f},{:.3f},{:.3f}", x.X(), x.Y(), x.Z()); };
                    LOG_INFO(Graphics,
                             "A3 gear slot {} {}: AO {} BC {} min {} max {} reversed {} | body {} AO {} BC {} reversed {} | "
                             "head {} AO {} | proxy '{}' at {} up {} dir {}",
                             gearSlot, (const char*)pshape->GetName(), v(pshape->AnimationOrigin()),
                             v(pshape->BoundingCenter()), v(pshape->Min()), v(pshape->Max()),
                             (pshape->Remarks() & REM_REVERSED) != 0, (const char*)_shape->GetName(),
                             v(_shape->AnimationOrigin()), v(_shape->BoundingCenter()),
                             (_shape->Remarks() & REM_REVERSED) != 0,
                             _a2Head ? (const char*)_a2Head->GetName() : "-", _a2Head ? v(_a2Head->AnimationOrigin()) : "-",
                             (const char*)proxy.name, v(at.Position()), v(at.DirectionUp()), v(at.Direction()));
                }
            }
            // his head skinned like an Arma 2 head (neck and collar follow his neck and spine), and what
            // he wears, skinned to his bones where the model is weighted to them
            if (gearSlot == ManType::A3GearHead && _a2Head && pshape == _a2Head.GetRef() &&
                DrawArma2Head(level, transform, dist2, z2, lights, true))
                continue;
            // Helmets, goggles and NVG stay rigid on the head bone: skinned like the vest (placed by the models'
            // animation origins) a helmet sat 4-5 cm low over the eyes and the goggles inside the face (VR, d5752c8).
            static const bool skinHeadGear = [] {
                const char* e = std::getenv("OP_A3_SKIN_HEADGEAR");
                return e && *e == '1';
            }();
            const bool headGear = gearSlot == ManType::A3GearHeadgear || gearSlot == ManType::A3GearGoggles ||
                                  gearSlot == ManType::A3GearNVG;
            // ... except what also hangs on the neck or shoulders (balaclavas, scarves, the CSAT helmet's neck
            // guard): rigid on the head it stood off the collar whenever he turned or bent his head
            // ... and the night vision goggles: rigid at \proxies\nvg they hung up to 0.9 m above his head, unseen
            if (gearSlot != ManType::A3GearHead &&
                (!headGear || skinHeadGear || gearSlot == ManType::A3GearNVG || A3GearReachesNeck(pshape)) &&
                DrawSkinnedA3Gear(gearSlot, pshape, level, transform, dist2, z2, lights))
                continue;
            // night vision goggles are modelled in the man's frame, not at the proxy: rigid there they hung about a
            // metre above his head (ENVG-II in tests_seat4_fb8c452). Not skinned at this LOD: not drawn at all.
            if (gearSlot == ManType::A3GearNVG)
                continue;
        }
        else if (matIndex == type->_rpgMatIndex)
        {
            if (!_showSecondaryWeapon)
            {
                continue;
            }

            int index = FindWeaponType(MaskSlotSecondary, MaskSlotPrimary);
            if (index >= 0)
            {
                weapon = GetWeaponSystem(index);
                pshape = weapon->_model;
                animFire = &weapon->_animFire;
                if (_currentWeapon >= 0 && _currentWeapon < NMagazineSlots())
                {
                    const MagazineSlot& slot = GetMagazineSlot(_currentWeapon);
                    if (slot._weapon == weapon && slot._magazine && slot._magazine->_ammo > 0)
                    {
                        LODShapeWithShadow* special = slot._magazine->_type->_model;
                        if (special)
                        {
                            pshape = special;
                            animFire = &slot._magazine->_type->_animFire;
                        }
                    }
                }
                held = weapon;
                weapon = nullptr; // store only primary weapon
            }
        }
        else if (matIndex == type->_gunMatIndex)
        {
            if (!_showPrimaryWeapon)
            {
                continue;
            }

            int index = FindWeaponType(MaskSlotPrimary);
            if (index >= 0)
            {
                weapon = GetWeaponSystem(index);
                pshape = weapon->_model;
                animFire = &weapon->_animFire;
                if (_currentWeapon >= 0 && _currentWeapon < NMagazineSlots())
                {
                    const MagazineSlot& slot = GetMagazineSlot(_currentWeapon);
                    if (slot._weapon == weapon && slot._magazine && slot._magazine->_ammo > 0)
                    {
                        LODShapeWithShadow* special = slot._magazine->_type->_model;
                        if (special)
                        {
                            pshape = special;
                            animFire = &slot._magazine->_type->_animFire;
                        }
                    }
                }
            }
        }
        else if (matIndex == type->_handMatIndex)
        {
            if (ShowItemInHand())
            {
                weapon = Poseidon::FindBinocularWeapon(_weapons);
                if (weapon)
                {
                    pshape = weapon->_model;
                }
            }
        }
        else if (matIndex == type->_rightHandMatIndex)
        {
            if (ShowItemInRightHand())
            {
                weapon = Poseidon::FindBinocularWeapon(_weapons);
                if (weapon)
                {
                    pshape = weapon->_model;
                }
            }
            if (ShowHandGun())
            {
                for (int i = 0; i < NWeaponSystems(); i++)
                {
                    if (GetWeaponSystem(i)->_weaponType & MaskSlotHandGun)
                    {
                        weapon = GetWeaponSystem(i);
                        break;
                    }
                }
                if (weapon)
                {
                    pshape = weapon->_model;
                    animFire = &weapon->_animFire;
                    if (_currentWeapon >= 0 && _currentWeapon < NMagazineSlots())
                    {
                        const MagazineSlot& slot = GetMagazineSlot(_currentWeapon);
                        if (slot._weapon == weapon && slot._magazine && slot._magazine->_ammo > 0)
                        {
                            LODShapeWithShadow* special = slot._magazine->_type->_model;
                            if (special)
                            {
                                pshape = special;
                                animFire = &slot._magazine->_type->_animFire;
                            }
                        }
                    }
                }
            }
        }
        else if (Type()->_nvGogglesProxyIndex[level] == i)
        {
            pshape = proxy.obj->GetShape();
        }

        if (!pshape)
        {
            continue;
        }
        if (!held)
            held = weapon;

        Matrix4 animTransform = AnimateProxyMatrix(level, proxy);

        Matrix4 pTransform = transform * animTransform * HeldModelPlaceholderUndo(proxy);

        // OP_A2_PROXYLOG=1: where a held weapon lands, the player against one other man,
        // every two seconds (the player's rifle was drawn at his feet, the AI's in hand).
        static const bool proxyLog = [] {
            const char* e = std::getenv("OP_A2_PROXYLOG");
            return e && *e == '1';
        }();
        if (proxyLog && matIndex == type->_gunMatIndex)
        {
            static DWORD lastPlayer = 0, lastOther = 0;
            const bool isPlayer = GWorld && GWorld->CameraOn() == this;
            DWORD& last = isPlayer ? lastPlayer : lastOther;
            const DWORD now = Poseidon::Foundation::GlobalTickCount();
            if (now - last > 2000)
            {
                last = now;
                const Vector3 ap = animTransform.Position();
                const Vector3 gp = _gunTrans.Position();
                LOG_INFO(Graphics,
                         "A2 proxy {}: level {} res {} insideView {} proxy '{}' shape {} anim pos {:.2f},{:.2f},{:.2f} "
                         "up {:.2f},{:.2f},{:.2f} gunIdent {} gunTrans pos {:.2f},{:.2f},{:.2f} aimX {:.3f} aimY {:.3f} "
                         "move {} cam {}",
                         isPlayer ? "PLAYER" : "other", level, _shape->Resolution(level), type->_insideView,
                         (const char*)proxy.name, (const char*)pshape->Name(), ap.X(), ap.Y(), ap.Z(),
                         animTransform.DirectionUp().X(), animTransform.DirectionUp().Y(),
                         animTransform.DirectionUp().Z(), _gunTransIdent, gp.X(), gp.Y(), gp.Z(), _gunXRot, _gunYRot,
                         (const char*)Type()->GetMoveName(_primaryMove.id),
                         GWorld ? static_cast<int>(GWorld->GetCameraType()) : -1);
            }
        }

        if (pshape->Remarks() & REM_REVERSED)
        {
            Matrix4 swapM(MScale, -1, +1, -1);
            pTransform = pTransform * swapM;
        }
        pTransform = pTransform * HeldModelSourceOrigin(pshape);
        Matrix4Val invPTransform = pTransform.InverseScaled();

        int pLevel = -1;
        if (!pshape)
        {
            pshape = proxy.obj->GetShape();
        }
        if (level == type->_insideView)
        {
            pLevel = pshape->FindSpecLevel(VIEW_PILOT);
        }
        if (pLevel < 0)
        {
            pLevel = GScene->LevelFromDistance2(pshape, dist2, pTransform.Scale(), pTransform.Direction(),
                                                GScene->GetCamera()->Direction());
        }
        if (proxyLog && GWorld && GWorld->CameraOn() == this)
        {
            static DWORD lastLevel[8] = {};
            const DWORD now = Poseidon::Foundation::GlobalTickCount();
            DWORD& last = lastLevel[i & 7];
            if (now - last > 2000)
            {
                last = now;
                const Vector3 wp = pTransform.Position();
                const Vector3 up = pTransform.DirectionUp();
                LOG_INFO(Graphics,
                         "A2 proxy PLAYER draw #{} '{}' as {} ({}): man level {} -> level {} of {} (scale {:.2f}) world "
                         "pos {:.2f},{:.2f},{:.2f} up {:.2f},{:.2f},{:.2f} man at {:.2f},{:.2f},{:.2f} filter {} "
                         "reversed {} camera {:.2f},{:.2f},{:.2f} looking {:.2f},{:.2f},{:.2f} man facing {:.2f},{:.2f},{:.2f}",
                         i, (const char*)proxy.name, (const char*)pshape->Name(),
                         matIndex == type->_gunMatIndex ? "gun" : matIndex == type->_rpgMatIndex ? "launcher"
                         : matIndex == type->_handMatIndex ? "hand" : matIndex == type->_rightHandMatIndex ? "righthand"
                                                                                                         : "other",
                         level, pLevel, pshape->NLevels(), pTransform.Scale(), wp.X(), wp.Y(), wp.Z(), up.X(), up.Y(),
                         up.Z(),
                         transform.Position().X(), transform.Position().Y(), transform.Position().Z(),
                         static_cast<int>(GSectionFilter), (pshape->Remarks() & REM_REVERSED) != 0,
                         GScene->GetCamera()->Position().X(), GScene->GetCamera()->Position().Y(),
                         GScene->GetCamera()->Position().Z(), GScene->GetCamera()->Direction().X(),
                         GScene->GetCamera()->Direction().Y(), GScene->GetCamera()->Direction().Z(),
                         transform.Direction().X(), transform.Direction().Y(), transform.Direction().Z());
            }
        }
        if (pLevel == LOD_INVISIBLE)
        {
            continue;
        }

        if (gearSlot == ManType::A3GearHead && _a2Head && pshape == _a2Head.GetRef() && _head._texture)
            _a2HeadFace.SetTexture(_a2Head, pLevel, _head._texture); // his face on it
        if (gearSlot > ManType::A3GearHead)
        {
            // the colours of this class's item on a model several items share
            for (const ManType::A3GearColour& colour :
                 _a3GearSet[gearSlot] ? _a3GearColour[gearSlot] : type->_a3GearColours[gearSlot])
            {
                colour.selection.Unhide(pshape, pLevel);
                colour.selection.SetTexture(pshape, pLevel, colour.texture);
            }
        }

        if (animFire)
        {
            // BOOM-005: with the volumetric flash on, the retail flash sheet stays hidden
            if (weapon == _mGunFireWeapon && (_mGunFireFrames > 0 || Glob.uiTime < _mGunFireTime + 0.05f) &&
                !Poseidon::render::VolumetricMuzzleFlashEnabled())
            {
                animFire->Unhide(pshape, pLevel);
                animFire->SetPhase(pshape, pLevel, _mGunFirePhase);
            }
            else
            {
                animFire->Hide(pshape, pLevel);
            }
        }

        if (weapon && weapon->_revolving.GetSelection(pLevel) >= 0)
        {
            const MagazineSlot* slot = nullptr;
            for (int i = 0; i < NMagazineSlots(); i++)
            {
                const MagazineSlot& s = GetMagazineSlot(i);
                if (s._weapon == weapon)
                {
                    slot = &s;
                    break;
                }
            }

            if (slot)
            {
                const Magazine* magazine = slot->_magazine;
                if (magazine)
                {
                    const MagazineType* type = magazine->_type;
                    if (type->_modes.Size() > 0)
                    {
                        float reload = magazine->_reload / type->_modes[0]->_reloadTime;
                        saturate(reload, 0, 1);
                        float coef = (magazine->_ammo + reload) / type->_maxAmmo;
                        weapon->_revolving.Rotate(pshape, -2.0f * H_PI * coef, pLevel);
                        // LOG_DEBUG(Physics, "reload {:.2f}, ammo {}, coef {:.2f}", reload, magazine->_ammo, coef);
                    }
                }
            }
        }

        // VBS1R weapon reload (ManAnimSets.hpp): a reload animation that carries the magazine (bone vbs1r_mag) hides
        // the model's own magazine while it is out of the well and draws the loose one (vbs1rMagModel) on the bone
        ManAnimSets::MagazineDraw magDraw{false, false};
        Matrix4 magLocal = MIdentity;
        if (held && pshape == held->_model.GetRef() && held->_vbs1rMag && ReloadAnimating())
        {
            Matrix4 rel = MIdentity;
            int boneState = 0;
            if (MagazineBoneRelative(rel, boneState, matIndex))
            {
                magDraw = ManAnimSets::PlanMagazineDraw(true, true, static_cast<ManAnimSets::MagBoneState>(boneState));
                if (magDraw.drawLooseMagazine)
                {
                    // the weapon is drawn as transform * gun * P * U * S (P: the proxy's placement, U * S: the held
                    // model's origin fix-ups, the mirror of a reversed model); the magazine as the same with the bone's
                    // offset from the gun in between: pTransform * (U S)^-1 * P^-1 * rel * P * (U S)
                    Object* obj = proxy.obj;
                    Matrix4 P = obj->Transform();
                    P.SetPosition(P.FastTransform(obj->GetShape()->BoundingCenter()));
                    Matrix4 US = HeldModelPlaceholderUndo(proxy);
                    if (pshape->Remarks() & REM_REVERSED)
                        US = US * Matrix4(MScale, -1, +1, -1);
                    US = US * HeldModelSourceOrigin(pshape);
                    const Matrix4 USinv(MInverseGeneral, US);
                    magLocal = USinv * Matrix4(MInverseGeneral, P) * rel * P * US;
                }
            }
        }

        Shape* shape = pshape->LevelOpaque(pLevel);
        int shapeSpec = shape->Special();
        const bool isCockpitProxy = (level == type->_insideView || GWorld->GetCameraType() == CamGunner);
        // The parent's blend census does not include the held weapon. Submit its
        // complete cockpit mesh once, rather than losing displays/glass when the
        // soldier has no blend pass of its own.
        // Arma 3 goggles: frame and lenses share one alpha texture (*_ca.paa) and the man has no blend pass of his
        // own, so in the opaque pass they never showed (VR, G_Combat, OP_A3_GEARLOG: placed like the helmet on the
        // same proxy, yet invisible). Drawn whole, once, as the Arma 2 glasses are.
        const bool wholeGear = gearSlot == ManType::A3GearGoggles;
        if ((isCockpitProxy || wholeGear) && GSectionFilter == SectionClassFilter::BlendOnly)
            continue;
        const SectionClassFilter savedFilter = GSectionFilter;
        if (isCockpitProxy)
        {
            shapeSpec |= NoDropdown | FogDisabled;
            GSectionFilter = SectionClassFilter::All;
        }
        else if (wholeGear)
            GSectionFilter = SectionClassFilter::All;
        const render::PassKindHint savedHint = GEngine->GetPassKindHint();
        if (isCockpitProxy)
        {
            // FirstPersonBody, not Cockpit: this is the soldier's held weapon.
            // It needs the late first-person pass, but it is not an enclosed
            // interior and must keep the full sky ambient (MAT-052 follow-up).
            GEngine->SetPassKindHint(render::PassKindHint::FirstPersonBody);
        }
        // Arma 3: this class's colours on a weapon model several classes share (MX and MX Black), set
        // every draw so the last man's colour does not stay on the model
        if (weapon && pshape == weapon->_model.GetRef())
            for (const WeaponType::A3Colour& colour : weapon->_a3Colours)
                colour.selection.SetTexture(pshape, pLevel, colour.texture);
        shape->PrepareTextures(z2, shapeSpec);
        if (magDraw.hideModelMagazine)
            held->_magSection.Hide(pshape, pLevel);
        shape->Draw(this, lights, ClipAll, shapeSpec, pTransform, invPTransform);
        if (magDraw.hideModelMagazine)
            held->_magSection.Unhide(pshape, pLevel);
        if (magDraw.drawLooseMagazine)
        {
            LODShapeWithShadow* mshape = held->_vbs1rMag;
            const Matrix4 mTransform = pTransform * magLocal;
            int mLevel = level == type->_insideView ? mshape->FindSpecLevel(VIEW_PILOT) : -1;
            if (mLevel < 0)
                mLevel = GScene->LevelFromDistance2(mshape, dist2, mTransform.Scale(), mTransform.Direction(),
                                                    GScene->GetCamera()->Direction());
            if (mLevel != LOD_INVISIBLE && mLevel >= 0)
            {
                Shape* ms = mshape->LevelOpaque(mLevel);
                const int mSpec = ms->Special() | (shapeSpec & (NoDropdown | FogDisabled));
                ms->PrepareTextures(z2, mSpec);
                ms->Draw(this, lights, ClipAll, mSpec, mTransform, mTransform.InverseScaled());
            }
        }
        // a model hung at a slot proxy of the weapon model, placed as the held weapon is on its own proxy
        const auto drawAtSlot = [&](LODShapeWithShadow* ashape, const ProxyObject& slot)
        {
            Matrix4 aTransform = pTransform * slot.obj->Transform() * HeldModelPlaceholderUndo(slot);
            if (ashape->Remarks() & REM_REVERSED)
                aTransform = aTransform * Matrix4(MScale, -1, +1, -1);
            aTransform = aTransform * HeldModelSourceOrigin(ashape);
            int aLevel = level == type->_insideView ? ashape->FindSpecLevel(VIEW_PILOT) : -1;
            if (aLevel < 0)
                aLevel = GScene->LevelFromDistance2(ashape, dist2, aTransform.Scale(), aTransform.Direction(),
                                                    GScene->GetCamera()->Direction());
            if (aLevel == LOD_INVISIBLE || aLevel < 0)
                return;
            Shape* ashapeLevel = ashape->LevelOpaque(aLevel);
            if (!ashapeLevel)
                return;
            const int aSpec = ashapeLevel->Special() | (shapeSpec & (NoDropdown | FogDisabled));
            ashapeLevel->PrepareTextures(z2, aSpec);
            ashapeLevel->Draw(this, lights, ClipAll, aSpec, aTransform, aTransform.InverseScaled());
        };
        // Arma 3: what the weapon wears on its slots (optic, pointer, muzzle device, bipod), each
        // at its slot proxy in the weapon model
        const std::vector<WeaponType::A3Attachment>* attachments = held ? &A3AttachmentsOf(held) : nullptr;
        if (attachments && !attachments->empty() && pshape == held->_model.GetRef())
        {
            for (int k = 0; k < shape->NProxies(); k++)
            {
                const ProxyObject& slot = shape->Proxy(k);
                if (!slot.obj)
                    continue;
                for (const WeaponType::A3Attachment& attachment : *attachments)
                    if (attachment.shape && ProxyNameEndsWith(slot.name, attachment.proxy))
                        drawAtSlot(attachment.shape, slot);
            }
        }
        // Arma 3: the loaded magazine at the weapon's magazine slot. Since 1.94 its rifles have no
        // magazine of their own in the model; the magazine's modelSpecial hangs at the magazineslot
        // proxy (248 of 447 weapons showed none, audit 2026-12-01)
        if (weapon && pshape == weapon->_model.GetRef() && !magDraw.hideModelMagazine)
            if (LODShapeWithShadow* mshape = A3LoadedMagazineShape(weapon))
                for (int k = 0; k < shape->NProxies(); k++)
                {
                    const ProxyObject& slot = shape->Proxy(k);
                    if (slot.obj && ProxyNameEndsWith(slot.name, RString("weapon_slots\\magazineslot")))
                    {
                        drawAtSlot(mshape, slot);
                        static std::set<const LODShape*> told;
                        if (told.size() < 20 && told.insert(mshape).second)
                            LOG_INFO(Graphics, "Arma 3: magazine {} drawn at the magazine slot of {}",
                                     (const char*)mshape->GetName(), (const char*)weapon->GetName());
                    }
                }
        GSectionFilter = savedFilter;
        GEngine->SetPassKindHint(savedHint);
    }

    DrawArma2Head(level, transform, dist2, z2, lights);
    DrawArma2Backpack(level, transform, dist2, z2, lights);

    _mGunFireFrames--;
}

bool Man::A3OpticEye(const WeaponType* weapon, Vector3& eye) const
{
    if (!weapon || !weapon->_model)
        return false;
    for (const WeaponType::A3Attachment& attachment : A3AttachmentsOf(weapon))
    {
        LODShapeWithShadow* optic = attachment.shape;
        if (!optic || !ProxyNameEndsWith("weapon_slots\\top", attachment.proxy))
            continue;
        // the optic's camera point: "eye" on Arma 3's sights (OpticsModes' memoryPointCamera)
        Shape* opticMem = optic->MemoryLevel();
        const char* point = opticMem && opticMem->FindNamedSel("eye") >= 0         ? "eye"
                            : opticMem && opticMem->FindNamedSel("opticview") >= 0 ? "opticview"
                                                                                   : nullptr;
        if (!point)
            return false;
        // its slot in the weapon model, at the LOD the first-person view draws
        int level = weapon->_model->FindSpecLevel(VIEW_PILOT);
        if (level < 0)
            level = 0;
        const Shape* shape = weapon->_model->LevelOpaque(level);
        for (int k = 0; shape && k < shape->NProxies(); k++)
        {
            const ProxyObject& slot = shape->Proxy(k);
            if (!slot.obj || !ProxyNameEndsWith(slot.name, attachment.proxy))
                continue;
            // DrawProxies' chain for the attachment, less the weapon's own placement
            Matrix4 t = slot.obj->Transform() * HeldModelPlaceholderUndo(slot);
            if (optic->Remarks() & REM_REVERSED)
                t = t * Matrix4(MScale, -1, +1, -1);
            t = t * HeldModelSourceOrigin(optic);
            eye = t.FastTransform(opticMem->NamedPosition(point));
            return true;
        }
        return false;
    }
    return false;
}

LODShapeWithShadow* Man::A3LoadedMagazineShape(const WeaponType* weapon) const
{
    static const bool on = [] {
        const char* e = std::getenv("OP_A3_MAGAZINE_MODEL");
        return !(e && *e == '0');
    }();
    if (!on || !weapon || Arma1Compat::Generation() != 3)
        return nullptr;
    const MagazineType* loaded = nullptr;
    for (int i = 0; i < NMagazineSlots() && !loaded; i++)
    {
        const MagazineSlot& s = GetMagazineSlot(i);
        if (s._weapon == weapon && s._magazine)
            loaded = s._magazine->_type;
    }
    if (!loaded)
        return nullptr;
    // its Arma 3 magazine (A1x_30Rnd_65x39_caseless_mag -> 30Rnd_65x39_caseless_mag) -> the model it
    // hangs at the slot: CfgMagazines modelSpecial with modelSpecialIsProxy=1; null when it has none
    // never destroyed: a static map would release its shapes after the renderer at exit (0xC0000005 in
    // wgr_uploader_mesh_destroy, tests_wpnfunc_373a190)
    static auto& shapes = *new std::map<std::string, Ref<LODShapeWithShadow>>();
    const RString name = Arma1Compat::ScriptMagazineName(RString(Type()->GetName()), RString(loaded->GetName()));
    std::string key = (const char*)name;
    for (char& c : key)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    auto [it, inserted] = shapes.try_emplace(key);
    if (inserted)
        if (const ParamEntry* mag = Arma1Compat::FindConfigClass("CfgMagazines", name); mag && mag->IsClass())
        {
            const ParamEntry* proxy = mag->FindEntry("modelSpecialIsProxy");
            const ParamEntry* special = mag->FindEntry("modelSpecial");
            const RString model =
                special && !special->IsClass() && !special->IsArray() ? RString((RStringB)*special) : RString();
            if (proxy && !proxy->IsClass() && !proxy->IsArray() && (int)*proxy == 1 && model.GetLength() > 0)
                if (Ref<LODShapeWithShadow> shape = Shapes.New(::GetShapeName(model), false, true))
                {
                    shape->SetAutoCenter(false);
                    shape->CalculateMinMax();
                    it->second = shape;
                }
        }
    return it->second;
}

bool Man::A3WeaponSilenced(const WeaponType* weapon) const
{
    if (!weapon || Arma1Compat::Generation() != 3)
        return false;
    // item class (lower case) -> whether its ItemInfo selects the silenced sound (soundTypeIndex=1)
    static std::map<std::string, bool> silencers;
    for (const WeaponType::A3Attachment& a : A3AttachmentsOf(weapon))
    {
        std::string key = (const char*)a.item;
        for (char& c : key)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        auto [it, inserted] = silencers.try_emplace(key, false);
        if (inserted)
            if (const ParamEntry* cls = Arma1Compat::FindConfigClass("CfgWeapons", a.item); cls && cls->IsClass())
                if (const ParamEntry* info = cls->FindEntry("ItemInfo"); info && info->IsClass())
                    if (const ParamEntry* index = info->FindEntry("soundTypeIndex");
                        index && !index->IsClass() && !index->IsArray())
                        it->second = (int)*index == 1;
        if (it->second)
            return true;
    }
    return false;
}

const std::vector<WeaponType::A3Attachment>& Man::A3AttachmentsOf(const WeaponType* weapon) const
{
    for (const A3WeaponItems& set : _a3WeaponItems)
        if (set.weapon && set.weapon == weapon)
            return set.items;
    return weapon->_a3Attachments;
}

bool Man::SetA3WeaponItem(int kind, const RString& item, bool add)
{
    static const int masks[3] = {MaskSlotPrimary, MaskSlotSecondary, MaskSlotHandGun};
    if (kind < 0 || kind > 2 || item.GetLength() == 0)
        return false;
    const WeaponType* weapon = nullptr;
    for (int i = 0; i < NWeaponSystems() && !weapon; i++)
        if (const WeaponType* w = GetWeaponSystem(i); w && (w->_weaponType & masks[kind]))
            weapon = w;
    if (!weapon)
        return false;
    A3WeaponItems& set = _a3WeaponItems[kind];
    if (set.weapon != weapon)
    {
        // a new weapon in this hand: start from what it wears by its class
        set.weapon = weapon;
        set.items = weapon->_a3Attachments;
    }
    std::vector<WeaponType::A3Attachment>& items = set.items;
    if (!add)
    {
        items.erase(std::remove_if(items.begin(), items.end(),
                                   [&](const WeaponType::A3Attachment& a) { return stricmp(a.item, item) == 0; }),
                    items.end());
        return true;
    }
    std::string proxy, model;
    if (!Arma1Compat::Arma3ItemAttachment(item, proxy, model))
        return false;
    Ref<LODShapeWithShadow> shape = Shapes.New(::GetShapeName(RString(model.c_str())), false, true);
    if (!shape)
        return false;
    shape->SetAutoCenter(false);
    shape->CalculateMinMax();
    // one item per slot: the new one takes the slot
    items.erase(std::remove_if(items.begin(), items.end(),
                               [&](const WeaponType::A3Attachment& a) { return stricmp(a.proxy, proxy.c_str()) == 0; }),
                items.end());
    items.push_back({RString(proxy.c_str()), shape, item});
    return true;
}

// Whether every vertex of a gear or head LOD is weighted to his skeleton (cached per model and LOD): a skinned
// draw leaves an unweighted vertex where the model stores it, at standing height whatever his pose.
// Arma 3: whether a head or face item is weighted beyond the head too -- to the neck, spine3 or a shoulder -- by the
// named selections of its first LOD (the bones it is weighted to). OP_A3_SKIN_NECKGEAR=0: never.
static bool A3GearReachesNeck(const LODShape* gear)
{
    static const bool on = [] {
        const char* e = std::getenv("OP_A3_SKIN_NECKGEAR");
        return !(e && *e == '0');
    }();
    if (!on || !gear || gear->NLevels() <= 0 || Arma1Compat::Generation() != 3)
        return false;
    static std::map<const LODShape*, bool> known;
    if (const auto it = known.find(gear); it != known.end())
        return it->second;
    bool reaches = false;
    if (const Shape* shape = gear->Level(0))
        for (const char* bone : {"neck", "neck1", "spine3", "leftshoulder", "rightshoulder"})
        {
            const int i = shape->FindNamedSel(bone);
            reaches = reaches || (i >= 0 && shape->NamedSel(i).Size() > 0);
        }
    known[gear] = reaches;
    static int told = 0;
    if (reaches && told < 60)
    {
        ++told;
        LOG_INFO(Graphics, "Arma 3 gear {}: weighted to the neck or shoulders, skinned with the body",
                 (const char*)gear->GetName());
    }
    return reaches;
}

static bool AllVerticesWeighted(const LODShape* model, int level, const AnimationRTWeights& weights, int nPos)
{
    static std::map<std::pair<const LODShape*, int>, bool> known;
    const auto key = std::make_pair(model, level);
    if (const auto it = known.find(key); it != known.end())
        return it->second;
    int unweighted = weights.Size() < nPos ? nPos : 0;
    for (int v = 0; v < nPos && unweighted == 0; v++)
        if (weights[v].Size() <= 0)
            ++unweighted;
    const bool all = unweighted == 0;
    known[key] = all;
    static int told = 0;
    if (!all && told < 12)
    {
        ++told;
        LOG_INFO(Graphics, "Arma 3 gear {} level {}: not every vertex weighted to the skeleton, drawn rigid",
                 (const char*)model->GetName(), level);
    }
    return all;
}

// An Arma 2 head model is skinned to the same skeleton as the body and modelled in the
// body's source coordinates. It is drawn moved by the head bone as one piece: the face does
// not move its own bones (no grimaces, no lip sync) and the neck seam follows the head.
bool Man::DrawArma2Head(int level, const Matrix4& transform, float dist2, float z2, const LightList& lights,
                        bool arma3Head)
{
    const ManType* type = Type();
    // An Arma 3 man's head is drawn from his head proxy (the gear proxies): skinned here when it is called from
    // there (arma3Head), else by the proxy as one rigid piece on the head bone. Rigid, his neck stood off his collar
    // whenever the neck bent away from the head. OP_A3_RIGID_HEAD=1 keeps the rigid proxy.
    static const bool rigidA3Head = [] {
        const char* e = std::getenv("OP_A3_RIGID_HEAD");
        return e && *e == '1';
    }();
    if ((Arma1Compat::Generation() >= 3) != arma3Head || (arma3Head && rigidA3Head))
        return false;
    if (!_a2Head || !_showHead || type->_headMatIndex < 0 || level == type->_insideView ||
        _shape->Resolution(level) >= 900.0f)
        return false;
    MATRIX_4_ARRAY(matrix, 128);
    PrepareCorrectedPose(level, matrix);
    const Matrix4 bone = type->_headMatIndex < matrix.Size() ? matrix[type->_headMatIndex] : Matrix4(MIdentity);
    // head-model stored coordinates -> body stored coordinates: both are stored around their
    // own bounding centre, AnimationOrigin is where their common source origin lies
    const Vector3 d = _shape->AnimationOrigin() - _a2Head->AnimationOrigin();
    const Matrix4 toBody(MTranslation, d);
    // Skinned (OP_A2_HEAD_SKIN=0: one piece on the head bone): the neck and the collar follow
    // the man's neck and spine bones; every face bone (jaw, lips, brows, eyes) moves with the
    // head -- the face's own bones are not posed, the moves carry none.
    static const bool skin = [] {
        const char* e = std::getenv("OP_A2_HEAD_SKIN");
        return !(e && *e == '0');
    }();
    const bool skinned = skin && _a2HeadWeights && matrix.Size() > 0 && type->_moveType &&
                         type->_moveType->GetSkeleton() && matrix.Size() <= type->_moveType->GetSkeleton()->NBones();
    if (arma3Head && !skinned)
        return false; // the rigid proxy places it as it always has
    MATRIX_4_ARRAY(headMatrix, 128);
    if (skinned)
    {
        const Skeleton* skeleton = type->_moveType->GetSkeleton();
        const Matrix4 fromBody(MTranslation, -d);
        // Lip sync: the speech's .lip track (Head::AttachWave, from `say` and the conversation
        // lines) opens the mouth -- the jaw, chin and lower lip drop by up to 12 mm in the
        // head's own frame, the mouth corners by half of that.
        float mouth = 0.0f;
        if (_head._lipInfo)
        {
            const float phase = _head._lipInfo->GetPhase();
            if (phase > 0.0f)
                mouth = std::min(phase, 1.0f);
            static int reported = 0;
            static const void* lastTrack = nullptr;
            if (mouth > 0.3f && lastTrack != static_cast<const ManLipInfo*>(_head._lipInfo) && reported < 40)
            {
                lastTrack = static_cast<const ManLipInfo*>(_head._lipInfo);
                ++reported;
                LOG_INFO(Graphics, "Arma 2 lip sync: {} opens the mouth ({:.2f})", (const char*)GetDebugName(), mouth);
            }
        }
        // Arma 2's face: the grimace RTM of his head for his behaviour (Neutral, Aware, Combat ...),
        // posing the face bones (brows, lids, mouth) with the head at rest; the head bone then
        // carries the posed face
        MATRIX_4_ARRAY(faceMatrix, 128);
        if (arma3Head)
        {
            // Arma 3's face: short clips of the face bones (brows, lids, mouth), drawn one after another at random
            // by weight from his behaviour's face (CfgHeads >> Grimaces >> AwareFace ... anims[], the AI's
            // animsAI[]); a clip runs its phases at OP_A3_FACE_FPS (default 30) frames a second. Without them his
            // face kept the shape it is modelled in, eyes wide open and never blinking.
            static const float fps = [] {
                const char* e = std::getenv("OP_A3_FACE_FPS");
                const float f = e ? static_cast<float>(atof(e)) : 30.0f;
                return f > 1.0f ? f : 30.0f;
            }();
            const RStringB mode = _head.GetMimicMode();
            const float into = Glob.time - _a3FaceStart;
            if (mode != _a2GrimaceMode || !_a2Grimace || into >= _a3FaceLength || into < 0.0f)
            {
                _a2GrimaceMode = mode;
                _a2Grimace = nullptr;
                _a3FaceStart = Glob.time;
                _a3FaceLength = 2.0f; // no clip: look again in a while
                const Person* player = GWorld ? GWorld->GetRealPlayer() : nullptr;
                const auto clips = Poseidon::Arma1Compat::Arma3HeadFaceAnims(
                    Type()->GetName(), _shape->GetName(), (const char*)GetInfo()._face, (const char*)mode,
                    player != this);
                float total = 0.0f;
                for (const auto& [rtm, weight] : clips)
                    total += weight;
                if (total > 0.0f)
                {
                    // the draw's own generator: the simulation's must not depend on what is drawn
                    static uint32_t seed = 0x9e3779b9u;
                    seed = seed * 1664525u + 1013904223u;
                    float pick = total * static_cast<float>(seed >> 8) / static_cast<float>(1u << 24);
                    size_t k = 0;
                    while (k + 1 < clips.size() && pick >= clips[k].second)
                        pick -= clips[k++].second;
                    AnimationRTName an;
                    an.name = GetAnimationName(RString(clips[k].first.c_str()));
                    an.skeleton = const_cast<Skeleton*>(skeleton);
                    _a2Grimace = AnimationRTBank.New(an);
                    const int phases = _a2Grimace ? _a2Grimace->GetNPhases() : 0;
                    if (phases <= 0)
                        _a2Grimace = nullptr;
                    else
                        _a3FaceLength = std::clamp(static_cast<float>(phases) / fps, 0.5f, 30.0f);
                    static int told = 0;
                    if (told < 16)
                    {
                        ++told;
                        LOG_INFO(Graphics, "Arma 3 face {}: '{}' plays {} ({} phases, {:.1f} s, {} clips)",
                                 (const char*)GetDebugName(), (const char*)mode, clips[k].first, phases,
                                 _a3FaceLength, clips.size());
                    }
                }
            }
            if (_a2Grimace)
                _a2Grimace->PrepareMatrices(faceMatrix, std::clamp((Glob.time - _a3FaceStart) / _a3FaceLength, 0.0f, 1.0f),
                                            1.0f);
        }
        else
        {
            const RStringB mode = _head.GetMimicMode();
            if (mode != _a2GrimaceMode)
            {
                _a2GrimaceMode = mode;
                _a2Grimace = nullptr;
                if (!Poseidon::Arma1Compat::Arma2HeadEyelids(Type()->GetName(), _shape->GetName(),
                                                             (const char*)GetInfo()._face, _a2LidUp, _a2LidDown))
                    _a2LidUp = _a2LidDown = 0.0f;
                const std::string file = Poseidon::Arma1Compat::Arma2HeadGrimace(
                    Type()->GetName(), _shape->GetName(), (const char*)GetInfo()._face, (const char*)mode);
                if (!file.empty())
                {
                    AnimationRTName an;
                    an.name = GetAnimationName(RString(file.c_str()));
                    an.skeleton = const_cast<Skeleton*>(skeleton);
                    _a2Grimace = AnimationRTBank.New(an);
                    static int told = 0;
                    if (told < 12)
                    {
                        ++told;
                        LOG_INFO(Graphics, "Arma 2 face {}: '{}' wears {}{}", (const char*)GetDebugName(),
                                 (const char*)mode, file, _a2Grimace ? "" : " (not loaded)");
                    }
                }
            }
            if (_a2Grimace)
                _a2Grimace->PrepareMatrices(faceMatrix, 0.0f, 1.0f);
        }
        // The face RTMs pose the whole man (all 128 bones, the head included), so a face bone
        // is taken relative to the RTM's own head and then carried by the man's head bone
        const bool grimace = faceMatrix.Size() == matrix.Size() && type->_headMatIndex < faceMatrix.Size();
        const Matrix4 faceHeadInverse = grimace ? faceMatrix[type->_headMatIndex].InverseGeneral() : Matrix4(MIdentity);
        // Arma 2's lip sync (Grimaces >> Lipsync): the speech's .lip value (0..7) picks one of the
        // head's viseme RTMs (Neutral, a, e2, f, m, y, v, i), blended into the face bones by the
        // weights of class LipMask (mouth and jaw 0.75, cheeks, nose, brows 0.5). Like the
        // grimaces, the visemes pose the whole man and are taken relative to their own head.
        if (_a2VisemeCount < 0)
        {
            _a2VisemeCount = 0;
            const std::vector<std::string> files = Poseidon::Arma1Compat::Arma2HeadVisemes(
                Type()->GetName(), _shape->GetName(), (const char*)GetInfo()._face);
            for (size_t k = 0; k < files.size() && k < 8; k++)
            {
                AnimationRTName an;
                an.name = GetAnimationName(RString(files[k].c_str()));
                an.skeleton = const_cast<Skeleton*>(skeleton);
                _a2Visemes[k] = AnimationRTBank.New(an);
                if (!_a2Visemes[k])
                    break;
                _a2VisemeCount = static_cast<int>(k) + 1;
            }
            static int told = 0;
            if (told < 4 && !files.empty())
            {
                ++told;
                LOG_INFO(Graphics, "Arma 2 lip sync {}: {} of {} visemes loaded ({} ... {})", (const char*)GetDebugName(),
                         _a2VisemeCount, files.size(), files.front(), files.back());
            }
        }
        static std::vector<float> lipWeight;
        static const Skeleton* lipSkeleton = nullptr;
        if (lipSkeleton != skeleton && _a2VisemeCount > 0)
        {
            lipSkeleton = skeleton;
            lipWeight.assign(skeleton->NBones(), 0.0f);
            const auto mask = Poseidon::Arma1Compat::Arma2LipMask();
            for (int b = 0; b < skeleton->NBones(); b++)
            {
                const char* bn = skeleton->GetBone(b);
                for (const auto& [maskBone, w] : mask)
                    if (bn && stricmp(bn, maskBone.c_str()) == 0)
                        lipWeight[b] = w;
            }
        }
        int viseme = -1;
        if (_a2VisemeCount > 0 && _head._lipInfo)
        {
            int phase = -1;
            if (_head._lipInfo->GetPhase(phase) && phase >= 0 && phase < _a2VisemeCount)
                viseme = phase;
        }
        MATRIX_4_ARRAY(visemeMatrix, 128);
        if (viseme >= 0)
            _a2Visemes[viseme]->PrepareMatrices(visemeMatrix, 0.0f, 1.0f);
        const bool lipsync = viseme >= 0 && visemeMatrix.Size() == matrix.Size() &&
                             type->_headMatIndex < visemeMatrix.Size() && lipWeight.size() >= static_cast<size_t>(matrix.Size());
        const Matrix4 visemeHeadInverse =
            lipsync ? visemeMatrix[type->_headMatIndex].InverseGeneral() : Matrix4(MIdentity);
        if (lipsync)
        {
            mouth = 0.0f; // the visemes shape the mouth; no generic jaw drop on top
            static int told = 0;
            if (told < 20 && viseme > 0)
            {
                ++told;
                LOG_INFO(Graphics, "Arma 2 lip sync {}: viseme {}", (const char*)GetDebugName(), viseme);
            }
        }
        static const bool mimic = [] {
            const char* e = std::getenv("OP_A2_MIMIC");
            return !(e && *e == '0');
        }();
        Vector3 mimicOffset[6];
        for (int k = 0; k < 6; k++)
        {
            const Vector3 o = mimic ? _head.MimicOffset(k) : VZero;
            mimicOffset[k] = Vector3(o.X(), o.Y(), 0);
        }
        static int mimicTold = 0;
        if (mimic && mimicTold < 10 && (mimicOffset[0].SquareSize() + mimicOffset[3].SquareSize()) > 1e-6f)
        {
            ++mimicTold;
            LOG_INFO(Graphics, "Arma 2 mimic {} ({}): lBrow {:.4f} {:.4f} lMouth {:.4f} {:.4f} mMouth {:.4f} {:.4f}",
                     (const char*)GetDebugName(), (const char*)_head.GetMimicMode(), mimicOffset[0].X(),
                     mimicOffset[0].Y(), mimicOffset[3].X(), mimicOffset[3].Y(), mimicOffset[4].X(), mimicOffset[4].Y());
        }
        static bool bonesListed = false;
        if (!bonesListed)
        {
            bonesListed = true;
            std::string list;
            for (int i = 0; i < skeleton->NBones(); i++)
                list += std::string(" ") + (const char*)skeleton->GetBone(i);
            LOG_INFO(Graphics, "Arma 2 head skeleton ({} bones):{}", skeleton->NBones(), list);
        }
        // Arma 2's eyes (Grimaces >> Eyes): the heads are modelled with the lids shut; the lids
        // stand open by eyelidUpStartAngle / eyelidDownStartAngle while the eyes look ahead, each
        // turned about its own eye's centre (memory points l_eye_center / r_eye_center) across the
        // head -- upper lid up, lower lid down. The eyes do not look around or blink yet.
        Matrix4 lidUp[2], lidDown[2];
        const bool lids = (_a2LidUp > 0.0f || _a2LidDown > 0.0f) && _a2Head->MemoryPointExists("l_eye_center") &&
                          _a2Head->MemoryPointExists("r_eye_center");
        if (lids)
        {
            // the head faces +z (turned): a lid's front edge goes up when +z turns towards +y
            const auto opening = [](float angle, bool upward)
            {
                Matrix4 r(MRotationX, angle);
                const float y = r.Rotate(Vector3(0, 0, 1)).Y();
                if ((y > 0.0f) != upward)
                    r = Matrix4(MRotationX, -angle);
                return r;
            };
            const Matrix4 up = opening(_a2LidUp, true);
            const Matrix4 down = opening(_a2LidDown, false);
            const Vector3 centre[2] = {_a2Head->MemoryPoint("l_eye_center"), _a2Head->MemoryPoint("r_eye_center")};
            for (int s = 0; s < 2; s++)
            {
                lidUp[s] = Matrix4(MTranslation, centre[s]) * up * Matrix4(MTranslation, -centre[s]);
                lidDown[s] = Matrix4(MTranslation, centre[s]) * down * Matrix4(MTranslation, -centre[s]);
            }
            static int told = 0;
            if (told < 4)
            {
                ++told;
                LOG_INFO(Graphics, "Arma 2 eyelids {}: open by {:.2f} (up) / {:.2f} (down) rad about l_eye {:.3f} {:.3f} {:.3f}, r_eye {:.3f} {:.3f} {:.3f}",
                         (const char*)GetDebugName(), _a2LidUp, _a2LidDown, centre[0].X(), centre[0].Y(), centre[0].Z(),
                         centre[1].X(), centre[1].Y(), centre[1].Z());
            }
        }
        const Matrix4 jawOpen(MTranslation, Vector3(0, -0.012f * mouth, 0));
        const Matrix4 cornerOpen(MTranslation, Vector3(0, -0.006f * mouth, 0));
        headMatrix.Resize(matrix.Size());
        for (int i = 0; i < matrix.Size(); i++)
        {
            const RStringB boneName = skeleton->GetBone(i);
            const char* name = boneName;
            const bool own = name && (_strnicmp(name, "spine", 5) == 0 || _strnicmp(name, "neck", 4) == 0 ||
                                      stricmp(name, "head") == 0 || stricmp(name, "pelvis") == 0);
            Matrix4 rel = grimace ? faceHeadInverse * faceMatrix[i] : Matrix4(MIdentity);
            if (lipsync && !own && lipWeight[i] > 0.0f)
            {
                const float w = lipWeight[i];
                const Matrix4 lip = visemeHeadInverse * visemeMatrix[i];
                Matrix4 blend;
                blend.SetOrientation(rel.Orientation() * (1.0f - w) + lip.Orientation() * w);
                blend.SetPosition(rel.Position() * (1.0f - w) + lip.Position() * w);
                rel = blend;
            }
            headMatrix[i] = fromBody * (own ? matrix[i] : bone * rel) * toBody;
            // the mimic (CfgMimics: smile, hurt, angry ...): brows and mouth corners moved in
            // the head's own frame, as CWA moves its heads' brow and mouth selections
            if (mimic && !grimace && name && !own)
            {
                int which = -1;
                if (_strnicmp(name, "eyebrow_l", 9) == 0)
                    which = 0;
                else if (stricmp(name, "forehead_m") == 0)
                    which = 1;
                else if (_strnicmp(name, "eyebrow_r", 9) == 0)
                    which = 2;
                else if (stricmp(name, "lip_lc") == 0)
                    which = 3;
                else if (stricmp(name, "lip_upm") == 0 || stricmp(name, "lip_lwm") == 0)
                    which = 4;
                else if (stricmp(name, "lip_rc") == 0)
                    which = 5;
                if (which >= 0)
                    headMatrix[i] = headMatrix[i] * Matrix4(MTranslation, mimicOffset[which]);
            }
            if (lids && name && !own)
            {
                if (stricmp(name, "eye_upl") == 0)
                    headMatrix[i] = headMatrix[i] * lidUp[0];
                else if (stricmp(name, "eye_upr") == 0)
                    headMatrix[i] = headMatrix[i] * lidUp[1];
                else if (stricmp(name, "eye_lwl") == 0)
                    headMatrix[i] = headMatrix[i] * lidDown[0];
                else if (stricmp(name, "eye_lwr") == 0)
                    headMatrix[i] = headMatrix[i] * lidDown[1];
            }
            if (mouth > 0.0f && name && !own)
            {
                if (_strnicmp(name, "jaw", 3) == 0 || stricmp(name, "chin") == 0 || _strnicmp(name, "lip_lw", 6) == 0)
                    headMatrix[i] = headMatrix[i] * jawOpen;
                else if (stricmp(name, "lip_lc") == 0 || stricmp(name, "lip_rc") == 0)
                    headMatrix[i] = headMatrix[i] * cornerOpen;
            }
        }
    }
    const Matrix4 pTransform = skinned ? transform * toBody : transform * bone * toBody;
    const int pLevel = GScene->LevelFromDistance2(_a2Head, dist2, pTransform.Scale(), pTransform.Direction(),
                                                  GScene->GetCamera()->Direction());
    if (pLevel < 0 || pLevel == LOD_INVISIBLE)
        return pLevel == LOD_INVISIBLE;
    if (_head._texture)
        _a2HeadFace.SetTexture(_a2Head, pLevel, _head._texture);
    Shape* shape = _a2Head->LevelOpaque(pLevel);
    if (!shape)
        return false;
    // every vertex weighted, or the unweighted ones would stay where the model stores them
    if (arma3Head && !AllVerticesWeighted(_a2Head.GetRef(), pLevel, (*_a2HeadWeights)[pLevel], shape->NPos()))
        return false;
    if (skinned)
        AnimationRT::ApplyMatrices(*_a2HeadWeights, _a2Head, pLevel, headMatrix);
    int spec = shape->Special();
    shape->PrepareTextures(z2, spec);
    shape->Draw(this, lights, ClipAll, spec, pTransform, pTransform.InverseScaled());
    // his glasses: one rigid piece on the head bone, moved from the glasses' stored
    // coordinates into the body's like the head
    if (_a2Glasses)
    {
        // Where they sit: their bridge (the middle of their front, the highest z of their box --
        // they face the turned head's +z, temples behind) 2 cm in front of the middle of the
        // head model's own eyes (memory points l_eye_center / r_eye_center), carried rigidly by
        // the head bone like the head itself. The glasses carry no memory points and the head
        // no proxy for them (diagnostics, T01): this fits them to each head's eyes rather than
        // reading a mount from the data.
        const Vector3 gMin = _a2Glasses->Min();
        const Vector3 gMax = _a2Glasses->Max();
        const Vector3 bridge((gMin.X() + gMax.X()) * 0.5f, (gMin.Y() + gMax.Y()) * 0.5f, gMax.Z());
        Vector3 eyes(0, 0, 0);
        if (_a2Head->MemoryPointExists("l_eye_center") && _a2Head->MemoryPointExists("r_eye_center"))
            eyes = (_a2Head->MemoryPoint("l_eye_center") + _a2Head->MemoryPoint("r_eye_center")) * 0.5f;
        else if (_a2Head->MemoryPointExists("pilot"))
            eyes = _a2Head->MemoryPoint("pilot");
        const Matrix4 place = toBody * Matrix4(MTranslation, eyes + Vector3(0, 0, 0.02f) - bridge);
        const Matrix4 gTransform = transform * bone * place;
        const int gLevel = GScene->LevelFromDistance2(_a2Glasses, dist2, gTransform.Scale(), gTransform.Direction(),
                                                      GScene->GetCamera()->Direction());
        static int reported = 0;
        if (reported < 4)
        {
            ++reported;
            const Vector3 c = gTransform.FastTransform((_a2Glasses->Min() + _a2Glasses->Max()) * 0.5f);
            const Vector3 eye = transform.FastTransform(GetHeadCenter());
            LOG_INFO(Graphics, "Arma 2 glasses {} on {}: level {} of {}, centre at head centre + {:.3f} {:.3f} {:.3f}",
                     (const char*)_a2Glasses->GetName(), (const char*)GetDebugName(), gLevel, _a2Glasses->NLevels(),
                     c.X() - eye.X(), c.Y() - eye.Y(), c.Z() - eye.Z());
        }
        if (gLevel >= 0 && gLevel != LOD_INVISIBLE)
            if (Shape* glasses = _a2Glasses->LevelOpaque(gLevel))
            {
                int gSpec = glasses->Special();
                glasses->PrepareTextures(z2, gSpec);
                // their one section is an alpha texture (frame and lenses share it, *_ca.paa): drawn
                // in the opaque pass only by its opaque+cutout filter it never showed (T01 37b8023,
                // placed 6 cm in front of Miles' head centre and unseen); drawn whole here
                const SectionClassFilter savedFilter = GSectionFilter;
                GSectionFilter = SectionClassFilter::All;
                glasses->Draw(this, lights, ClipAll, gSpec, gTransform, gTransform.InverseScaled());
                GSectionFilter = savedFilter;
            }
    }
    return true;
}

// An Arrowhead backpack (CfgVehicles >> man >> backpack >> model) is skinned to the man's
// skeleton (spine..spine3) in the body's source coordinates; the body only carries an
// unbound "us_bag" placeholder proxy for it. Posed with the man's own bone matrices,
// moved from the body's stored coordinates into the pack's.
void Man::DrawArma2Backpack(int level, const Matrix4& transform, float dist2, float z2, const LightList& lights)
{
    const ManType* type = Type();
    if (!_a2BackpackLooked)
    {
        _a2BackpackLooked = true;
        const std::string model = Poseidon::Arma1Compat::Arma2BackpackModel(type->GetName(), _shape->GetName());
        const RString name = model.empty() ? RString() : ::GetShapeName(RString(model.c_str()));
        if (name.GetLength() > 0 && QIFStreamB::FileExist(name))
        {
            _a2Backpack = Shapes.New(name, type->_shapeReversed, true);
            if (_a2Backpack && type->_moveType && type->_moveType->GetSkeleton())
            {
                WeightInfoName wname;
                wname.shape = _a2Backpack.GetRef();
                wname.skeleton = type->_moveType->GetSkeleton();
                _a2BackpackWeights = WeigthBank.New(wname);
                type->_moveType->GetSkeleton()->Prepare(_a2Backpack, *_a2BackpackWeights);
            }
            else
                _a2Backpack = nullptr;
        }
        else if (name.GetLength() > 0)
            LOG_WARN(Physics, "Arma 2 backpack model {} not found", (const char*)name);
    }
    if (!_a2Backpack || !_a2BackpackWeights || level == type->_insideView || _shape->Resolution(level) >= 900.0f)
        return;
    MATRIX_4_ARRAY(matrix, 128);
    PrepareCorrectedPose(level, matrix);
    if (matrix.Size() <= 0)
        return;
    // pack stored coordinates -> body stored coordinates, as for the head
    const Vector3 d = _shape->AnimationOrigin() - _a2Backpack->AnimationOrigin();
    const Matrix4 toBody(MTranslation, d);
    const Matrix4 fromBody(MTranslation, -d);
    MATRIX_4_ARRAY(packMatrix, 128);
    packMatrix.Resize(matrix.Size());
    for (int i = 0; i < matrix.Size(); i++)
        packMatrix[i] = fromBody * matrix[i] * toBody;
    const Matrix4 pTransform = transform * toBody;
    const int pLevel = GScene->LevelFromDistance2(_a2Backpack, dist2, pTransform.Scale(), pTransform.Direction(),
                                                  GScene->GetCamera()->Direction());
    if (pLevel < 0 || pLevel == LOD_INVISIBLE)
        return;
    Shape* shape = _a2Backpack->LevelOpaque(pLevel);
    if (!shape)
        return;
    AnimationRT::ApplyMatrices(*_a2BackpackWeights, _a2Backpack, pLevel, packMatrix);
    int spec = shape->Special();
    shape->PrepareTextures(z2, spec);
    shape->Draw(this, lights, ClipAll, spec, pTransform, pTransform.InverseScaled());
}

void Man::DrawNVOptics()
{
    if (IsNVEnabled())
    {
        const int nvgIdx = getNvgIdx();
        Ref<WeaponType> goggles = WeaponTypes.New(nvgIdx >= 0 ? GetWeaponSystem(nvgIdx)->GetName() : "NVGoggles");
        const MuzzleType* muzzle = goggles->_muzzles[0];
        LODShapeWithShadow* oShape = muzzle->_opticsModel;
        if (oShape)
        {
            int phase = toIntFloor(5.0f * GRandGen.RandomValue());
            muzzle->_animFire.SetPhase(oShape, 0, phase);
            // 4:3 vignette — preserve 4:3 + pillarbox while bars are on, else stretch.
            const bool preserve4x3 = AspectRatio::ArePillarboxBarsEnabled();
            Draw2D(oShape, 0, PackedWhite, /*preserveAspect4x3*/ preserve4x3);
            Object::DrawWidescreenPillarbox();
        }
    }
}

void Man::DrawCameraCockpit()
{
    const float timeDelay = 0.3f;
    const float timePlus = 0.3f;
    const float timeMinus = 2;
    if (_whenScreamed < Glob.time + timeDelay && _whenScreamed >= Glob.time - (timeDelay + timePlus + timeMinus))
    {
        float redTime = Glob.time - _whenScreamed - timeDelay;
        float redFactor;
        if (redTime > timePlus)
        {
            redFactor = 1 - (redTime - timePlus) * (1.0f / timeMinus);
        }
        else
        {
            redFactor = redTime * (1.0f / timePlus);
        }
        if (redFactor > 0)
        {
            float alpha = redFactor * 0.5f;
            PackedColor color = PackedColor(Color(0.5f, 0, 0, alpha));
            const float w = GEngine->Width();
            const float h = GEngine->Height();
            MipInfo mip = GEngine->TextBank()->UseMipmap(nullptr, 0, 0);
            GEngine->Draw2D(mip, color, Rect2DAbs(0, 0, w, h));
        }
    }
}

int Man::PassNum(int lod)
{
    if (GEngine->CanGrass())
    {
        if (!_shape)
        {
            return 0;
        }
        Shape* shape = _shape->Level(lod);
        if (!shape)
        {
            return 0;
        }
        const int spec = shape->Special() | GetObjSpecial();
        const render::LegacySpec specT = render::SplitLegacy(spec);
        // soldier cockpit is pass 2 (alpha-transparent objects)
        // it may often interact with the scene, especially with grass
        // therefore it should not be drawn in pass 3 as other cockpits
        if (render::Has(specT.routing, render::Routing::NoDropdown))
        {
            if (GWorld->GetCameraType() == CamGunner)
            {
                return 3;
            }
            if (render::Has(specT.backend, render::Backend::IsAlpha))
            {
                return 2; // alpha-transparent objects interacting with grass
            }
            return 1;
        }
    }
    return base::PassNum(lod);
}

void Man::Draw(int level, ClipFlags clipFlags, const FrameBase& pos)
{
    static const bool playerTrace = [] {
        const char* v = std::getenv("POSEIDON_PLAYER_GROUND_TRACE");
        return v && v[0] == '1';
    }();
    static float nextTrace = -1.0f;
    const float now = playerTrace ? Glob.time.toFloat() : 0.0f;
    if (playerTrace && GWorld && GWorld->PlayerOn() == this && (now >= nextTrace || now < nextTrace-1.0f))
    {
        nextTrace = now + 0.5f;
        const auto p = pos.Position();
        LOG_INFO(Graphics, "PLAYER_GROUND_DRAW time={:.3f} camera={} level={} inside={} model={} x={:.3f} y={:.3f} z={:.3f} ground={:.3f} mud={:.3f} sand={:.3f} dead={} hidden={:.3f}",
            now, int(GWorld->GetCameraType()), level, InsideLOD(GWorld->GetCameraType()), _shape->Name(),
            p.X(), p.Y(), p.Z(), GLandscape ? GLandscape->SurfaceY(p.X(),p.Z()) : p.Y(),
            GMud().HeightOffsetAt(p.X(),p.Z()), GSand().HeightOffsetAt(p.X(),p.Z()), IsDead(), _hideBody);
    }
    if (level == LOD_INVISIBLE)
    {
        return;
    }
#if _ENABLE_CHEATS
    if (GWorld->CameraOn() == this)
    {
        if (CHECK_DIAG(DETransparent))
        {
            return;
        }
    }
#endif
    // Through Arma 2 3D sights the soldier is drawn as in first person -- the camera sits
    // at the weapon's "eye" -- rather than replaced by the 2D optics overlay.
    if (GWorld->GetCameraType() == CamGunner && GWorld->CameraOn() == this && !Optics3DSelected())
    {
        if (_currentWeapon >= 0 && _currentWeapon < NMagazineSlots())
        {
            WeaponType* weapon = GetMagazineSlot(_currentWeapon)._weapon;
            MuzzleType* muzzle = GetMagazineSlot(_currentWeapon)._muzzle;
            if (muzzle)
            {
                LODShapeWithShadow* oShape = GetOpticsModel(this);
                if (oShape)
                {
                    bool showFire = false;
                    if (_mGunFireFrames > 0 || Glob.uiTime < _mGunFireTime + 0.05f)
                    {
                        if ((weapon->_weaponType & MaskSlotPrimary) != 0)
                        {
                            showFire = true;
                        }
                    }

                    if (showFire)
                    {
                        muzzle->_animFire.Unhide(oShape, 0);
                        muzzle->_animFire.SetPhase(oShape, 0, _mGunFirePhase);
                    }
                    else
                    {
                        muzzle->_animFire.Hide(oShape, 0);
                    }
                    _mGunFireFrames--;
                    // binoculars are a 4:3 vignette (scopes keep full width) — stretch when bars off.
                    const bool isBinocular = BinocularSelected();
                    const bool preserve4x3 = isBinocular && AspectRatio::ArePillarboxBarsEnabled();
                    // PIM-RECOIL: punch the sight toward the face as the weapon kicks. The optic
                    // is a flat overlay, so there is no depth to move it along - scaling it up
                    // about its centre is what reads as the gun coming back at you. Driven off
                    // the live recoil curve, so it rises and falls with the kick.
                    float opticsScale = 1.0f;
                    if (_recoil)
                    {
                        opticsScale += GRecoilTune.opticsKick *
                            fabs(_recoil->GetRecoilRotX(_recoilTime)) * _recoilFactor;
                    }
                    Draw2D(oShape, 0, GetOpticsColor(this), /*preserveAspect4x3*/ preserve4x3, opticsScale);
                    if (isBinocular)
                        Object::DrawWidescreenPillarbox();
                }
            }
        }
        return;
    }

    base::Draw(level, clipFlags, pos);
}

#if ALPHA_SPLIT

void Man::DrawAlpha(int level, ClipFlags clipFlags)
{
    if (level == LOD_INVISIBLE)
        return;
    float resol = _shape->Resolution(level);
    if (resol >= VIEW_GUNNER * 0.99f && resol <= VIEW_GUNNER * 1.01f)
    {
        Draw2D(level);
        return;
    }
    base::DrawAlpha(level, clipFlags);
}
#endif

bool Man::IsAnimated(int level) const
{
    return true;
}
bool Man::IsAnimatedShadow(int level) const
{
    return !ShadowPoseFrozen(); // settled corpse shadow no longer changes
}

void Man::AttachWave(IWave* wave, float freq)
{
    _head.AttachWave(wave, freq);
}

float Man::GetSpeaking() const
{
    if (_head._randomLip || _head._lipInfo)
    {
        return 1;
    }
    return 0;
}

void Man::SetRandomLip(bool set)
{
    _head.SetRandomLip(set);
}

void Man::ShowHead(int level, bool show)
{
    _showHead = show;
    if (show)
    {
        Type()->_headHide.Unhide(_shape, level);
        Type()->_neckHide.Unhide(_shape, level);
    }
    else
    {
        Type()->_headHide.Hide(_shape, level);
        Type()->_neckHide.Hide(_shape, level);
    }
}

void Man::ShowWeapons(bool showPrimary, bool showSecondary)
{
    _showPrimaryWeapon = showPrimary;
    _showSecondaryWeapon = showSecondary;
}

float Man::LandSlope(bool& forceStand) const
{
    float dx, dz;
    Texture* tex = nullptr;
    Object* obj = nullptr;
    forceStand = false;
    GLandscape->RoadSurfaceY(Position() + VUp * 0.5f, &dx, &dz, &tex, &obj);
    if (obj)
    {
        forceStand = true;
    }
    float slope = dx * Direction().X() + dz * Direction().Z();
    return slope;
}

bool Man::IsAbleToStand() const
{
    if (GetHit(Type()->_legsHit) >= 0.9f)
    {
        return false;
    }
    // check landscape slope
    return true;
}

bool Man::IsAbleToFire() const
{
    return true;
}

bool Man::Optics3DSelected() const
{
    if (_currentWeapon < 0 || _currentWeapon >= NMagazineSlots() || !EnableOptics())
        return false;
    if (LauncherSelected() && !EnableMissile()) // as GetOpticsModel
        return false;
    const MagazineSlot& slot = GetMagazineSlot(_currentWeapon);
    return slot._muzzle && slot._muzzle->_optics3D && slot._weapon && slot._weapon->_model &&
           (slot._weapon->_hasEyePos || slot._muzzle->_hasArmaEye);
}

bool Man::LooksThroughSights(Person* person) const
{
    // (OP) or the view is his (a script's switchCamera onto him, the feature reel's riflemen): the same 3D sights, and
    // the same 7 cm near plane (World.cpp) -- with the zoomed view's 16 cm one the AK-47's notch, 15 cm from the eye,
    // and the receiver under it were cut away (owner, 2026-11-01: "ak47 is clipping when looking throw the iron sides")
    return (person == this || GWorld->CameraOn() == this) && Optics3DSelected();
}

LODShapeWithShadow* Man::GetOpticsModel(Person* person)
{
    LODShapeWithShadow* ret = base::GetOpticsModel(person);
    if (!ret)
    {
        return ret;
    }
    if (BinocularSelected() && !EnableBinocular())
    {
        return nullptr;
    }
    if (LauncherSelected() && !EnableMissile())
    {
        return nullptr;
    }
    if (!EnableOptics())
    {
        return nullptr;
    }
    return ret;
}

bool Man::GetForceOptics(Person* person) const
{
    bool ret = base::GetForceOptics(person);
    if (!ret)
    {
        return false;
    }
    if (!EnableBinocular())
    {
        return false;
    }
    return true;
}

const float ManHitLimit = 0.7f;
const float ManHitLimitHead = 0.8f;

void Man::WoundsAnimation(int level)
{
    if (!ENGINE_CONFIG.blood)
    {
        return;
    }

    const ManType* type = Type();
    bool bodyWound = GetHitCont(type->_bodyHit) >= ManHitLimit;
    bool headWound = GetHitCont(type->_headHit) >= ManHitLimitHead;
    bool handsWound = GetHitCont(type->_handsHit) >= ManHitLimit;
    bool legsWound = GetHitCont(type->_legsHit) >= ManHitLimit;
    if (bodyWound)
    {
        type->_bodyWound.Apply(_shape, level);
    }
    if (/*_showHead && */ headWound)
    {
        type->_headWound.ApplyModified(_shape, level, type->_head._textureOrig, _head._textureWounded);
    }
    if (handsWound)
    {
        type->_lArmWound.ApplyModified(_shape, level, type->_head._textureOrig, _head._textureWounded);
        type->_rArmWound.ApplyModified(_shape, level, type->_head._textureOrig, _head._textureWounded);
    }
    if (legsWound)
    {
        type->_lLegWound.Apply(_shape, level);
        type->_rLegWound.Apply(_shape, level);
    }
}

void Man::WoundsDeanimation(int level)
{
    if (!ENGINE_CONFIG.blood)
    {
        return;
    }

    const ManType* type = Type();
    bool bodyWound = GetHitCont(type->_bodyHit) >= ManHitLimit;
    bool headWound = GetHitCont(type->_headHit) >= ManHitLimitHead;
    bool handsWound = GetHitCont(type->_handsHit) >= ManHitLimit;
    bool legsWound = GetHitCont(type->_legsHit) >= ManHitLimit;
    if (bodyWound)
    {
        type->_bodyWound.Restore(_shape, level);
    }
    if (/*_showHead && */ headWound)
    {
        type->_headWound.Restore(_shape, level);
    }
    if (handsWound)
    {
        type->_lArmWound.Restore(_shape, level);
        type->_rArmWound.Restore(_shape, level);
    }
    if (legsWound)
    {
        type->_lLegWound.Restore(_shape, level);
        type->_rLegWound.Restore(_shape, level);
    }
}

void Man::BasicAnimation(int level)
{
    const ManType* type = Type();

    Shape* shape = _shape->Level(level);
    if (shape)
    {
        {
            Matrix4 headOrient(MDirection, -VAside, VUp);
            AnimateMatrix(headOrient, Type()->_headOnlyWeight);
            Matrix3 headTrans;
            if (_headTransIdent && _gunTransIdent)
            {
                headTrans = headOrient.Orientation();
            }
            else
            {
                headTrans = headOrient.Orientation() * GunTransform().Orientation() * _headTrans.Orientation();
            }
            _head.Animate(type->_head, _shape, level, _isDead, headTrans, !_showHead);
        }

        WoundsAnimation(level);

        Vector3 min = shape->MinOrig();
        Vector3 max = shape->MaxOrig();
        Vector3 bCenter = shape->BSphereCenterOrig();
        float bRadius = shape->BSphereRadiusOrig();
        // enlarge to encompass the full animated pose range
        Vector3 factor(2, 1.2f, 3);
        float sFactor = 3;
        min = bCenter + factor.Modulate(min - bCenter);
        max = bCenter + factor.Modulate(max - bCenter);
        bRadius *= sFactor;
        Vector3 articulated[2]; float articulatedRadius = 0;
        if (CorpseArticulationBounds(articulated,articulatedRadius))
        { min = articulated[0]; max = articulated[1]; bCenter = VZero; bRadius = articulatedRadius; }
        shape->SetMinMax(min, max, bCenter, bRadius);
    }
    base::Animate(level);
}

void Man::AnimatedMinMax(int level, Vector3* minMax)
{
    float articulatedRadius = 0;
    if (CorpseArticulationBounds(minMax,articulatedRadius)) return;
    Shape* shape = _shape->Level(level);

    Vector3 min = shape->MinOrig();
    Vector3 max = shape->MaxOrig();
    Vector3 bCenter = shape->BSphereCenterOrig();
    float factor = 2;
    minMax[0] = bCenter + (min - bCenter) * factor;
    minMax[1] = bCenter + (max - bCenter) * factor;
}

void Man::AnimatedBSphere(int level, Vector3& bCenter, float& bRadius, bool isAnimated)
{
    Shape* shape = _shape->Level(level);

    bCenter = shape->BSphereCenterOrig();
    float factor = 2;
    bRadius = shape->BSphereRadiusOrig() * factor;
}

void Man::BasicDeanimation(int level)
{
    const ManType* type = Type();
    Shape* shape = _shape->Level(level);
    if (shape)
    {
        WoundsDeanimation(level);

        {
            Matrix4 headOrient(MDirection, -VAside, VUp);
            AnimateMatrix(headOrient, Type()->_headOnlyWeight);

            Matrix3 headTrans;
            if (_headTransIdent && _gunTransIdent)
            {
                headTrans = headOrient.Orientation();
            }
            else
            {
                headTrans = headOrient.Orientation() * GunTransform().Orientation() * _headTrans.Orientation();
            }
            _head.Deanimate(type->_head, _shape, level, _isDead, headTrans, !_showHead);
        }
    }

    base::Deanimate(level);
}

UnitPosition Man::GetUnitPosition() const
{
    return _unitPos;
}

void Man::SetUnitPosition(UnitPosition status)
{
    _unitPos = status;
}

void Man::ApplyAnimation(int level, RStringB move, float time)
{
    // An explicitly requested authored pose supersedes the diagnostic hold.
    if (_corpsePoseLease.world) ClearCorpsePose();
    const ManType* type = Type();
    WeightInfo& weights = type->GetWeights();
    MoveId moveId = type->GetMoveId(move);
    AnimationRT* anim = type->GetAnimation(moveId);
    RequestFaceCpuPose(level); // FACE-001, before Apply reaches ApplyMatrices
    if (anim)
    {
        // FACE-002: AnimationRT::Apply's own Prepare+ApplyMatrices is inlined here so the
        // face bones can be written between the two. Without that step they would reach
        // ApplyMatrices as the identity PrepareMatrices leaves them at, and the face
        // vertices -- which are bound to them -- would stay at bind pose while the head
        // moved, i.e. the face would come off the head.
        MATRIX_4_ARRAY(matrix, 128);
        anim->PrepareMatrices(matrix, time, 1);
        // Arma 1 shapes are stored around their bounding centre (see PrepareBasePose).
        if (const Vector3 o = GetShape()->AnimationOrigin(); o.SquareSize() > 1e-8f)
            for (int i = 0; i < matrix.Size(); i++)
                matrix[i].SetPosition(matrix[i].FastTransform(-o) + o);
        if (matrix.Size() > 0)
        {
            // AnimationRT::Apply returns early on an animation with no phases; matching
            // that here matters, because ApplyMatrices on an empty array means "restore
            // the bind pose", which Apply would never have asked for.
            _head.ApplyFaceBones(Type()->_head, weights, level, matrix, _isDead);
            AnimationRT::ApplyMatrices(weights, GetShape(), level, matrix);
        }
    }
    BasicAnimation(level);
}

void Man::ApplyDeanimation(int level)
{
    BasicDeanimation(level);
}

float Man::GetAnimSpeed(RStringB move)
{
    const ManType* type = Type();
    MoveId moveId = type->GetMoveId(move);
    const MoveInfo* info = Type()->GetMoveInfo(moveId);
    if (info)
    {
        return info->GetSpeed();
    }
    return 1;
}

Vector3 Man::GetPilotPosition(CameraType camType) const
{
    const ManType* type = Type();
    int level = _shape->FindMemoryLevel();

    int selIndex = type->_pilotPoint;
    if (selIndex < 0 || level < 0 || !_shape->Level(level))
    {
        return VZero;
    }
    const NamedSelection& sel = _shape->Level(level)->NamedSel(selIndex);
    if (sel.Size() <= 0)
    {
        return VZero;
    }
    return AnimatePoint(level, sel[0]);
}

// FACE-001: the face rig writes CPU vertex offsets (Head::Animate -> OffsetAnimation).
// A GPU-skinned mesh is uploaded once at bind pose and posed in the vertex shader, so
// those offsets never reach the screen. Ask for a CPU-posed frame while the head has any
// such offset to apply -- the request is read by AnimationRT::ApplyMatrices (which then
// skins on the CPU) and by the backend (which then draws this mesh unskinned and uploads
// the posed vertices). It MUST be set before ApplyMatrices, not in BasicAnimation, which
// runs after it.
void Man::RequestFaceCpuPose(int level)
{
    Shape* shape = _shape->Level(level);
    VertexBuffer* vb = shape ? shape->GetVertexBuffer() : nullptr;
    FaceAnimDiag& d = GFaceDiag();
    d.request++;
    if (!vb)
    {
        d.requestNoVb++;
    }
    else
    {
        vb->cpuPosed = _head.HasVertexAnimation();
        if (vb->cpuPosed)
        {
            d.requestSet++;
            d.poseLevel = level;
            d.poseVerts = shape->NVertex();
            d.vbSet = reinterpret_cast<unsigned long long>(vb);
        }
        else
        {
            d.vbUnset = reinterpret_cast<unsigned long long>(vb);
        }
    }
    FaceDiagTick("request");
}

void Man::PrepareCorrectedPose(int level, Matrix4Array& matrix) const
{
    if (_automaticCorpsePose && UseCorpsePose() && level >= 0 && level < int(_automaticCorpsePose->levels.size()))
    {
        const auto& palette = _automaticCorpsePose->levels[level].palette;
        matrix.Resize(int(palette.size()));
        for (size_t bone = 0; bone < palette.size(); ++bone) matrix[int(bone)] = palette[bone];
        return;
    }
    const ManType* type = Type();
    PrepareBasePose(matrix);

    if (matrix.Size() > 0)
    {
        int memory = _shape->FindMemoryLevel();
        if (type->_headAxisPoint >= 0 && !_headTransIdent)
        {
            BLEND_ANIM(head);
            const BlendAnimSelections& headRes = GetHead(head);

            AnimationRT::CombineTransform(type->GetWeights(), _shape, memory, matrix, _headTrans, headRes.Data(),
                                          headRes.Size());
        }

        // The collision LOD does not lean (see _gunTransNoLean); every other LOD, the fire
        // geometry included, does.
        const bool collisionLod = level == _shape->FindGeometryLevel();
        const Matrix4& gunTrans = collisionLod ? _gunTransNoLean : _gunTrans;
        if (type->_aimingAxisPoint >= 0 && !(collisionLod ? _gunTransNoLeanIdent : _gunTransIdent))
        {
            BLEND_ANIM(aiming);
            const BlendAnimSelections& aimingRes = GetAiming(aiming);

            AnimationRT::CombineTransform(type->GetWeights(), _shape, memory, matrix, gunTrans, aimingRes.Data(),
                                          aimingRes.Size());
        }

        // legs selection needs to be applied only to graphical lods
        if (_shape->Resolution(level) < 1000 || level == type->_insideView)
        {
            BLEND_ANIM(legs);
            const BlendAnimSelections& legsRes = GetLegs(legs);

            // apply legs selections
            AnimationRT::CombineTransform(type->GetWeights(), _shape, memory, matrix, _legTrans, legsRes.Data(),
                                          legsRes.Size());
        }

    }
}

void Man::Animate(int level)
{
    Shape* shape = _shape->Level(level);
    if (!shape)
    {
        return;
    }
    RequestFaceCpuPose(level);
    const ManType* type = Type();

    // check for special case: animating one-point level
    if (shape->NPos() == 1)
    {
        // singular case
        shape->SaveOriginalPos();
        shape->SetPos(0) = AnimatePoint(level, 0);
        return;
    }
    MATRIX_4_ARRAY(matrix, 128);

    PrepareCorrectedPose(level, matrix);

    if (matrix.Size() > 0)
    {
        // FACE-002: the face pose rides reserved bones of this object's own palette. It has
        // to be written after the head/aiming/legs CombineTransform above (it reads the
        // parent bone's final orientation) and before ApplyMatrices consumes the array.
        if (_automaticCorpsePose && UseCorpsePose()) _head._faceBonesActive = true;
        else _head.ApplyFaceBones(type->_head, type->GetWeights(), level, matrix, _isDead);

        AnimationRT::ApplyMatrices(type->GetWeights(), _shape, level, matrix);
        if (level == type->_insideView && level > 0 && GWorld && GWorld->CameraOn() == this)
            LogViewLodPose(_shape, type->GetWeights(), level, matrix, GetPilotPosition(CamInternal));
    }

    BasicAnimation(level);
}

void Man::Deanimate(int level)
{
    Shape* shape = _shape->Level(level);
    if (!shape)
    {
        return;
    }
    if (shape->NPos() == 1)
    {
        return;
    }

    BasicDeanimation(level);
}

DEFINE_FAST_ALLOCATOR(ActionMap)

template <>
const EnumName* Foundation::GetEnumNames(ManAction action)
{
    static const EnumName ManActionNames[] = {
#define ACTION(x) EnumName(ManAct##x, #x),
#include <Poseidon/World/Entities/Infantry/ManActions.hpp>
#undef ACTION
        EnumName()};
    return ManActionNames;
}

// The move an action map gives for `action`. Arma 1 move sets (A1_CfgMovesMaleSdr)
// name the vehicle boarding actions by height instead of by vehicle; an absent
// OFP action falls back to its Arma 1 equivalent rather than to a config error.
static RStringB ActionMove(const ParamEntry& map, const char* action)
{
    if (const ParamEntry* entry = map.FindEntry(action))
        return *entry;
    static const char* const aliases[][2] = {
        {"GetInCar", "GetInLow"}, {"GetOutCar", "GetOutLow"}, {"GetInTank", "GetInMedium"}, {"GetOutTank", "GetOutMedium"}};
    for (const auto& alias : aliases)
        if (_stricmp(action, alias[0]) == 0)
            if (const ParamEntry* entry = map.FindEntry(alias[1]))
                return *entry;
    return map >> action;
}

ActionMap::ActionMap(const ActionMapName& name)
{
    _name = name;
    const ParamEntry& e = *_name.entry;

    _turnSpeed = e >> "turnSpeed";
    _upDegree = e >> "upDegree";
    _limitFast = e >> "limitFast";

#define ACTION(x) _actions[ManAct##x] = _name.motion->GetMoveId(ActionMove(e, #x));
#include <Poseidon/World/Entities/Infantry/ManActions.hpp>
#undef ACTION
}

MovesType::MovesType(const MovesTypeName& name)
{
    _name = name;

    _moves.Realloc(_name.motionType->MoveIdN());
    _moves.Resize(_name.motionType->MoveIdN());

    const ParamEntry& moves = _name.motionType->GetEntry();
    const ParamEntry& states = moves >> "States";

    const ParamEntry* statesExt = moves.FindEntry("StatesExt");

    // load appropriate skeleton?
    WeightInfoName wname;
    wname.shape = _name.shape;
    wname.skeleton = _name.motionType->GetSkeleton();

    LODShapeWithShadow* shape = _name.shape;
    const auto tStart = std::chrono::steady_clock::now();
    _weights = WeigthBank.New(wname);
    bool anyAnimation = false;

    // None of a move's MoveInfo depends on the model, nor on the class beyond its moves config
    // and skeleton. Every Arma 3 soldier class has the same 5575 moves, and building them took
    // ~0.5 s per class (Old Man creates hundreds of classes): a class whose moves config and
    // skeleton match a built one takes its moves, and the action maps and blend types they use.
    static std::unordered_map<const ParamEntry*, Link<MovesType>> builtFor;
    Link<MovesType>& donor = builtFor[&moves];
    const bool share = donor && donor != this && &donor->_name.motionType->GetEntry() == &moves &&
                       donor->GetSkeleton() == GetSkeleton() && donor->_moves.Size() == _moves.Size();
    if (share)
    {
        if (donor->_name.motionType != _name.motionType)
            _name.motionType->ShareActionsFrom(*donor->_name.motionType);
        _moves = donor->_moves;
        anyAnimation = donor->_anyAnimation;
    }
    for (int i = 0; !share && i < _moves.Size(); i++)
    {
        MoveId id = MoveId(i);
        RStringB moveName = _name.motionType->GetMoveName(id);
        if (!states.FindEntry(moveName))
        {
            continue;
        }
        const ParamEntry* entry = &(states >> moveName);
        if (statesExt)
        {
            const ParamEntry* entryExt = statesExt->FindEntry(moveName);
            if (entryExt)
            {
                entry = entryExt;
            }
        }
        MoveInfo& moveI = _moves[i];
        moveI = MoveInfo(_name.motionType, *entry);

        AnimationRT* anim = moveI;
        if (anim)
        {
            anyAnimation = true;
            anim->SetLooped((*entry) >> "looped");
        }
    }
    _anyAnimation = anyAnimation;
    if (!share)
        donor = this;
    const auto tMoves = std::chrono::steady_clock::now();
    // PERF (2026-10-14): once, after the loop. This ran inside it, once per animated move --
    // hundreds per soldier type at mission start, each a case-insensitive search of every
    // selection for every bone on every level (~half of a ~1 s MovesType build). Prepare
    // re-Inits the weights from scratch, so only the last call ever counted; the skeleton
    // grows as each move's RTM loads (Skeleton::NewBone), and the last call already came after
    // the last load. Nothing in the loop reads the weights. Same final weights, one pass.
    // (MrDudeX-arma1 made the same fix independently: with Arma 2's ~2000 moves and 132-bone
    // soldiers the per-move Prepare took over a minute per soldier model on the laptop.)
    if (anyAnimation)
        _name.motionType->GetSkeleton()->Prepare(shape, GetWeights());
    const auto tPrepare = std::chrono::steady_clock::now();

    // FACE-002: after the LAST Prepare -- Prepare re-Inits the weights, so a rig built
    // inside the loop would be wiped by the next move.
    SetupFaceBoneRig(_name.motionType->GetSkeleton(), shape, GetWeights());

    const auto ms = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
    const auto tEnd = std::chrono::steady_clock::now();
    if (ms(tStart, tEnd) > 50.0)
        LOG_INFO(World, "Slow MovesType build: {} {:.1f} ms | {} moves {:.1f} prepare {:.1f} face {:.1f}",
                 shape ? (const char*)shape->GetName() : "", ms(tStart, tEnd), _moves.Size(), ms(tStart, tMoves),
                 ms(tMoves, tPrepare), ms(tPrepare, tEnd));
#if POSEIDON_DIAG
    // OpDiag: skeleton bones that have no named selection in this model (those parts never animate)
    Dev::OpDiag::OnSkeletonPrepare(_name.motionType->GetSkeleton(), shape);
#endif
}

MovesType::~MovesType() = default;

DynEnum GActionVehNames;

void ManCompact()
{
    MovesTypes.Compact();
}

} // namespace Poseidon
void ManCleanUp()
{
    using namespace Poseidon;
    AnimationRTBank.Clear();
    WeigthBank.Clear();
    MovesTypes.Clear();
}
namespace Poseidon
{

BlendAnimSelections::BlendAnimSelections() = default;

static int CompBlendAnim(const BlendAnimInfo* i1, const BlendAnimInfo* i2)
{
    return i1->matrixIndex - i2->matrixIndex;
}

void BlendAnimSelections::Load(Skeleton* skelet, const ParamEntry& cfg)
{
    Clear();
    Realloc(cfg.GetSize() / 2);
    for (int i = 0; i < cfg.GetSize() - 1; i += 2)
    {
        RStringB name = cfg[i];
        float factor = cfg[i + 1];
        int index = skelet->FindBone(name);
        if (index < 0)
        {
            // Skeleton bone names are lower case (the RTM loader lowers them); OFP's
            // configs name bones in lower case too, Arma 1's do not ("LeftShoulder").
            char lower[64];
            snprintf(lower, sizeof(lower), "%s", (const char*)name);
            for (char* c = lower; *c; c++)
                *c = static_cast<char>(tolower(static_cast<unsigned char>(*c)));
            index = skelet->FindBone(RStringB(lower));
        }
        if (index < 0)
        {
            // An unknown bone used to stay in the list as matrix index -1, and the
            // blend then read the matrix before the palette: a garbage transform.
            continue;
        }
        BlendAnimInfo& info = Set(Add());
        info.matrixIndex = index;
        info.factor = factor;
    }
    // sort by matrix index
    QSort(Data(), Size(), CompBlendAnim);
}

void BlendAnimSelections::AddOther(const BlendAnimSelections& src, float factor)
{
    // both arrays are sorted by matrixIndex; process the lower one each step to stay in sync
    int i = 0, srcI = 0;

    while (i < Size() && srcI < src.Size())
    {
        BlendAnimInfo& info = Set(i);
        const BlendAnimInfo& srcInfo = src.Get(srcI);
        if (info.matrixIndex == srcInfo.matrixIndex)
        {
            info.factor += srcInfo.factor * factor;
            i++;
            srcI++;
        }
        else if (info.matrixIndex > srcInfo.matrixIndex)
        {
            BlendAnimInfo& set = Set(Add());
            set.matrixIndex = srcInfo.matrixIndex;
            set.factor = srcInfo.factor * factor;
            srcI++;
        }
        else
        {
            i++;
        }
    }
    for (; srcI < src.Size(); srcI++)
    {
        const BlendAnimInfo& srcInfo = src.Get(srcI);
        BlendAnimInfo& set = Set(Add());
        set.matrixIndex = srcInfo.matrixIndex;
        set.factor = srcInfo.factor * factor;
    }
}

BlendAnimType::BlendAnimType(const BlendAnimTypeName& name)
{
    _name = name;
    Load(name.motion->GetSkeleton(), *name.cfg);
}

// AnimationRTBank.New searches the whole bank by name: with Arma 3's 5575 moves that was some
// 15 million name compares for every soldier type built (half a second each, and Old Man builds
// hundreds of types). An index of where each name sits makes it one hash lookup. The bank still
// owns the animations; a slot that no longer holds the name (the bank was cleared or a slot
// reused) is looked up the old way and indexed again.
static AnimationRT* BankedAnimation(const AnimationRTName& name)
{
    static std::unordered_map<std::string, int> index;
    std::string key(name.name ? (const char*)name.name : "");
    for (char& c : key)
        c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    key += '|';
    key += std::to_string(reinterpret_cast<std::uintptr_t>(name.skeleton.GetRef()));

    const auto it = index.find(key);
    if (it != index.end() && it->second < AnimationRTBank.Size())
    {
        AnimationRT* anim = AnimationRTBank.Get(it->second);
        if (anim && BankTraits<AnimationRT>::CompareNames(anim->GetName(), name) == 0)
            return anim;
    }
    AnimationRT* anim = AnimationRTBank.New(name);
    if (!anim)
        return nullptr;
    const int n = AnimationRTBank.Size();
    int slot = n > 0 && AnimationRTBank.Get(n - 1) == anim ? n - 1 : -1; // Load appends
    for (int i = 0; slot < 0 && i < n; i++)
        if (AnimationRTBank.Get(i) == anim)
            slot = i;
    index[key] = slot;
    return anim;
}

MoveInfo::MoveInfo(MotionType* motion, const ParamEntry& entry)
{
    _motion = motion;

    const ParamEntry& actionMaps = motion->GetEntry() >> "Actions";
    const ParamEntry& blendAnimTypes = motion->GetEntry() >> "BlendAnims";

    motion->InitNoActions(&(actionMaps >> "NoActions"));

    RStringB file = entry >> "file";
    if (file.GetLength() > 0)
    {
        AnimationRTName name;
        name.name = GetAnimationName(file);
        name.skeleton = motion->GetSkeleton();

        bool preload = entry >> "preload";
        _move = BankedAnimation(name);
        if (preload)
        {
            _move->AddPreloadCount();
        }
    }
    RStringB actionsName = entry >> "Actions";
    _actions = motion->NewActionMap(&(actionMaps >> actionsName));
    _disableWeapons = entry >> "disableWeapons";
    _disableWeaponsLong = entry >> "disableWeaponsLong";
    _enableOptics = entry >> "enableOptics";
    _showWeaponAim = entry >> "showWeaponAim";
    _enableMissile = entry >> "enableMissile";
    _enableBinocular = entry >> "enableBinocular";

    _showItemInHand = entry >> "showItemInHand";
    _showItemInRightHand = entry >> "showItemInRightHand";
    _showHandGun = entry >> "showHandGun";

    _onLandBeg = entry >> "onLandBeg";
    _onLandEnd = entry >> "onLandEnd";
    _onLadder = entry >> "onLadder";

    _speed = entry >> "speed";
    if (_speed < 0)
    {
        _speed = -1 / _speed;
    }
    _duty = entry >> "duty";
    _soundEnabled = entry >> "soundEnabled";

    _soundOverride = entry >> "soundOverride"; // default - no override
    _soundEdge1 = entry >> "soundEdge1";       // default - no override
    _soundEdge2 = entry >> "soundEdge2";       // default - no override
    // Arma 1 and later write the step times as one array, soundEdge[] = {0.5, 1} (Arma 3
    // walks: four entries, one per footfall of the cycle). With only soundEdge1/2 read, an
    // Arma move had both at 0 and no soldier ever made a step sound. The first two edges
    // are what the CWA step logic plays.
    if (!entry.FindEntry("soundEdge1"))
    {
        if (const ParamEntry* edges = entry.FindEntry("soundEdge"); edges && edges->IsArray() && edges->GetSize() > 0)
        {
            _soundEdge1 = (*edges)[0];
            _soundEdge2 = edges->GetSize() > 1 ? (float)(*edges)[1] : _soundEdge1;
        }
    }

    _relSpeedMin = entry >> "relSpeedMin";
    _relSpeedMax = entry >> "relSpeedMax";
    RStringB aimingName = entry >> "aiming";
    RStringB legsName = entry >> "legs";
    RStringB headName = entry >> "head";
    _aiming = motion->NewBlendAnimType(blendAnimTypes >> aimingName);
    _legs = motion->NewBlendAnimType(blendAnimTypes >> legsName);
    _head = motion->NewBlendAnimType(blendAnimTypes >> headName);

    _equivalentTo = motion->GetMoveId(entry >> "equivalentTo");
    _variantAfterMin = (entry >> "variantAfter")[0];
    _variantAfterMid = (entry >> "variantAfter")[1];
    _variantAfterMax = (entry >> "variantAfter")[2];
    _interpolSpeed = entry >> "interpolationSpeed";
    _interpolRestart = entry >> "interpolationRestart";

    _limitGunMovement = entry >> "limitGunMovement";

    _terminal = entry >> "terminal"; // all movement stops here

    _aimPrecision = entry >> "aimPrecision";

    _visibleSize = entry >> "visibleSize";

    LoadVariants(_variantsPlayer, nullptr, entry >> "variantsPlayer");
    LoadVariants(_variantsAI, &_variantsPlayer, entry >> "variantsAI");
}

void MoveInfo::LoadVariants(AutoArray<MoveVariant>& vars, AutoArray<MoveVariant>* defaultVars,
                            const ParamEntry& cfg) const
{
    // check first name
    // if the array is {""}, use default variants (if any)
    if (cfg.GetSize() == 1)
    {
        RStringB single = cfg[0];
        if (single.GetLength() == 0)
        {
            if (defaultVars)
            {
                vars = *defaultVars;
                return;
            }
            else
            {
                RptF("No default vars in %s", (const char*)cfg.GetContext());
                return;
            }
        }
    }

    float totalP = 0;
    for (int i = 0; i < cfg.GetSize(); i += 2)
    {
        RStringB name = cfg[i];
        float prop = i + 1 < cfg.GetSize() ? cfg[i + 1] : 1 - totalP;
        MoveVariant& var = vars[vars.Add()];
        var._move = _motion->GetMoveId(name);
        var._probab = prop;
        totalP += prop;
    }
}

MoveId MoveInfo::RandomVariant(const AutoArray<MoveVariant>& vars, float rnd) const
{
    int i = 0;
    for (; i < vars.Size(); i++)
    {
        float prop = vars[i]._probab;
        rnd -= prop;
        if (rnd <= 0)
        {
            break;
        }
    }
    if (i >= vars.Size())
    {
        return MoveIdNone;
    }
    return vars[i]._move;
}

float MoveInfo::GetVariantAfter() const
{
    return GRandGen.Gauss(_variantAfterMin, _variantAfterMid, _variantAfterMax);
}

MoveId MoveInfo::RandomVariantPlayer() const
{
    float rnd = GRandGen.RandomValue();
    return RandomVariant(_variantsPlayer, rnd);
}

MoveId MoveInfo::RandomVariantAI() const
{
    float rnd = GRandGen.RandomValue();
    return RandomVariant(_variantsAI, rnd);
}

ManType::ManType(const ParamEntry* param) : VehicleType(param)
{
    _scopeLevel = 1;
}

void ManType::Load(const ParamEntry& par)
{
    base::Load(par);

    _lightPos = VZero;
    _lightDir = VZero;

    _isMan = par >> "isMan";
    _minGunElev = (float)(par >> "minGunElev") * (H_PI / 180);
    _maxGunElev = (float)(par >> "maxGunElev") * (H_PI / 180);
    _minGunTurn = (float)(par >> "minGunTurn") * (H_PI / 180);
    _maxGunTurn = (float)(par >> "maxGunTurn") * (H_PI / 180);
    _minGunTurnAI = (float)(par >> "minGunTurnAI") * (H_PI / 180);
    _maxGunTurnAI = (float)(par >> "maxGunTurnAI") * (H_PI / 180);

    // trieder fixed to ±30°/±60° — not config-driven
    _minTriedrElev = -30 * (H_PI / 180);
    _maxTriedrElev = +60 * (H_PI / 180);
    _minTriedrTurn = -30 * (H_PI / 180);
    _maxTriedrTurn = +30 * (H_PI / 180);

    _minHeadTurnAI = (float)(par >> "minHeadTurnAI") * (H_PI / 180);
    _maxHeadTurnAI = (float)(par >> "maxHeadTurnAI") * (H_PI / 180);

    _canHideBodies = par >> "canHideBodies";
    _canDeactivateMines = par >> "canDeactivateMines";

    _head.Load(par);

    _hitSound.Load(par, "hitSounds");

    GetValue(_addSound, par >> "additionalSound");

    _woman = false;
    const ParamEntry* entry = par.FindEntry("woman");
    if (entry)
    {
        _woman = *entry;
    }
}

// Engine-facing names (bones, memory points, selections) default to OFP's Czech
// names. A class may name its own -- the Arma 1 properties (boneHead, weaponBone,
// memoryPointAim, selectionHeadWound, ...) are read where present, so an Arma 1
// model can be driven by this code without renaming its selections.
static RStringB ManNameOr(const ParamEntry& par, const char* key, const char* fallback)
{
    const ParamEntry* entry = par.FindEntry(key);
    if (!entry || entry->IsClass() || entry->IsArray())
        return RStringB(fallback);
    RStringB value = *entry;
    return value.GetLength() > 0 ? value : RStringB(fallback);
}

void ManType::InitShape()
{
    _scopeLevel = 2;

    base::InitShape();

    const ParamEntry& par = *_par;

    for (int l = 0; l < MAX_LOD_LEVELS; l++)
    {
        _nvGogglesProxyIndex[l] = -1;
        if (l >= _shape->NLevels())
        {
            continue;
        }
        Shape* shape = _shape->Level(l);
        if (!shape)
        {
            continue;
        }
        for (int p = 0; p < shape->NProxies(); p++)
        {
            const ProxyObject& po = shape->Proxy(p);
            if (strcmpi(po.name, "nvg_proxy"))
            {
                continue;
            }
            _nvGogglesProxyIndex[l] = p;
            break;
        }
    }

    // Arma 3 gear: the models the class wears (see _a3Gear) and, per LOD, which of the
    // man's placeholder proxies draws which. Nothing for any other man.
    const bool arma3 = Arma1Compat::Active() && Arma1Compat::Generation() >= 3;
    static const char* const gearKeys[A3GearN] = {nullptr, "a3Headgear", "a3Vest", "a3Backpack", "a3Goggles", "a3NVG"};
    for (int g = 0; g < A3GearN; g++)
    {
        _a3Gear[g] = nullptr;
        _a3GearColours[g].clear();
        const ParamEntry* entry = arma3 && gearKeys[g] ? par.FindEntry(gearKeys[g]) : nullptr;
        if (!entry || entry->IsClass() || entry->IsArray())
            continue;
        const RStringB model = *entry;
        if (model.GetLength() == 0)
            continue;
        _a3Gear[g] = Shapes.New(::GetShapeName(model), false, true);
        if (!_a3Gear[g])
            continue;
        _a3Gear[g]->SetAutoCenter(false);
        _a3Gear[g]->CalculateMinMax();
        const ParamEntry* sels = par.FindEntry(RString(gearKeys[g]) + RString("Selections"));
        const ParamEntry* texs = par.FindEntry(RString(gearKeys[g]) + RString("Textures"));
        if (!sels || !sels->IsArray() || !texs || !texs->IsArray())
            continue;
        for (int i = 0; i < sels->GetSize() && i < texs->GetSize(); i++)
        {
            RString path = (RStringB)(*texs)[i];
            const char* p = path.Data();
            if (*p == '\\')
                p++;
            RString lower = p;
            lower.Lower();
            Ref<Texture> texture = GlobLoadTexture(lower);
            if (!texture)
                continue;
            A3GearColour& colour = _a3GearColours[g].emplace_back();
            colour.selection.Init(_a3Gear[g], (RStringB)(*sels)[i], nullptr);
            colour.texture = texture;
        }
    }
    for (int l = 0; l < MAX_LOD_LEVELS; l++)
    {
        _a3GearProxySlot[l].clear();
        Shape* shape = arma3 && l < _shape->NLevels() ? _shape->Level(l) : nullptr;
        if (!shape)
            continue;
        _a3GearProxySlot[l].assign(shape->NProxies(), -1);
        for (int p = 0; p < shape->NProxies(); p++)
        {
            std::string name = (const char*)shape->Proxy(p).name;
            for (char& c : name)
                c = c == '/' ? '\\' : static_cast<char>(tolower(static_cast<unsigned char>(c)));
            const size_t slash = name.find_last_of('\\');
            const std::string leaf = slash == std::string::npos ? name : name.substr(slash + 1);
            const bool gearProxy = name.find("\\proxies\\") != std::string::npos;
            int slot = -1;
            // the head: \heads\..., or a placeholder \proxies\head_male (C_man_1's poloshirt, the arsenal man), which
            // drew as an empty placeholder in place of his face
            if (name.find("\\heads\\") != std::string::npos || (gearProxy && leaf.rfind("head_", 0) == 0))
                slot = A3GearHead;
            else if (gearProxy && leaf == "headgear")
                slot = A3GearHeadgear;
            else if (gearProxy && leaf == "equipment")
                slot = A3GearVest;
            else if (gearProxy && leaf == "backpack")
                slot = A3GearBackpack;
            else if (gearProxy && leaf == "glasses")
                slot = A3GearGoggles;
            else if (gearProxy && leaf == "nvg")
                slot = A3GearNVG;
            // kept even where the class wears nothing there: a script may dress him (Man::SetA3Gear)
            _a3GearProxySlot[l][p] = static_cast<signed char>(slot);
        }
    }

    Shape* mem = _shape->MemoryLevel();
    PoseidonAssert(mem);

    // An Arma 2 man names its memory points in English ("aimpoint", "aiming_axis",
    // "head_axis", "footstepl"); the imported class does not carry CAManBase's
    // memoryPoint* entries, so the OFP default is tried first and then the Arma 2 name.
    // Without "aiming_axis" the player's aim turned his rifle about his feet.
    const auto pointOr = [&](const char* key, const char* ofpName, const char* a2Name) {
        if (!mem)
            return -1;
        int index = mem->PointIndex(ManNameOr(par, key, ofpName));
        if (index < 0 && a2Name)
            index = mem->PointIndex(a2Name);
        return index;
    };
    _cameraPoint = pointOr("memoryPointAim", "zamerny", "aimpoint");
    _pilotPoint = mem ? mem->FindNamedSel("pilot") : -1;
    // An EMPTY "pilot" selection is no pilot point. Every reader takes sel[0] of it (the camera /
    // eye position), and community MLODs ship memory selections with no points -- fml_vorhees'
    // Jason models (loco*.p3d) crashed the game in Man::CalculateCameraPosition on spawn, in a
    // mission or an editor preview. OFP shrugged these off; the readers already fall back to the
    // aiming position when this is -1.
    if (_pilotPoint >= 0 && mem->NamedSel(_pilotPoint).Size() <= 0)
    {
        LOG_WARN(Physics, "{}: memory selection 'pilot' has no points; using the aiming position",
                 (const char*)GetName());
        _pilotPoint = -1;
    }

    _gunPosIndex = mem ? mem->PointIndex("usti hlavne") : -1;
    _gunEndIndex = mem ? mem->PointIndex("konec hlavne") : -1;

    WoundInfo woundInfo;
    woundInfo.LoadAndRegister(_shape, par >> "wounds");
    _headWound.Init(_shape, woundInfo, ManNameOr(par, "selectionHeadWound", "head injury"), nullptr);
    _bodyWound.Init(_shape, woundInfo, ManNameOr(par, "selectionBodyWound", "body injury"), nullptr);
    _lArmWound.Init(_shape, woundInfo, ManNameOr(par, "selectionLArmWound", "l arm injury"), nullptr);
    _rArmWound.Init(_shape, woundInfo, ManNameOr(par, "selectionRArmWound", "r arm injury"), "p arm injury");
    _lLegWound.Init(_shape, woundInfo, ManNameOr(par, "selectionLLegWound", "l leg injury"), nullptr);
    _rLegWound.Init(_shape, woundInfo, ManNameOr(par, "selectionRLegWound", "r leg injury"), "p leg injury");

    _head.InitShape(par, _shape);

    _headHide.Init(_shape, ManNameOr(par, "selectionHeadHide", "hlava"), nullptr);
    _neckHide.Init(_shape, ManNameOr(par, "selectionNeckHide", "krk"), nullptr);

    _lightPos = _shape->MemoryPoint("L svetlo");
    _lightDir = _shape->MemoryPoint("konec L svetla") - _lightPos;
    _lightDir.Normalize();

    _insideView = 0;
    _gunnerView = 0;

    _stepLIndex = pointOr("memoryPointLStep", "stopaL", "footstepl");
    _stepRIndex = pointOr("memoryPointRStep", "stopaP", "footstepr");

    _aimPoint = -1;
    _aimingAxisPoint = -1;
    _headAxisPoint = -1;
    if (mem)
    {
        _aimPoint = pointOr("memoryPointAim", "zamerny", "aimpoint");
        if (_aimPoint < 0)
        {
            LOG_DEBUG(Physics, "No aim point in {}", (const char*)GetName());
        }
        _aimingAxisPoint = pointOr("memoryPointAimingAxis", "osa mireni", "aiming_axis");
        _headAxisPoint = pointOr("memoryPointHeadAxis", "osa otaceni", "head_axis");
        if (_headAxisPoint < 0)
        {
            _headAxisPoint = _aimingAxisPoint;
        }
    }

    int level;
    level = _shape->FindSpecLevel(VIEW_PILOT);
    if (level >= 0)
    {
        _insideView = level;
        Shape* shape = _shape->LevelOpaque(level);
        shape->MakeCockpit();
    }
    level = _shape->FindSpecLevel(VIEW_GUNNER);
    if (level >= 0)
    {
        _gunnerView = level;
        Shape* shape = _shape->LevelOpaque(level);
        shape->MakeCockpit();
    }

    RStringB moveName = par >> "Moves";
    const ParamEntry& moves = Pars >> moveName;
    MotionType::Load(moves);

    MovesTypeName name;
    name.shape = _shape;
    name.motionType = this;
    _moveType = MovesTypes.New(name);

    if (_isMan)
    {
        _gunMatIndex = _moveType->GetSkeleton()->FindBone(ManNameOr(par, "weaponBone", "zbran"));
        _rpgMatIndex = _moveType->GetSkeleton()->FindBone(ManNameOr(par, "boneLauncher", "roura"));
        _handMatIndex = _moveType->GetSkeleton()->FindBone(ManNameOr(par, "boneLeftHand", "lruka"));
        _rightHandMatIndex = _moveType->GetSkeleton()->FindBone(ManNameOr(par, "boneRightHand", "pruka"));
        _headMatIndex = _moveType->GetSkeleton()->FindBone(ManNameOr(par, "boneHead", "head"));
        // A man without weapons whose skeleton has no weapon or hand bones (an Arma 2
        // animal: weapons[] = {}) holds nothing; only a soldier missing them is an error.
        const ParamEntry* weapons = par.FindEntry("weapons");
        const bool unarmed = weapons && weapons->IsArray() && weapons->GetSize() == 0;
        if (unarmed && (_gunMatIndex < 0 || _rpgMatIndex < 0 || _handMatIndex < 0 || _rightHandMatIndex < 0))
        {
            LOG_DEBUG(Physics, "{}: no weapon/hand bones (unarmed)", (const char*)_shape->GetName());
        }
        else if (_gunMatIndex < 0)
        {
            LOG_ERROR(Physics, "Bone 'zbran' not found in {}", (const char*)_shape->GetName());
        }
        if (_rpgMatIndex < 0 && !unarmed)
        {
            LOG_ERROR(Physics, "Bone 'roura' not found in {}", (const char*)_shape->GetName());
        }
        if (_handMatIndex < 0 && !unarmed)
        {
            LOG_ERROR(Physics, "Bone 'lruka' not found in {}", (const char*)_shape->GetName());
        }
        if (_rightHandMatIndex < 0 && !unarmed)
        {
            LOG_ERROR(Physics, "Bone 'pruka' not found in {}", (const char*)_shape->GetName());
        }
    }
    else
    {
        _gunMatIndex = -1;
        _rpgMatIndex = -1;
        _handMatIndex = -1;
        _rightHandMatIndex = -1;
    }

    // Note: search proxies in memory level instead of MemoryLevel()
    Shape* proxyContainer = _shape->MemoryLevel();
    _priWeaponIndex = -1; // index of corresponding proxy
    _secWeaponIndex = -1;
    _handGunIndex = -1;
    if (proxyContainer)
    {
        for (int i = 0; i < proxyContainer->NProxies(); i++)
        {
            const ProxyObject& proxy = proxyContainer->Proxy(i);
            if (dyn_cast<ProxySecWeapon, Object>(proxy.obj))
            {
                _secWeaponIndex = i;
            }
            else if (dyn_cast<ProxyHandGun, Object>(proxy.obj))
            {
                _handGunIndex = i;
            }
            else if (dyn_cast<ProxyWeapon, Object>(proxy.obj))
            {
                _priWeaponIndex = i;
            }
        }
    }

    int headIndex = GetSkeleton()->FindBone(ManNameOr(par, "boneHead", "hlava"));
    if (headIndex >= 0)
    {
        _headOnlyWeight.Add(AnimationRTPair(headIndex, 1));
    }
    else
    {
        if (_isMan)
        {
            LOG_ERROR(Physics, "Bone 'hlava' not found in {}", (const char*)_shape->GetName());
        }
    }

    DEF_HIT(_shape, _headHit, ManNameOr(par, "hitNameHead", "hlava"), nullptr, GetArmor() * (float)(par >> "armorHead"));
    DEF_HIT(_shape, _bodyHit, ManNameOr(par, "hitNameBody", "telo"), nullptr, GetArmor() * (float)(par >> "armorBody"));
    DEF_HIT(_shape, _handsHit, ManNameOr(par, "hitNameHands", "ruce"), nullptr, GetArmor() * (float)(par >> "armorHands"));
    DEF_HIT(_shape, _legsHit, ManNameOr(par, "hitNameLegs", "nohy"), nullptr, GetArmor() * (float)(par >> "armorLegs"));
}

void ManType::DeinitShape()
{
    _headWound.Unload();
    _bodyWound.Unload();
    _lArmWound.Unload();
    _rArmWound.Unload();
    _lLegWound.Unload();
    _rLegWound.Unload();

    MotionType::Unload();
    _moveType = nullptr;
    // Note: compact MovesTypes bank
}

ActionMap* ManType::GetActionMap(MoveId move) const
{
    ActionMap* map = _moveType->GetActionMap(move);
    if (!map)
    {
        map = MotionType::GetNoActions();
    }
    return map;
}

namespace
{
// A config value as text ("" when absent or not a plain value).
RString PlainText(const ParamEntry* cls, const char* name)
{
    const ParamEntry* e = cls ? cls->FindEntry(name) : nullptr;
    return e && !e->IsClass() && !e->IsArray() ? RString((RStringB)*e) : RString();
}
} // namespace

void Man::SetA3Gear(int slot, const RString& itemClass)
{
    if (slot <= ManType::A3GearHead || slot >= ManType::A3GearN)
        return;
    _a3GearSet[slot] = true;
    _a3GearShape[slot] = nullptr;
    _a3GearColour[slot].clear();
    _a3GearClass[slot] = itemClass;
    if (itemClass.GetLength() == 0)
        return;
    // headgear, vests and night vision are CfgWeapons items (their worn model is ItemInfo's
    // uniformModel; goggles flipped up, as worn when not looked through, its modelOff), a
    // backpack a CfgVehicles class, goggles a CfgGlasses class; their colours are
    // hiddenSelections / hiddenSelectionsTextures
    const bool backpack = slot == ManType::A3GearBackpack;
    const bool glasses = slot == ManType::A3GearGoggles;
    const ParamEntry* cls =
        Arma1Compat::FindConfigClass(backpack ? "CfgVehicles" : glasses ? "CfgGlasses" : "CfgWeapons", itemClass);
    if (!cls || !cls->IsClass())
        return;
    const ParamEntry* info = backpack || glasses ? nullptr : cls->FindEntry("ItemInfo");
    if (info && !info->IsClass())
        info = nullptr;
    RString model = slot == ManType::A3GearNVG ? PlainText(info, "modelOff") : RString();
    if (model.GetLength() == 0)
        model = PlainText(info, "uniformModel");
    if (model.GetLength() == 0)
        model = PlainText(cls, "model");
    if (model.GetLength() == 0)
        return;
    _a3GearShape[slot] = Shapes.New(::GetShapeName(model), false, true);
    if (!_a3GearShape[slot])
        return;
    _a3GearShape[slot]->SetAutoCenter(false);
    _a3GearShape[slot]->CalculateMinMax();
    const ParamEntry* sels = info ? info->FindEntry("hiddenSelections") : nullptr;
    if (!sels || !sels->IsArray())
        sels = cls->FindEntry("hiddenSelections");
    const ParamEntry* texs = cls->FindEntry("hiddenSelectionsTextures");
    if (!sels || !sels->IsArray() || !texs || !texs->IsArray())
        return;
    for (int i = 0; i < sels->GetSize() && i < texs->GetSize(); i++)
    {
        RString path = (RStringB)(*texs)[i];
        const char* p = path.Data();
        if (*p == '\\')
            p++;
        RString lower = p;
        lower.Lower();
        Ref<Texture> texture = GlobLoadTexture(lower);
        if (!texture)
            continue;
        ManType::A3GearColour& colour = _a3GearColour[slot].emplace_back();
        colour.selection.Init(_a3GearShape[slot], (RStringB)(*sels)[i], nullptr);
        colour.texture = texture;
    }
}

namespace
{
// The Arma 3 class behind a man's (generated) class, for what it wears.
const ParamEntry* A3ClassOf(const ManType* type)
{
    if (!type || Arma1Compat::Generation() < 3)
        return nullptr;
    const ParamEntry* cls = Arma1Compat::FindConfigClass("CfgVehicles", Arma1Compat::ScriptClassName(type->GetName()));
    return cls && cls->IsClass() ? cls : nullptr;
}

// A config path compared as the engine finds the file: lower case, no leading backslash, no ".p3d"
std::string PathKey(const RString& path)
{
    std::string s = (const char*)path;
    for (char& c : s)
        c = c == '/' ? '\\' : static_cast<char>(tolower(static_cast<unsigned char>(c)));
    if (!s.empty() && s[0] == '\\')
        s.erase(0, 1);
    if (s.size() > 4 && s.compare(s.size() - 4, 4, ".p3d") == 0)
        s.resize(s.size() - 4);
    return s;
}

// Whether two soldier classes are the same body: one model in the same colours
bool SameBody(const ParamEntry* a, const ParamEntry* b)
{
    if (!a || !b)
        return false;
    if (PathKey(PlainText(a, "model")) != PathKey(PlainText(b, "model")))
        return false;
    const ParamEntry* ta = a->FindEntry("hiddenSelectionsTextures");
    const ParamEntry* tb = b->FindEntry("hiddenSelectionsTextures");
    const int na = ta && ta->IsArray() ? ta->GetSize() : 0;
    const int nb = tb && tb->IsArray() ? tb->GetSize() : 0;
    if (na != nb)
        return false;
    for (int i = 0; i < na; i++)
        if (PathKey((RStringB)(*ta)[i]) != PathKey((RStringB)(*tb)[i]))
            return false;
    return true;
}
} // namespace

RString Man::A3GearClass(int slot) const
{
    if (slot <= ManType::A3GearHead || slot >= ManType::A3GearN)
        return RString();
    if (_a3GearSet[slot])
        return _a3GearClass[slot];
    // what his class wears (as ManType's _a3Gear): the bag, else the headgear (ItemInfo type
    // 605), the vest (701) or the night vision goggles (616) among its linkedItems
    const ParamEntry* cls = A3ClassOf(Type());
    if (!cls)
        return RString();
    if (slot == ManType::A3GearBackpack)
        return PlainText(cls, "backpack");
    const ParamEntry* items = cls->FindEntry("linkedItems");
    if (slot == ManType::A3GearGoggles)
    {
        // goggles his class lists among its linkedItems (a CfgGlasses class, the VR protagonist's
        // G_Goggles_VR); else his face's (identityTypes), which this engine does not pick
        for (int i = 0; items && items->IsArray() && i < items->GetSize(); i++)
        {
            const RString item = (RStringB)(*items)[i];
            if (const ParamEntry* glasses = Arma1Compat::FindConfigClass("CfgGlasses", item); glasses && glasses->IsClass())
                return item;
        }
        return RString();
    }
    const int wanted = slot == ManType::A3GearHeadgear ? 605 : slot == ManType::A3GearVest ? 701 : 616;
    for (int i = 0; items && items->IsArray() && i < items->GetSize(); i++)
    {
        const RString item = (RStringB)(*items)[i];
        const ParamEntry* weapon = Arma1Compat::FindConfigClass("CfgWeapons", item);
        const ParamEntry* info = weapon && weapon->IsClass() ? weapon->FindEntry("ItemInfo") : nullptr;
        const ParamEntry* type = info && info->IsClass() ? info->FindEntry("type") : nullptr;
        if (type && !type->IsClass() && !type->IsArray() && (int)*type == wanted)
            return item;
    }
    return RString();
}

int Man::A3SlotOfItem(const RString& item)
{
    if (item.GetLength() == 0)
        return -1;
    const ParamEntry* cls = Arma1Compat::FindConfigClass("CfgWeapons", item);
    if (!cls || !cls->IsClass())
        return -1;
    std::string sim = (const char*)PlainText(cls, "simulation");
    for (char& c : sim)
        c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    if (sim == "itemmap")
        return 608;
    if (sim == "itemcompass")
        return 609;
    if (sim == "itemwatch")
        return 610;
    if (sim == "itemradio")
        return 611;
    if (sim == "itemgps") // the GPS and the UAV terminals
        return 612;
    return -1;
}

std::vector<RString> Man::A3Items() const
{
    if (_a3ItemsSet)
        return _a3Items;
    std::vector<RString> items;
    const ParamEntry* cls = A3ClassOf(Type());
    const ParamEntry* linked = cls ? cls->FindEntry("linkedItems") : nullptr;
    for (int i = 0; linked && linked->IsArray() && i < linked->GetSize(); i++)
    {
        const RString item = (RStringB)(*linked)[i];
        if (A3SlotOfItem(item) >= 0)
            items.push_back(item);
    }
    return items;
}

bool Man::SetA3Item(const RString& itemName, bool add)
{
    const int slot = A3SlotOfItem(itemName);
    if (slot < 0)
        return false;
    // the config's own spelling, as assignedItems answers it ("ItemRadio" in assignedItems is
    // case-sensitive; an Eden inventory may write "itemradio")
    const ParamEntry* cls = Arma1Compat::FindConfigClass("CfgWeapons", itemName);
    const RString item = cls ? RString(cls->GetName()) : itemName;
    std::vector<RString> items = A3Items();
    // one item per slot: the one there gives way (linkItem "ItemGPS" over a terminal)
    items.erase(std::remove_if(items.begin(), items.end(),
                               [&](const RString& i) {
                                   return add ? A3SlotOfItem(i) == slot : stricmp(i, item) == 0;
                               }),
                items.end());
    if (add)
        items.push_back(item);
    _a3Items = std::move(items);
    _a3ItemsSet = true;
    return true;
}

void Man::PickA3IdentityGoggles()
{
    if (Arma1Compat::Generation() < 3 || _a3GearSet[ManType::A3GearGoggles])
        return;
    const ParamEntry* cls = A3ClassOf(Type());
    const ParamEntry* types = cls ? cls->FindEntry("identityTypes") : nullptr;
    if (!types || !types->IsArray() || A3GearClass(ManType::A3GearGoggles).GetLength() > 0)
        return;
    std::vector<std::string> mine;
    std::string key;
    for (int i = 0; i < types->GetSize(); i++)
    {
        std::string t = (const char*)(RStringB)(*types)[i];
        for (char& c : t)
            c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        mine.push_back(t);
        key += t + ",";
    }
    // per identity kind, once: each CfgGlasses class with its weight for these kinds ("None", no
    // goggles, among them)
    static std::map<std::string, std::vector<std::pair<RString, int>>> byKind;
    auto it = byKind.find(key);
    if (it == byKind.end())
    {
        std::vector<std::pair<RString, int>> choices;
        const ParamEntry* root = Arma1Compat::ConfigRoot();
        const ParamEntry* glasses = root ? root->FindEntry("CfgGlasses") : nullptr;
        for (int i = 0; glasses && glasses->IsClass() && i < glasses->GetEntryCount(); i++)
        {
            const ParamEntry& g = glasses->GetEntry(i);
            const ParamEntry* ids = g.IsClass() ? g.FindEntry("identityTypes") : nullptr;
            int weight = 0;
            for (int k = 0; ids && ids->IsArray() && k + 1 < ids->GetSize(); k += 2)
            {
                std::string t = (const char*)(RStringB)(*ids)[k];
                for (char& c : t)
                    c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
                if (std::find(mine.begin(), mine.end(), t) != mine.end())
                    weight += static_cast<int>(static_cast<float>((*ids)[k + 1]));
            }
            if (weight > 0)
                choices.emplace_back(RString(g.GetName()), weight);
        }
        it = byKind.emplace(key, std::move(choices)).first;
    }
    int total = 0;
    for (const auto& c : it->second)
        total += c.second;
    if (total <= 0)
        return;
    // the same pair for the same soldier in the same place: a test run shows what the last one did
    uint32_t h = static_cast<uint32_t>(ID()) * 2654435761u;
    h ^= static_cast<uint32_t>(static_cast<int>(Position().X() * 13.0f + Position().Z() * 7.0f));
    h = (h ^ (h >> 15)) * 2246822519u;
    int pick = static_cast<int>((h ^ (h >> 13)) % static_cast<uint32_t>(total));
    for (const auto& [name, weight] : it->second)
    {
        if ((pick -= weight) >= 0)
            continue;
        if (stricmp(name, "None") != 0)
            SetA3Gear(ManType::A3GearGoggles, name);
        return;
    }
}

RString Man::A3UniformClass() const
{
    if (_a3UniformSet)
        return _a3UniformClass;
    return PlainText(A3ClassOf(Type()), "uniformClass");
}

void Man::SetA3Uniform(const RString& itemClass)
{
    _a3UniformSet = true;
    _a3UniformClass = itemClass;
    _a3Uniform = nullptr;
    _a3UniformWeights = nullptr;
    _a3UniformColour.clear();
    const ManType* type = Type();
    // taken off: the body his class undresses to (nakedUniform, the underwear)
    const RString item = itemClass.GetLength() > 0 ? itemClass : PlainText(A3ClassOf(type), "nakedUniform");
    if (item.GetLength() == 0)
        return;
    // the uniform item names the soldier class whose model and colours are the body
    const ParamEntry* cls = Arma1Compat::FindConfigClass("CfgWeapons", item);
    const ParamEntry* info = cls && cls->IsClass() ? cls->FindEntry("ItemInfo") : nullptr;
    const RString bodyClass = PlainText(info && info->IsClass() ? info : nullptr, "uniformClass");
    const ParamEntry* body = bodyClass.GetLength() > 0 ? Arma1Compat::FindConfigClass("CfgVehicles", bodyClass) : nullptr;
    const RString model = body && body->IsClass() ? PlainText(body, "model") : RString();
    const RString name = model.GetLength() > 0 ? ::GetShapeName(model) : RString();
    static int reported = 0;
    // the body he wears already (an Eden unit's inventory names his own uniform): his own model
    if (SameBody(body, A3ClassOf(type)))
        return;
    if (name.GetLength() == 0 || !QIFStreamB::FileExist(name) || !type->_moveType || !type->_moveType->GetSkeleton())
    {
        if (reported++ < 40)
            LOG_INFO(Mission, "Arma 3 uniform {}: no body for {} ({} '{}')", (const char*)GetDebugName(),
                     (const char*)item, (const char*)bodyClass, (const char*)model);
        return;
    }
    _a3Uniform = Shapes.New(name, type->_shapeReversed, true);
    if (!_a3Uniform)
        return;
    WeightInfoName wname;
    wname.shape = _a3Uniform.GetRef();
    wname.skeleton = type->_moveType->GetSkeleton();
    _a3UniformWeights = WeigthBank.New(wname);
    // once per body: every man wearing it shares the bank's weights
    bool prepared = false;
    for (int l = 0; l < _a3Uniform->NLevels() && !prepared; l++)
        prepared = _a3Uniform->Level(l) && (*_a3UniformWeights)[l].Size() > 0;
    if (!prepared)
        type->_moveType->GetSkeleton()->Prepare(_a3Uniform, *_a3UniformWeights);
    // its first-person LOD as the man's own (ManType::InitShape)
    if (const int pilot = _a3Uniform->FindSpecLevel(VIEW_PILOT); pilot >= 0)
        _a3Uniform->LevelOpaque(pilot)->MakeCockpit();
    const ParamEntry* sels = body->FindEntry("hiddenSelections");
    const ParamEntry* texs = body->FindEntry("hiddenSelectionsTextures");
    // the insignia and squad logo without a texture are hidden, as in Arma 3 (a black square on the sleeve)
    for (int i = 0; sels && sels->IsArray() && i < sels->GetSize(); i++)
    {
        RString sel = (RStringB)(*sels)[i];
        sel.Lower();
        const bool noTexture = !texs || !texs->IsArray() || i >= texs->GetSize() || ((RStringB)(*texs)[i]).GetLength() == 0;
        if (noTexture && (sel == RString("insignia") || sel == RString("clan") || sel == RString("clan_sign")))
        {
            ManType::A3GearColour& hidden = _a3UniformColour.emplace_back();
            hidden.selection.Init(_a3Uniform, (RStringB)(*sels)[i], nullptr);
        }
    }
    for (int i = 0; sels && texs && sels->IsArray() && texs->IsArray() && i < sels->GetSize() && i < texs->GetSize(); i++)
    {
        RString path = (RStringB)(*texs)[i];
        const char* p = path.Data();
        if (*p == '\\')
            p++;
        if (*p == 0 || *p == '#')
            continue;
        RString lower = p;
        lower.Lower();
        Ref<Texture> texture = GlobLoadTexture(lower);
        if (!texture)
            continue;
        ManType::A3GearColour& colour = _a3UniformColour.emplace_back();
        colour.selection.Init(_a3Uniform, (RStringB)(*sels)[i], nullptr);
        colour.texture = texture;
    }
    if (reported++ < 40)
        LOG_INFO(Mission, "Arma 3 uniform {}: wears {} ({}, {} colours)", (const char*)GetDebugName(),
                 (const char*)item, (const char*)name, _a3UniformColour.size());
}

// His uniform's body, posed with his own bone matrices as the Arrowhead backpack is: moved
// from his body's stored coordinates into the uniform's, at the uniform's own LOD. His
// proxies (head, gear, weapons) stay his model's: Arma 3 bodies share one skeleton.
bool Man::DrawReplacedBody(int level, ClipFlags clipFlags, int special, const Matrix4& transform, float dist2,
                           float z2, const LightList& lights)
{
    if (!_a3UniformSet || !_a3Uniform || !_a3UniformWeights)
        return false;
    const ManType* type = Type();
    const bool inside = level == type->_insideView && level > 0;
    if (!inside && _shape->Resolution(level) >= 900.0f)
        return false;
    MATRIX_4_ARRAY(matrix, 128);
    PrepareCorrectedPose(level, matrix);
    if (matrix.Size() <= 0)
        return false;
    const Vector3 d = _shape->AnimationOrigin() - _a3Uniform->AnimationOrigin();
    const Matrix4 toBody(MTranslation, d);
    const Matrix4 fromBody(MTranslation, -d);
    const Matrix4 pTransform = transform * toBody;
    const int pLevel = inside ? _a3Uniform->FindSpecLevel(VIEW_PILOT)
                              : GScene->LevelFromDistance2(_a3Uniform, dist2, pTransform.Scale(), pTransform.Direction(),
                                                           GScene->GetCamera()->Direction());
    if (pLevel < 0 || pLevel == LOD_INVISIBLE)
        return false;
    Shape* shape = _a3Uniform->LevelOpaque(pLevel);
    if (!shape || shape->NFaces() <= 0)
        return false;
    // a LOD the skeleton weights were not prepared for (loaded after them) is not posed: his
    // own body is drawn rather than skinning with weights that do not cover its vertices
    if ((*_a3UniformWeights)[pLevel].Size() < shape->NPos())
        return false;
    MATRIX_4_ARRAY(bodyMatrix, 128);
    bodyMatrix.Resize(matrix.Size());
    for (int i = 0; i < matrix.Size(); i++)
        bodyMatrix[i] = fromBody * matrix[i] * toBody;
    AnimationRT::ApplyMatrices(*_a3UniformWeights, _a3Uniform, pLevel, bodyMatrix);
    for (const ManType::A3GearColour& colour : _a3UniformColour)
    {
        if (!colour.texture)
        {
            colour.selection.Hide(_a3Uniform, pLevel); // an empty insignia
            continue;
        }
        colour.selection.Unhide(_a3Uniform, pLevel);
        colour.selection.SetTexture(_a3Uniform, pLevel, colour.texture);
    }
    const int spec = shape->Special() | GetObjSpecial() | (special & FogDisabled);
    shape->PrepareTextures(z2, spec);
    shape->Draw(this, lights, clipFlags, spec, pTransform, pTransform.InverseScaled());
    return true;
}

// A vest or backpack posed with his bone matrices as his uniform is (DrawReplacedBody). Arma 3 gear is modelled
// around the same body at the same origin and weighted to the same skeleton (pelvis, spine..spine3, shoulders), so
// held rigidly on spine3 its belt pouches did not follow the hips and its straps not the shoulders.
// OP_A3_RIGID_GEAR=1 keeps the rigid proxy.
bool Man::DrawSkinnedA3Gear(int gearSlot, LODShapeWithShadow* gear, int level, const Matrix4& transform, float dist2,
                            float z2, const LightList& lights)
{
    static const bool rigid = [] {
        const char* e = std::getenv("OP_A3_RIGID_GEAR");
        return e && *e == '1';
    }();
    const ManType* type = Type();
    if (rigid || !gear || !type->_moveType || !type->_moveType->GetSkeleton())
        return false;
    // in first person too: a rigid copy would be drawn with the vertices another man's pose left in the shared LOD
    const bool inside = level == type->_insideView && level > 0;
    if (!inside && _shape->Resolution(level) >= 900.0f)
        return false;
    // one weight set per gear model and skeleton, shared by every man wearing it
    static std::map<std::pair<const LODShape*, const void*>, Ref<WeightInfo>> weightsOf;
    Skeleton* skeleton = type->_moveType->GetSkeleton();
    Ref<WeightInfo>& weights = weightsOf[{gear, skeleton}];
    if (!weights)
    {
        WeightInfoName wname;
        wname.shape = gear;
        wname.skeleton = skeleton;
        weights = WeigthBank.New(wname);
        bool prepared = false;
        for (int l = 0; l < gear->NLevels() && !prepared; l++)
            prepared = gear->Level(l) && (*weights)[l].Size() > 0;
        if (!prepared)
            skeleton->Prepare(gear, *weights);
    }
    MATRIX_4_ARRAY(matrix, 128);
    PrepareCorrectedPose(level, matrix);
    if (matrix.Size() <= 0)
        return false;
    const Vector3 d = _shape->AnimationOrigin() - gear->AnimationOrigin();
    const Matrix4 toBody(MTranslation, d);
    const Matrix4 fromBody(MTranslation, -d);
    const Matrix4 pTransform = transform * toBody;
    int pLevel = inside ? gear->FindSpecLevel(VIEW_PILOT) : -1;
    if (pLevel < 0)
        pLevel = GScene->LevelFromDistance2(gear, dist2, pTransform.Scale(), pTransform.Direction(),
                                            GScene->GetCamera()->Direction());
    if (pLevel < 0 || pLevel == LOD_INVISIBLE)
        return pLevel == LOD_INVISIBLE; // nothing to draw at this distance, and no rigid copy either
    // OP_A3_GEARLOG=1: why a worn model was not skinned (it is then drawn rigid at its proxy), once per model
    static const bool whyLog = [] {
        const char* e = std::getenv("OP_A3_GEARLOG");
        return e && *e == '1';
    }();
    const auto notSkinned = [&](const char* why) {
        static std::set<std::pair<const LODShape*, std::string>> told;
        if (whyLog && told.size() < 200 && told.insert({gear, why}).second)
            LOG_INFO(Graphics, "A3 gear not skinned: {} slot {} lod {}: {}", (const char*)gear->GetName(), gearSlot,
                     pLevel, why);
        return false;
    };
    // The weights are made once, for the LODs loaded at that moment. A LOD streamed in later had none, so the model
    // was drawn rigid there (press vest: chest pieces at the hip) or, for night vision goggles, not at all (ENVG-II and
    // CSAT goggles invisible, tests_seat5_423bdb4: "no skin weights at this LOD" at lod 0). Weigh such a LOD now.
    const auto weighLevel = [&](int l) {
        Shape* s = gear->Level(l);
        if (!s || (*weights)[l].Size() >= s->NPos())
            return;
        AnimationRTWeights fresh;
        fresh.Init(s);
        for (int b = 0; b < skeleton->NBones(); b++)
            if (const int sel = s->FindNamedSel(skeleton->GetBone(b)); sel >= 0)
                fresh.AddSelection(s, sel, b);
        fresh.Normalize();
        (*weights)[l] = fresh;
    };
    weighLevel(pLevel);
    Shape* shape = gear->LevelOpaque(pLevel);
    // night vision goggles whose LOD for this distance has no skin weights take the nearest finer one that has:
    // they cannot be drawn rigid (modelled in the man's frame)
    if (gearSlot == ManType::A3GearNVG && (!shape || (*weights)[pLevel].Size() < shape->NPos()))
        for (int l = pLevel - 1; l >= 0; l--)
        {
            weighLevel(l);
            if (Shape* s = gear->LevelOpaque(l); s && s->NFaces() > 0 && (*weights)[l].Size() >= s->NPos())
            {
                pLevel = l;
                shape = s;
                break;
            }
        }
    if (!shape || shape->NFaces() <= 0)
        return notSkinned("no faces at this LOD");
    // a model without skin weights for this LOD (not weighted to the skeleton) stays a rigid proxy
    if ((*weights)[pLevel].Size() < shape->NPos())
        return notSkinned("no skin weights at this LOD");
    // a helmet, goggles or NVG partly weighted (to the head bone only where a strap is) stays rigid on the head
    const bool onHead = gearSlot == ManType::A3GearHeadgear || gearSlot == ManType::A3GearGoggles ||
                        gearSlot == ManType::A3GearNVG;
    if (onHead && !AllVerticesWeighted(gear, pLevel, (*weights)[pLevel], shape->NPos()))
        return notSkinned("not every vertex weighted");
    // The man is loaded reversed (OFP's convention: x and z turned), his gear is not; its bones' matrices work in
    // the turned frame, so the gear's vertices are turned into it first. Without that every pack and bag sat on his
    // chest and the belt pouches stood off the wrong hip (owner's arsenal shots, 2026-12-03; OP_A3_GEARLOG: body
    // reversed true, gear reversed false). OP_A3_GEAR_UNTURNED=1 keeps the old placement.
    static const bool unturned = [] {
        const char* e = std::getenv("OP_A3_GEAR_UNTURNED");
        return e && *e == '1';
    }();
    // Night vision goggles are turned like every other piece. 644aae3 left them unturned (read as "facing the other
    // way"); that put them 8 cm behind the head bone, on the crown with the mount facing back (tests_seat5_423bdb4).
    // In the turned frame front is +z: the CSAT helmet's face_jawbone lies at z +0.10. OP_A3_NVG_UNTURNED=1: old way.
    static const bool nvgUnturned = [] {
        const char* e = std::getenv("OP_A3_NVG_UNTURNED");
        return e && *e == '1';
    }();
    const bool facesBack = nvgUnturned && gearSlot == ManType::A3GearNVG;
    const bool turn =
        !unturned && ((_shape->Remarks() & REM_REVERSED) && !(gear->Remarks() & REM_REVERSED)) != facesBack;
    // gear stored -> body stored: unturned a shift by the two origins (toBody), turned the gear about its own origin
    const Matrix4 gearToBody =
        turn ? Matrix4(MTranslation, _shape->AnimationOrigin()) * Matrix4(MScale, -1, +1, -1) *
                   Matrix4(MTranslation, -gear->AnimationOrigin())
             : toBody;
    MATRIX_4_ARRAY(gearMatrix, 128);
    gearMatrix.Resize(matrix.Size());
    // Face bones (face_jawbone, lips, cheeks ...) are not posed for these men: the head draws them as the head bone
    // (DrawArma2Head). Gear weighted to them followed their stale matrices: a balaclava or bandana skinned at lod 0
    // hung as a flat sheet down to the chest (tests_seat6_c30db5e). They move with the head bone here too.
    static std::map<const void*, std::vector<char>> faceBonesOf;
    std::vector<char>& faceBone = faceBonesOf[skeleton];
    if (faceBone.size() != static_cast<size_t>(skeleton->NBones()))
    {
        faceBone.assign(skeleton->NBones(), 0);
        static const char* const prefixes[] = {"face_", "l_eye", "r_eye", "eye", "eyebrow", "lip", "jaw",
                                               "tongue", "forehead", "cheek", "nose", "chin", "ear"};
        for (int b = 0; b < skeleton->NBones(); b++)
            if (const char* n = skeleton->GetBone(b))
                for (const char* p : prefixes)
                    if (_strnicmp(n, p, strlen(p)) == 0)
                    {
                        faceBone[b] = 1;
                        break;
                    }
    }
    const int headBone = skeleton->FindBone("head");
    for (int i = 0; i < matrix.Size(); i++)
    {
        const bool face = headBone >= 0 && headBone < matrix.Size() && i < static_cast<int>(faceBone.size()) &&
                          faceBone[i] != 0;
        gearMatrix[i] = fromBody * matrix[face ? headBone : i] * gearToBody;
    }
    AnimationRT::ApplyMatrices(*weights, gear, pLevel, gearMatrix);
    // OP_A3_GEARLOG=1: once per worn model and LOD, which bones its vertices hang on and where they lie at rest
    // (in the man's frame), next to his uniform's vertices on the same bone: a strap on the wrong bone or a pouch
    // off the leg shows as a bone whose two means are far apart (owner's arsenal shots, 2026-12-03)
    static const bool gearBoneLog = [] {
        const char* e = std::getenv("OP_A3_GEARLOG");
        return e && *e == '1';
    }();
    if (gearBoneLog)
    {
        static std::set<std::pair<const LODShape*, int>> told;
        if (told.size() < 400 && told.insert({gear, pLevel}).second)
        {
            struct Sum
            {
                int n = 0;
                Vector3 at = VZero;
            };
            const auto dominant = [](const AnimationRTWeight& w) {
                int best = -1;
                float most = -1.0f;
                for (int k = 0; k < w.Size(); k++)
                    if (w[k].GetWeight() > most)
                    {
                        most = w[k].GetWeight();
                        best = w[k].GetSel();
                    }
                return best;
            };
            std::map<int, Sum> gearBones, bodyBones;
            const AnimationRTWeights& gw = (*weights)[pLevel];
            for (int i = 0; i < shape->NPos() && i < gw.Size(); i++)
            {
                Sum& s = gearBones[dominant(gw[i])];
                s.n++;
                s.at += gearToBody.FastTransform(shape->OrigPos(i));
            }
            int uLevel = -1;
            Shape* ushape = nullptr;
            if (_a3UniformSet && _a3Uniform && _a3UniformWeights)
            {
                uLevel = std::min(pLevel, _a3Uniform->NLevels() - 1);
                ushape = _a3Uniform->LevelOpaque(uLevel);
                const Matrix4 uToBody(MTranslation, _shape->AnimationOrigin() - _a3Uniform->AnimationOrigin());
                const AnimationRTWeights& uw = (*_a3UniformWeights)[uLevel];
                for (int i = 0; ushape && i < ushape->NPos() && i < uw.Size(); i++)
                {
                    Sum& s = bodyBones[dominant(uw[i])];
                    s.n++;
                    s.at += uToBody.FastTransform(ushape->OrigPos(i));
                }
            }
            std::string line;
            for (const auto& [bone, s] : gearBones)
            {
                const Vector3 g = s.at / static_cast<float>(std::max(s.n, 1));
                line += fmt::format(" | {} n{} at {:.2f},{:.2f},{:.2f}",
                                    bone >= 0 && bone < skeleton->NBones() ? (const char*)skeleton->GetBone(bone) : "-",
                                    s.n, g.X(), g.Y(), g.Z());
                if (const auto b = bodyBones.find(bone); b != bodyBones.end())
                {
                    const Vector3 u = b->second.at / static_cast<float>(std::max(b->second.n, 1));
                    line += fmt::format(" body {:.2f},{:.2f},{:.2f}", u.X(), u.Y(), u.Z());
                }
            }
            LOG_INFO(Graphics, "A3 gear bones {} lod {} (turned {}, uniform lod {}):{}", (const char*)gear->GetName(),
                     pLevel, turn, uLevel, line);
        }
    }
    for (const ManType::A3GearColour& colour :
         _a3GearSet[gearSlot] ? _a3GearColour[gearSlot] : type->_a3GearColours[gearSlot])
    {
        colour.selection.Unhide(gear, pLevel);
        colour.selection.SetTexture(gear, pLevel, colour.texture);
    }
    const int spec = shape->Special() | GetObjSpecial();
    shape->PrepareTextures(z2, spec);
    shape->Draw(this, lights, ClipAll, spec, pTransform, pTransform.InverseScaled());
    return true;
}

// the uniform's body casts his shadow too (SceneShadowPass), posed as DrawReplacedBody poses it
bool Man::CastReplacedBodyShadow(int level, const Matrix4& transform, float dist2)
{
    if (!_a3UniformSet || !_a3Uniform || !_a3UniformWeights || !GEngine || !GScene || !GScene->GetCamera())
        return false;
    if (level < 0 || _shape->Resolution(level) >= 900.0f)
        return false;
    MATRIX_4_ARRAY(matrix, 128);
    PrepareCorrectedPose(level, matrix);
    if (matrix.Size() <= 0)
        return false;
    const Vector3 d = _shape->AnimationOrigin() - _a3Uniform->AnimationOrigin();
    const Matrix4 toBody(MTranslation, d);
    const Matrix4 fromBody(MTranslation, -d);
    const Matrix4 pTransform = transform * toBody;
    const int pLevel = GScene->LevelFromDistance2(_a3Uniform, dist2, pTransform.Scale(), pTransform.Direction(),
                                                  GScene->GetCamera()->Direction());
    if (pLevel < 0 || pLevel == LOD_INVISIBLE)
        return false;
    Shape* shape = _a3Uniform->LevelOpaque(pLevel);
    if (!shape || shape->NPos() <= 0 || (*_a3UniformWeights)[pLevel].Size() < shape->NPos())
        return false;
    if (!shape->GetVertexBuffer())
    {
        shape->ConvertToVBuffer(shape->NVertex() > 1024 ? VBBigDiscardable : VBSmallDiscardable);
        if (!shape->GetVertexBuffer())
            return false;
    }
    MATRIX_4_ARRAY(bodyMatrix, 128);
    bodyMatrix.Resize(matrix.Size());
    for (int i = 0; i < matrix.Size(); i++)
        bodyMatrix[i] = fromBody * matrix[i] * toBody;
    AnimationRT::ApplyMatrices(*_a3UniformWeights, _a3Uniform, pLevel, bodyMatrix);
    GEngine->AddShadowCaster(*shape, pTransform);
    return true;
}

} // namespace Poseidon
