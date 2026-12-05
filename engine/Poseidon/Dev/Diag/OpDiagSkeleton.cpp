// OpDiag live skeleton (Claude, 26 Nov 2026; Dec: "the enemies should have skeleton meshes like you did for cry of fear
// testing ... so you can track the whole skeleton animating correctly. Also a inhuman / unrealistic twist detector or
// showing the degree of bends on the skeleton while live testing").
//
//   diag_skeleton_live {on, labels?}   every watched man drawn as a skeleton EVERY FRAME (overlay, --diag-draw):
//       bones from the model's own hierarchy - its class's diagSkeleton[] = {"child", "parent", ...} (the Amnesia
//       creatures, build_amnesia) or the CWA soldier's bones - each bone coloured by its twist about its own length
//       against its parent (green < 45 deg, yellow < 90, red beyond), each joint labelled with its bend and twist when
//       it bends over 25 deg or twists over 30; an opened mesh seam ringed magenta ("DETACH n cm"). Events "skel_warn"
//       {bone, kind, deg, move}: kind "twist" (over 100 deg from the parent), "fold" (bent back over 165 deg AND over 70
//       past the bind pose), "snap" (a joint turning over 75 deg against its parent between two frames), "detach" (the
//       joint's seam vertex pair open over 6 cm, deg = cm), "scale" (the bone's matrix off over 10 %, deg = %) - once a
//       second per bone and kind. tools/mwdiag/tools/skel_warn_report.py lists them.
// The twist: the bone's rotation against its parent's (both from the animation matrices, so from the bind pose), split
// into swing and twist about the parent -> child line of the bind pose. The bend: the angle between the parent's bone
// and this one in the current pose (0 = straight).

#include <Poseidon/Dev/Diag/OpDiag.hpp>
#include <Poseidon/Dev/Diag/OpDiagInternal.hpp>

#if POSEIDON_DIAG

#include <Poseidon/Game/Commands/GameStateExtCommon.hpp>
#include <Poseidon/Dev/Harness/HarnessServer.hpp>
#include <Poseidon/Dev/Harness/HarnessProtocol.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/World/World.hpp>
#include <Poseidon/World/Entities/Infantry/SoldierOld.hpp>
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>
#include <Poseidon/IO/ParamFileExt.hpp>

#include <cjson/cJSON.h>

#include <cmath>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#ifdef GetObject
#undef GetObject
#endif

namespace Poseidon::Dev::OpDiag
{
namespace
{
bool s_live = false;
bool s_labels = true;

using Pair = std::pair<std::string, std::string>; // (child, parent)

// the CWA soldier's limbs (as diag_skeleton's stick figure), child first
const char* kStock[][2] = {{"krk", "hlava"},       {"hrudnik", "krk"},     {"zebra", "hrudnik"},  {"bricho", "zebra"},
                           {"prameno", "krk"},     {"pbiceps", "prameno"}, {"ploket", "pbiceps"}, {"pruka", "ploket"},
                           {"lrameno", "krk"},     {"lbiceps", "lrameno"}, {"lloket", "lbiceps"}, {"lruka", "lloket"},
                           {"pzadek", "bricho"},   {"pstehno", "pzadek"},  {"pholen", "pstehno"}, {"pchodidlo", "pholen"},
                           {"pprsty", "pchodidlo"}, {"lzadek", "bricho"},  {"lstehno", "lzadek"}, {"lholen", "lstehno"},
                           {"lchodidlo", "lholen"}, {"lprsty", "lchodidlo"}};

const std::vector<Pair>& LinksOf(Man* m)
{
    static std::unordered_map<std::string, std::vector<Pair>> cache;
    const std::string cls = (const char*)m->GetNonAIType()->GetName();
    auto it = cache.find(cls);
    if (it != cache.end())
        return it->second;
    std::vector<Pair> out;
    const ParamEntry* cv = Pars.FindEntry("CfgVehicles");
    const ParamEntry* c = cv ? cv->FindEntry(cls.c_str()) : nullptr;
    const ParamEntry* e = c ? c->FindEntry("diagSkeleton") : nullptr;
    const Skeleton* sk = m->Type()->MotionType::GetSkeleton();
    if (e && e->IsArray())
    {
        for (int i = 0; i + 1 < e->GetSize(); i += 2)
            out.emplace_back((const char*)(RStringB)(*e)[i], (const char*)(RStringB)(*e)[i + 1]);
    }
#if OPDIAG_SKELETON_PARENTS
    else if (sk && sk->HasParents())
    {
        // (26 Nov 2026) no diagSkeleton[]: the moves class's own hierarchy (skeletonParents[]) - every import that
        // writes it (Amnesia, Chaos Bleeds) is drawn whole; the stock soldier's names fit none of those rigs
        for (int i = 0; i < sk->NBones(); i++)
            if (sk->Parent(i) >= 0)
                out.emplace_back((const char*)sk->GetBone(i), (const char*)sk->GetBone(sk->Parent(i)));
    }
#endif
    else
    {
        for (auto& l : kStock)
            out.emplace_back(l[0], l[1]);
    }
    return cache[cls] = out;
}

// a joint's vertex: the selection's heaviest vertex near its middle (as JointWorld), cached by model and name
int JointVertex(const Shape* lod0, const std::string& name)
{
    static std::map<std::pair<const Shape*, std::string>, int> cache;
    auto key = std::make_pair(lod0, name);
    auto it = cache.find(key);
    if (it != cache.end())
        return it->second;
    int best = -1;
    const int si = lod0->FindNamedSel(name.c_str());
    if (si >= 0)
    {
        const NamedSelection& ns = lod0->NamedSel(si);
        const int nv = lod0->NPos(); // (bug hunt 26 Nov: never index past the vertices)
        Vector3 c = VZero;
        int cnt = 0;
        for (int i = 0; i < ns.Size(); i++)
            if (ns[i] < nv)
            {
                c += lod0->OrigPos(ns[i]);
                cnt++;
            }
        if (cnt > 0)
            c *= 1.0f / cnt;
        float bestScore = 1e30f;
        for (int i = 0; i < ns.Size(); i++)
        {
            if (ns[i] >= nv)
                continue;
            const float score = lod0->OrigPos(ns[i]).Distance2(c) + (255 - ns.Weight(i)) * 0.01f;
            if (score < bestScore)
            {
                bestScore = score;
                best = ns[i];
            }
        }
    }
    return cache[key] = best;
}

// (26 Nov 2026, Dec: "the brute's right hand detach from wrist") the seam of a joint: the child's vertex nearest any
// vertex of the parent's selection (bind pose), skipping vertices in both; gap = their bind distance. Cached.
struct Seam
{
    int vc = -1, vp = -1;
    float gap = 0;
};
Seam SeamOf(const Shape* lod0, const std::string& child, const std::string& parent)
{
    static std::map<std::tuple<const Shape*, std::string, std::string>, Seam> cache;
    auto key = std::make_tuple(lod0, child, parent);
    auto it = cache.find(key);
    if (it != cache.end())
        return it->second;
    Seam s;
    const int sc = lod0->FindNamedSel(child.c_str()), sp = lod0->FindNamedSel(parent.c_str());
    if (sc >= 0 && sp >= 0)
    {
        const NamedSelection& nc = lod0->NamedSel(sc);
        const NamedSelection& np = lod0->NamedSel(sp);
        std::unordered_map<int, bool> inParent;
        for (int j = 0; j < np.Size(); j++)
            inParent[np[j]] = true;
        float best = 1e30f;
        for (int i = 0; i < nc.Size(); i++)
        {
            if (inParent.count(nc[i]) || nc.Weight(i) < 200 || nc[i] >= lod0->NPos())
                continue;
            const Vector3 a = lod0->OrigPos(nc[i]);
            for (int j = 0; j < np.Size(); j++)
            {
                if (np[j] >= lod0->NPos())
                    continue;
                const float d = a.Distance2(lod0->OrigPos(np[j]));
                if (d < best)
                {
                    best = d;
                    s.vc = nc[i];
                    s.vp = np[j];
                }
            }
        }
        if (s.vc >= 0)
            s.gap = std::sqrt(best);
    }
    return cache[key] = s;
}

struct Q
{
    float w, x, y, z;
};

Q QuatOf(const float r[3][3])
{
    Q q;
    const float tr = r[0][0] + r[1][1] + r[2][2];
    if (tr > 0)
    {
        const float s = std::sqrt(tr + 1.0f) * 2;
        q = {0.25f * s, (r[2][1] - r[1][2]) / s, (r[0][2] - r[2][0]) / s, (r[1][0] - r[0][1]) / s};
    }
    else if (r[0][0] > r[1][1] && r[0][0] > r[2][2])
    {
        const float s = std::sqrt(1.0f + r[0][0] - r[1][1] - r[2][2]) * 2;
        q = {(r[2][1] - r[1][2]) / s, 0.25f * s, (r[0][1] + r[1][0]) / s, (r[0][2] + r[2][0]) / s};
    }
    else if (r[1][1] > r[2][2])
    {
        const float s = std::sqrt(1.0f - r[0][0] + r[1][1] - r[2][2]) * 2;
        q = {(r[0][2] - r[2][0]) / s, (r[0][1] + r[1][0]) / s, 0.25f * s, (r[1][2] + r[2][1]) / s};
    }
    else
    {
        const float s = std::sqrt(1.0f - r[0][0] - r[1][1] + r[2][2]) * 2;
        q = {(r[1][0] - r[0][1]) / s, (r[0][2] + r[2][0]) / s, (r[1][2] + r[2][1]) / s, 0.25f * s};
    }
    const float n = std::sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
    return n > 1e-8f ? Q{q.w / n, q.x / n, q.y / n, q.z / n} : Q{1, 0, 0, 0};
}

// the 3x3 of a matrix, columns normalised (aside, up, direction)
void Rot(const Matrix4& m, float r[3][3])
{
    const Vector3 c[3] = {m.DirectionAside(), m.DirectionUp(), m.Direction()};
    for (int j = 0; j < 3; j++)
    {
        const float len = c[j].Size();
        for (int i = 0; i < 3; i++)
            r[i][j] = len > 1e-6f ? c[j][i] / len : (i == j ? 1.0f : 0.0f);
    }
}

constexpr float kDeg = 180.0f / 3.14159265f;

struct Prev
{
    Q rel{1, 0, 0, 0};
    double t = -1;
};
std::map<std::pair<const void*, std::string>, Prev> s_prev;
std::map<std::tuple<const void*, std::string, std::string>, double> s_lastWarn;

void Warn(Man* m, const std::string& bone, const char* kind, float deg)
{
    const double now = Glob.time.toFloat();
    double& last = s_lastWarn[std::make_tuple((const void*)m, bone, std::string(kind))];
    // (bug hunt 26 Nov: mission time starts again on a restart / new mission - a "last" ahead of now silenced the
    // warning until the clock caught up)
    if (last > 0 && now >= last && now - last < 1.0)
        return;
    last = now;
    Ev e("skel_warn");
    e.Obj("unit", m).Str("bone", bone.c_str()).Str("kind", kind).Num("deg", deg).Str("move", m->DiagMoveName().c_str());
}
} // namespace

namespace Internal
{
bool LiveSkeletonOn()
{
    return s_live;
}
bool LiveSkeletonLabels()
{
    return s_labels;
}

void LiveSkeleton(Man* m, std::vector<SkelSeg>& out)
{
    out.clear();
    LODShape* sh = m ? m->GetShape() : nullptr;
    Shape* lod0 = sh && sh->NLevels() ? sh->Level(0) : nullptr;
    const Skeleton* sk = m ? m->Type()->MotionType::GetSkeleton() : nullptr;
    if (!lod0 || !sk)
        return;
    // (26 Nov 2026 crash, CBM_Baker: OrigPos reads the bind positions saved by the CPU skinning path; a model skinned
    // on the GPU had none saved yet - JointVertex read past an empty array. Save them first, as AnimationRT::Point does.)
    lod0->SaveOriginalPos();
    if (!lod0->OriginalPosValid())
        return;
    MATRIX_4_ARRAY(mats, 128);
    m->DiagPoseMatrices(0, mats); // Open Poseidon's drawn pose (Open Malprave: PrepareAnimMatrices)
    auto boneIndex = [&](const std::string& n) -> int
    {
        for (int i = 0; i < sk->NBones(); i++)
            if (_stricmp((const char*)sk->GetBone(i), n.c_str()) == 0)
                return i;
        return -1;
    };
    const std::vector<Pair>& links = LinksOf(m);
    std::unordered_map<std::string, std::string> parentOf;
    for (const Pair& l : links)
        parentOf[l.first] = l.second;
    const double now = Glob.time.toFloat();
    for (const Pair& l : links)
    {
        const int vc = JointVertex(lod0, l.first), vp = JointVertex(lod0, l.second);
        // (bug hunt 26 Nov: the caches are keyed by the Shape's address - a shape unloaded and another made at the same
        // address would hand back indices of the old one; never index past this shape's points)
        const int np = lod0->NPos(); // (vertices: what named selections and OrigPos index)
        if (vc < 0 || vp < 0 || vc >= np || vp >= np)
            continue;
        SkelSeg s;
        s.bone = l.first;
        s.a = m->PositionModelToWorld(m->AnimatePoint(0, vp));
        s.b = m->PositionModelToWorld(m->AnimatePoint(0, vc));
        // bend at the parent joint: the parent's own bone against this one
        auto gp = parentOf.find(l.second);
        if (gp != parentOf.end())
        {
            const int vg = JointVertex(lod0, gp->second);
            if (vg >= 0 && vg < np)
            {
                const Vector3 g = m->PositionModelToWorld(m->AnimatePoint(0, vg));
                Vector3 u = s.a - g, v = s.b - s.a;
                // the same angle in the bind pose: a joint already folded there (a shoulder under a clavicle) is no fold
                const Vector3 ub = lod0->OrigPos(vp) - lod0->OrigPos(vg), vb = lod0->OrigPos(vc) - lod0->OrigPos(vp);
                if (u.SquareSize() > 1e-6f && v.SquareSize() > 1e-6f && ub.SquareSize() > 1e-8f && vb.SquareSize() > 1e-8f)
                {
                    const float c = std::clamp(u.Normalized().DotProduct(v.Normalized()), -1.0f, 1.0f);
                    s.bend = std::acos(c) * kDeg;
                    s.bindBend = std::acos(std::clamp(ub.Normalized().DotProduct(vb.Normalized()), -1.0f, 1.0f)) * kDeg;
                    s.hasBend = true;
                }
            }
        }
        // twist of this bone against its parent, about the parent -> child line of the bind pose
        const int ic = boneIndex(l.first), ip = boneIndex(l.second);
        if (ic >= 0 && ip >= 0 && ic < mats.Size() && ip < mats.Size())
        {
            float rc[3][3], rp[3][3], rr[3][3];
            Rot(mats[ic], rc);
            Rot(mats[ip], rp);
            for (int i = 0; i < 3; i++)
                for (int j = 0; j < 3; j++)
                {
                    float a = 0;
                    for (int k = 0; k < 3; k++)
                        a += rp[k][i] * rc[k][j]; // rp^T x rc
                    rr[i][j] = a;
                }
            const Q q = QuatOf(rr);
            Vector3 axis = lod0->OrigPos(vc) - lod0->OrigPos(vp);
            if (axis.SquareSize() > 1e-8f)
            {
                axis.Normalize();
                const float along = q.x * axis.X() + q.y * axis.Y() + q.z * axis.Z();
                float tw = 2.0f * std::atan2(along, q.w) * kDeg;
                if (tw > 180)
                    tw -= 360;
                if (tw < -180)
                    tw += 360;
                s.twist = tw;
                s.hasTwist = true;
            }
            // a snap: the joint turning against its parent over 75 deg since the frame before (within 0.1 s)
            Prev& pv = s_prev[std::make_pair((const void*)m, l.first)];
            if (pv.t >= 0 && now - pv.t > 0 && now - pv.t < 0.1)
            {
                const float d = std::fabs(pv.rel.w * q.w + pv.rel.x * q.x + pv.rel.y * q.y + pv.rel.z * q.z);
                const float step = 2.0f * std::acos(std::min(1.0f, d)) * kDeg;
                if (step > 75.0f)
                    Warn(m, l.first, "snap", step);
            }
            pv.rel = q;
            pv.t = now;
        }
        // detach: the seam's two sides pulled apart over 6 cm (and a third of the bone) more than in the bind pose
        const Seam sm = SeamOf(lod0, l.first, l.second);
        const float bindLen = (lod0->OrigPos(vc) - lod0->OrigPos(vp)).Size();
        if (sm.vc >= 0 && sm.vc < np && sm.vp >= 0 && sm.vp < np && sm.gap < 0.024f) // (26 Nov: a REAL seam starts within ~2 cm - the Amnesia Grunt's 1.3-2.2 cm; pairs 2.6-6 cm apart are separate mesh pieces - the Chaos Bleeds Bat's knee spikes opened 45 cm in the GAME's own pose too)
        {
            const Vector3 pc = m->AnimatePoint(0, sm.vc), pp = m->AnimatePoint(0, sm.vp);
            const float open = pc.Distance(pp) - sm.gap;
            if (open > 0.06f && open > bindLen * 0.33f)
            {
                s.detach = open;
                Warn(m, l.first, "detach", open * 100.0f); // cm
            }
        }
        // scale: the bone's own matrix grown or shrunk over 10% on any axis (limbs shrinking in a blend, a bad key).
        // (Joint-vertex distances are no measure of this: those vertices sit mid-limb and move with the skin blend.)
        if (ic >= 0 && ic < mats.Size())
        {
            const Vector3 ax[3] = {mats[ic].DirectionAside(), mats[ic].DirectionUp(), mats[ic].Direction()};
            float worst = 0;
            for (const Vector3& v : ax)
            {
                const float d = v.Size() - 1.0f;
                if (std::fabs(d) > std::fabs(worst))
                    worst = d;
            }
            if (std::fabs(worst) > 0.10f)
                Warn(m, l.first, "scale", worst * 100.0f); // percent
        }
        if (s.hasTwist && std::fabs(s.twist) > 100.0f)
            Warn(m, l.first, "twist", s.twist);
        if (s.hasBend && s.bend > 165.0f && s.bend - s.bindBend > 70.0f)
            Warn(m, l.first, "fold", s.bend);
        out.push_back(s);
    }
}
} // namespace Internal

namespace
{
std::string LiveCmd(cJSON* root)
{
    cJSON* on = cJSON_GetObjectItem(root, "on");
    cJSON* labels = cJSON_GetObjectItem(root, "labels");
    s_live = on ? cJSON_IsTrue(on) : true;
    // (bug hunt 26 Nov) a fresh start: the per-unit frame-before and warning clocks are keyed by the Man's address -
    // a unit deleted and another made at that address would get one false "snap" against the old one's pose
    s_prev.clear();
    s_lastWarn.clear();
    if (labels)
        s_labels = cJSON_IsTrue(labels);
    return std::string("{\"live\":") + (s_live ? "true" : "false") + ",\"ok\":true}\n";
}
} // namespace

void RegisterHarnessSkeleton(HarnessServer& hs)
{
    hs.RegisterCommand({"diag_skeleton_live",
                        "OpDiag: every watched man drawn as a skeleton every frame - bones coloured by twist, joints "
                        "labelled with bend / twist degrees; skel_warn events twist > 100, fold > 165 (70 past bind), "
                        "snap > 75 a frame, detach (seam open > 6 cm), scale (bone matrix off > 10 %)",
                        {{"on", "bool", false}, {"labels", "bool", false}}},
                       [](const std::string&, cJSON* root) -> std::string { return LiveCmd(root); });
}

} // namespace Poseidon::Dev::OpDiag

#endif // POSEIDON_DIAG
