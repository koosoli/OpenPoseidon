#include <Poseidon/Core/Application.hpp>
#include <Poseidon/World/Simulation/Animation/RtAnimation.hpp>
#include <Poseidon/Dev/Diag/OpDiag.hpp> // OpDiag hooks (from Open Malprave), empty unless POSEIDON_DIAG
#include <chrono>
#include <Poseidon/World/Simulation/Animation/CorpsePose.hpp>
#include <Poseidon/Graphics/Core/Engine.hpp>
#include <Poseidon/World/Entities/Infantry/Head.hpp>
#include <Poseidon/Asset/Formats/RTM/RTMReader.hpp>
#include <Poseidon/IO/ParamFileExt.hpp>
#include <Poseidon/IO/Streams/QBStream.hpp>
#include <Poseidon/Foundation/Types/ScopeLock.hpp>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <Poseidon/Foundation/Containers/BankArray.hpp>
#include <Poseidon/Foundation/Framework/AppFrame.hpp>
#include <Poseidon/Foundation/Framework/DebugLog.hpp>
#include <Poseidon/Foundation/Math/MathDefs.hpp>
#include <Poseidon/Foundation/Memory/FastAlloc.hpp>
#include <Poseidon/Foundation/platform.hpp>

namespace Poseidon
{
} // namespace Poseidon
#include <Poseidon/Foundation/Math/Math3DP.hpp>
namespace Poseidon
{
using Poseidon::NamedSelection;
} // namespace Poseidon
namespace Poseidon::Foundation
{
template class Ref<AnimationRT>;
} // namespace Poseidon::Foundation
namespace Poseidon
{
void AnimationRTWeight::Normalize()
{
    int n = Size();
    if (n == 0)
    {
        return;
    }
    else if (n == 1)
    {
        Set(0).SetWeight(1);
    }
    else
    {
        float sum = 0;
        for (int i = 0; i < n; i++)
        {
            sum += Get(i).GetWeight();
        }
        if (sum > 0)
        {
            float invSum = 1 / sum;
            float rest = 1.001;
            for (int i = 1; i < n; i++)
            {
                AnimationRTPair& pair = Set(i);
                float w = pair.GetWeight() * invSum;
                pair.SetWeight(w);
                w = pair.GetWeight(); // SetWeight quantizes; re-read to accumulate exact residual
                rest -= w;
            }
            AnimationRTPair& pair = Set(0);
            pair.SetWeight(rest);

            // verify normalization

            float sum = 0;
            for (int i = 0; i < n; i++)
            {
                sum += Get(i).GetWeight();
            }
            PoseidonAssert(sum >= 0.999);
        }
        else
        {
            Fail("Sum zero");
        }
    }
}

AnimationRTWeights::~AnimationRTWeights() = default;

AnimationRTWeights::AnimationRTWeights() : _needNormalize(false), _isSimple(false) {}

void AnimationRTWeights::Init(Shape* shape)
{
    _data.Realloc(shape->NPos());
    _data.Resize(shape->NPos());
}

Skeleton::Skeleton() = default;

Skeleton::Skeleton(RStringB name)
{
    _name = name;
}

int Skeleton::FindBone(RStringB name) const
{
    for (int i = 0; i < _matrixNames.Size(); i++)
    {
        if (name == _matrixNames[i])
        {
            return i;
        }
    }
    return -1;
}

int Skeleton::NewBone(RStringB name)
{
    for (int i = 0; i < _matrixNames.Size(); i++)
    {
        if (name == _matrixNames[i])
        {
            return i;
        }
    }
    return _matrixNames.Add(name);
}

void AnimationRTWeights::AddSelection(Shape* shape, int selIndex, int matrixIndex)
{
    if (_selections.Find(selIndex) >= 0)
    {
        return;
    }
    const NamedSelection& sel = shape->NamedSel(selIndex);
    for (int si = 0; si < sel.Size(); si++)
    {
        int index = sel[si];
        AnimationRTWeight& entry = _data[index];
        float selW = sel.Weight(si) * (1.0f / 255);
        AnimationRTPair pair(matrixIndex, selW);
        int w = entry.Add(pair);
        if (w < 0)
        {
            // try to find bone with less influence than this one
            float minIW = selW;
            int minI = -1;
            for (int i = 0; i < entry.Size(); i++)
            {
                float iw = entry[i].GetWeight();
                if (minIW > iw)
                {
                    minIW = iw, minI = i;
                }
            }
            if (minI > 0)
            {
                entry[minI] = pair;
            }
        }
    }
    _selections.Add(selIndex);
    _needNormalize = true;
}

void AnimationRTWeights::SetSoleSelection(Shape* shape, int selIndex, int matrixIndex)
{
    if (selIndex < 0 || selIndex >= shape->NNamedSel())
    {
        return;
    }
    const NamedSelection& sel = shape->NamedSel(selIndex);
    for (int si = 0; si < sel.Size(); si++)
    {
        const int index = sel[si];
        if (index < 0 || index >= _data.Size())
        {
            continue;
        }
        AnimationRTWeight& entry = _data[index];
        entry.Clear();
        entry.Add(AnimationRTPair(matrixIndex, 1.0f));
    }
    _isSimple = true;
}

int AnimationRTWeights::ReplaceSelection(Shape* shape, int selIndex, int matrixIndex, int faceLo, int faceHi)
{
    if (selIndex < 0)
    {
        return -1;
    }
    const NamedSelection& sel = shape->NamedSel(selIndex);
    if (sel.Size() <= 0)
    {
        return -1;
    }
    // Tally the parent bone before overwriting it. A face selection sits inside the head,
    // so in practice every vertex agrees; the tally is here so that a rig which does NOT
    // agree is detected (the caller refuses it) instead of silently tearing the face off
    // whichever bone lost the vote.
    // Vertices already claimed by an EARLIER face group (dominant bone inside [faceLo,faceHi))
    // are left alone rather than stolen: the OFP face selections overlap (a lower-lip vertex
    // is often a mouth-corner vertex too), and dropping a whole group because it shares a few
    // vertices would cost more motion than the shared vertices following the first group does.
    int bestSel = -1;
    int agree = 0;
    int disagree = 0;
    for (int si = 0; si < sel.Size(); si++)
    {
        const AnimationRTWeight& entry = _data[sel[si]];
        if (entry.Size() <= 0)
        {
            disagree++;
            continue;
        }
        int dom = entry[0].GetSel();
        float domW = entry[0].GetWeight();
        for (int i = 1; i < entry.Size(); i++)
        {
            if (entry[i].GetWeight() > domW)
            {
                domW = entry[i].GetWeight(), dom = entry[i].GetSel();
            }
        }
        if (dom >= faceLo && dom < faceHi)
        {
            continue; // already owned by an earlier face group
        }
        if (bestSel < 0)
        {
            bestSel = dom, agree = 1;
        }
        else if (dom == bestSel)
        {
            agree++;
        }
        else
        {
            disagree++;
        }
    }
    if (bestSel < 0 || disagree > 0 || agree <= 0)
    {
        return -1;
    }

    int moved = 0;
    for (int si = 0; si < sel.Size(); si++)
    {
        AnimationRTWeight& entry = _data[sel[si]];
        if (entry.Size() > 0)
        {
            int dom = entry[0].GetSel();
            float domW = entry[0].GetWeight();
            for (int i = 1; i < entry.Size(); i++)
            {
                if (entry[i].GetWeight() > domW)
                {
                    domW = entry[i].GetWeight(), dom = entry[i].GetSel();
                }
            }
            if (dom >= faceLo && dom < faceHi)
            {
                continue;
            }
        }
        if (entry.Size() <= 1)
        {
            entry.Clear();
            entry.Add(AnimationRTPair(matrixIndex, 1.0f));
        }
        else
        {
            // A blended vertex (an add-on creature's lip bound to both the torso and the neck,
            // L.O.M.D.E's Annihilator) keeps its other bones: only the parent's share moves
            // onto the face bone. Collapsing it onto the parent alone tore the jaw off the
            // neck as soon as the creature's own animation turned the neck.
            AnimationRTWeight kept = entry;
            entry.Clear();
            for (int i = 0; i < kept.Size(); i++)
            {
                const int b = kept[i].GetSel();
                entry.Add(AnimationRTPair(b == bestSel ? matrixIndex : b, kept[i].GetWeight()));
            }
        }
        moved++;
    }
    if (moved <= 0)
    {
        return -1;
    }
    _needNormalize = true;
    return bestSel;
}

void AnimationRTWeights::Normalize()
{
    if (!_needNormalize)
    {
        return;
    }
    _isSimple = true;
    for (int i = 0; i < _data.Size(); i++)
    {
        _data[i].Normalize();
        if (_data[i].Size() != 1)
        {
            _isSimple = false;
        }
    }
    _data.Compact();
    _needNormalize = false;
}

static void ClearFaceParents(signed char (&parents)[MAX_LOD_LEVELS][NFaceGroups])
{
    for (int l = 0; l < MAX_LOD_LEVELS; l++)
    {
        for (int g = 0; g < NFaceGroups; g++)
        {
            parents[l][g] = -1;
        }
    }
}

WeightInfo::WeightInfo()
{
    ClearFaceParents(_faceParent);
}

WeightInfo::WeightInfo(const WeightInfoName& name)
{
    _name = name;
    ClearFaceParents(_faceParent);
}

AnimationRTPhase::AnimationRTPhase() = default;

AnimationRTPhase::~AnimationRTPhase() = default;

void AnimationRTPhase::SerializeBin(SerializeBinStream& f) {}

float AnimationRTPhase::Load(QIStream& in, Skeleton* skelet, int nSel, bool reversed)
{
    PoseidonAssert(_matrix.Size() >= nSel);
    PoseidonAssert(_matrix.Size() <= skelet->NBones());
    // Set identity for all; not every bone is keyed in each phase
    for (int i = 0; i < _matrix.Size(); i++)
    {
        _matrix[i] = MIdentity;
    }
    float time = 0;
    in.read((char*)&time, sizeof(time));
    if (in.fail())
    {
        // cannol load - skip and return
        RptF("Broken animation file");
        return 0;
    }
    for (int i = 0; i < nSel; i++)
    {
        char name[33] = {}; // 32 wire bytes + guaranteed NUL for the strlwr / FindBone C-string use
        Matrix4P transformP;
        Matrix4 transform;
        in.read(name, 32);
        strlwr(name);
        int index = skelet->FindBone(name);

        in.read((char*)&transformP, sizeof(transformP));
        transform = ConvertToM(transformP);
        if (reversed)
        {
            // const static Matrix4P swapMatrix(MRotationY,H_PI);
            const static Matrix4 swapMatrix(MScale, -1, 1, -1);
            transform = swapMatrix * transform * swapMatrix;
        }
        if (index < 0 || index >= _matrix.Size())
        {
            RptF("Bad bone %s", name);
        }
        else
        {
            _matrix[index] = transform;
        }
    }
    return time;
}

float AnimationRTPhase::LoadFromRTM(const Poseidon::Asset::Formats::RTMPhase& phase, const int* boneMap, int nSel,
                                    bool reversed)
{
    for (int i = 0; i < _matrix.Size(); i++)
        _matrix[i] = MIdentity;
    for (int i = 0; i < nSel; i++)
    {
        int index = boneMap[i];
        if (index < 0 || index >= _matrix.Size())
            continue;
        static_assert(sizeof(Matrix4) == sizeof(float) * 12, "Matrix4 must be 12 floats");
        std::memcpy(&_matrix[index], phase.transforms[i].m, sizeof(Matrix4));
        if (reversed)
        {
            const static Matrix4 swapMatrix(MScale, -1, 1, -1);
            _matrix[index] = swapMatrix * _matrix[index] * swapMatrix;
        }
    }
    return phase.time;
}

DEFINE_FAST_ALLOCATOR(AnimationRT)

AnimationRT::AnimationRT()
{
    _loadCount = 0;
    _preloadCount = 0;
    _nPhases = 0;
}

AnimationRT::AnimationRT(const AnimationRTName& name, bool reversed)
{
    _loadCount = 0;
    _preloadCount = 0;
    _name = name;
    _nPhases = 0;
    Load(name.skeleton, name.name, reversed);
}

void AnimationRT::SerializeBin(SerializeBinStream& f) {}

// RAII wrapper that drives AddLoadCount/ReleaseLoadCount on the held animation,
// ensuring the phase data stays loaded for the lifetime of the object.
class RefLoadAnimationRT : public Ref<AnimationRT>
{
    typedef Ref<AnimationRT> base;

  public:
    RefLoadAnimationRT(AnimationRT* source) : base(source)
    {
        if (source)
            source->AddLoadCount();
    }
    RefLoadAnimationRT(const Ref<AnimationRT>& source) : base(source)
    {
        if (source.NotNull())
            source->AddLoadCount();
    }

    void operator=(AnimationRT* source)
    {
        if (GetRef())
            GetRef()->ReleaseLoadCount();
        base::operator=(source);
        if (source)
            source->AddLoadCount();
    }
    void operator=(const Ref<AnimationRT>& source)
    {
        if (GetRef())
            GetRef()->ReleaseLoadCount();
        base::operator=(source);
        if (source)
            source->AddLoadCount();
    }

    ~RefLoadAnimationRT()
    {
        if (GetRef())
            GetRef()->ReleaseLoadCount();
    }
};

} // namespace Poseidon
#include <Poseidon/Foundation/Memory/MemFreeReq.hpp>
namespace Poseidon
{

class AnimationRTCache : public Foundation::MemoryFreeOnDemandHelper
{
    CLList<AnimationRT> _loaded;
    int _count;
    int _countMatrices;

  public:
    AnimationRTCache();
    ~AnimationRTCache() override;

    void Load(AnimationRT* anim);
    void Delete(AnimationRT* anim);

    size_t FreeOneItem() override;
    float Priority() override;

    const char* DomainName() const override { return "Animation.RTCache"; }
    size_t HeldBytes() const override { return (size_t)_countMatrices * sizeof(Matrix4); }
    size_t BudgetBytes() const override;
    size_t HeldItems() const override { return (size_t)_count; }
};

size_t AnimationRTCache::FreeOneItem()
{
    AnimationRT* item = _loaded.Last();
    if (!item)
    {
        return 0;
    }
    int nMatrices = item->GetKeyframeCount() * item->GetSkeleton()->NBones();
    Delete(item);
    return nMatrices * sizeof(Matrix4);
}

float AnimationRTCache::Priority()
{
    const int AnimationRTCacheItemSize = 100 * 1024;
    const float AnimationRTCacheItemTime = 10000;

    return AnimationRTCacheItemTime / AnimationRTCacheItemSize;
}

const int MaxAnimationRTItemCount = 4 * 1024;
// Bone matrices kept decoded (64 bytes each). OFP's 32000 (2 MB) held its 20-bone moves
// many times over, but an Arma 2 move is keyframes x 132 bones (~4000 matrices for 30
// keys): about eight of them fit. With more moves in use than that (C0's 59 soldiers on
// the LHD after ~10 s), every pose -- each collision test poses both men -- evicted one
// move and decoded another from its archive again: ~13 ms per man per tick. 1M matrices
// (64 MB) holds a mission's working set; FreeOnDemand still reclaims it under pressure.
// POSEIDON_ANIM_CACHE_MATRICES=<n> sets another limit (32000 = the old one, for comparison).
static int AnimationRTMatrixLimit()
{
    static const int limit = [] {
        const char* e = std::getenv("POSEIDON_ANIM_CACHE_MATRICES");
        const long v = e ? std::strtol(e, nullptr, 10) : 0;
        return v > 0 ? static_cast<int>(v) : 1000000;
    }();
    return limit;
}

size_t AnimationRTCache::BudgetBytes() const
{
    return (size_t)AnimationRTMatrixLimit() * sizeof(Matrix4);
}

AnimationRTCache::AnimationRTCache()
{
    _count = 0;
    _countMatrices = 0;
    // Exposes the cache to the process memory budget and FreeOnDemand eviction.
    // The cache already self-caps at MaxAnimationRT*; this allows external pressure
    // to reclaim animation matrices without the hard cap being the only safety valve.
    RegisterMemoryFreeOnDemand(this);
}
AnimationRTCache::~AnimationRTCache()
{
    PoseidonAssert(_count == _loaded.Size());
}

void AnimationRTCache::Delete(AnimationRT* anim)
{
    PoseidonAssert(anim->IsInList());
    _countMatrices -= anim->GetKeyframeCount() * anim->GetSkeleton()->NBones();
    _count--;
#if _DEBUG
    if (_count == 0)
    {
        PoseidonAssert(_countMatrices == 0);
    }
#endif
    anim->ReleaseLoadCount();
    _loaded.Delete(anim);
}

void AnimationRTCache::Load(AnimationRT* anim)
{
    if (anim->IsInList())
    {
        RefLoadAnimationRT tempRef = anim;
        _loaded.Delete(anim);
        _loaded.Insert(anim);
    }
    else
    {
        if (_count > MaxAnimationRTItemCount || _countMatrices > AnimationRTMatrixLimit())
        {
            if (_loaded.Last())
            {
                Delete(_loaded.Last());
            }
        }

        anim->AddLoadCount();

        // a cache too small for the moves in use reloads them over and over: say so
        static long long loads = 0;
        if (++loads % 2000 == 0)
            LOG_INFO(Core, "Animation cache: {} loads so far ({} held, {} matrices of {})", loads, _count,
                     _countMatrices, AnimationRTMatrixLimit());

        _loaded.Insert(anim);

        _countMatrices += anim->GetKeyframeCount() * anim->GetSkeleton()->NBones();
        _count++;
        PoseidonAssert(_count == _loaded.Size());
    }
}

static AnimationRTCache GAnimationRTCache;

// The skinned rig a move set's binarised moves pose (its skeletonName: the man's
// OFP2_ManSkeleton, an animal's CowSkeleton, ...), when the model's loader registered it;
// its rest height read once from the set's standing move (its first action map's Stop).
static const Poseidon::Asset::Formats::BmtrRig* BinarisedRig(const Skeleton* skelet)
{
    using namespace Poseidon::Asset::Formats;
    if (!skelet)
        return nullptr;
    const ParamEntry* moves = Pars.FindEntry(skelet->GetName());
    const ParamEntry* sn = moves && moves->IsClass() ? moves->FindEntry("skeletonName") : nullptr;
    if (!sn || sn->IsClass() || sn->IsArray())
        return nullptr;
    std::string key = (const char*)(RStringB)*sn;
    for (char& ch : key)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    auto it = BmtrRigs().find(key);
    if (it == BmtrRigs().end() || it->second.parents.empty())
        return nullptr;
    BmtrRig& rig = it->second;
    if (rig.rootRestHeight < 0)
    {
        rig.rootRestHeight = 0.0f;
        std::string file;
        const ParamEntry* maps = moves->FindEntry("primaryActionMaps");
        const ParamEntry* actions = moves->FindEntry("Actions");
        const ParamEntry* states = moves->FindEntry("States");
        if (maps && maps->IsArray() && maps->GetSize() > 0 && actions && states)
        {
            const ParamEntry* map = actions->FindEntry(RStringB((*maps)[0].GetValue()));
            const ParamEntry* stop = map ? map->FindEntry("Stop") : nullptr;
            const ParamEntry* state =
                stop && !stop->IsClass() && !stop->IsArray() ? states->FindEntry((RStringB)*stop) : nullptr;
            const ParamEntry* f = state && state->IsClass() ? state->FindEntry("file") : nullptr;
            if (f && !f->IsClass() && !f->IsArray())
                file = (const char*)(RStringB)*f;
        }
        if (!file.empty())
        {
            QIFStreamB in;
            in.AutoOpen(GetAnimationName(RString(file.c_str())));
            std::vector<uint8_t> bytes;
            while (!in.fail() && in.rest() > 0)
            {
                const int c = in.get();
                if (in.eof() || in.fail() || c < 0)
                    break;
                bytes.push_back(static_cast<uint8_t>(c));
            }
            float h = 0.0f;
            if (BmtrRootHeightAtStart(bytes.data(), bytes.size(), rig, h) && h > 0.0f && h < 5.0f)
                rig.rootRestHeight = h;
        }
        LOG_INFO(Physics, "Binarised rig {}: root rest height {:.3f} m (from {})", key, rig.rootRestHeight,
                 file.empty() ? std::string("nothing") : file);
    }
    return &rig;
}

// An Arma 2 binarised animation (BMTR) in `in`, converted to plain RTM bytes in `out`.
// False (stream rewound) for anything else.
static bool BinarisedToRtm(QIStream& in, std::string& out, const Skeleton* skelet = nullptr)
{
    const int start = in.tellg();
    char magic[4] = {};
    in.read(magic, 4);
    const bool binarised = !in.fail() && std::memcmp(magic, "BMTR", 4) == 0;
    in.seekg(start, QIOS::beg);
    if (!binarised)
        return false;
    std::vector<uint8_t> bytes;
    bytes.reserve(static_cast<size_t>(std::max(0, in.rest())));
    while (true)
    {
        const int c = in.get();
        if (in.eof() || in.fail() || c < 0)
            break;
        bytes.push_back(static_cast<uint8_t>(c));
    }
    if (!Poseidon::Asset::Formats::ConvertBMTRToRTM(bytes.data(), bytes.size(), out, BinarisedRig(skelet)))
    {
        LOG_ERROR(Physics, "Binarised animation could not be read ({} bytes)", bytes.size());
        out.clear();
        return false;
    }
    return true;
}

void AnimationRT::FullLoad(Skeleton* skelet, const char* file)
{
    QIFStreamB in;
    in.AutoOpen(file);
    if (in.fail() || in.rest() <= 0)
    {
        LOG_ERROR(Physics, "Animation {} not found or empty", file);
        return;
    }

    Poseidon::Asset::Formats::RTMAnimation rtm;
    std::string bmtr; // Arma 2 binarised animation, converted (RTMReader.hpp)
    QIStream converted;
    QIStream* source = &in;
    if (BinarisedToRtm(in, bmtr, skelet))
    {
        converted.init(bmtr.data(), static_cast<int>(bmtr.size()));
        source = &converted;
    }
    if (!Poseidon::Asset::Formats::readRTM(*source, rtm))
    {
        ErrorMessage("Bad animation file format in file '%s'.", file);
        return;
    }
    int nSel = rtm.boneCount();
    PoseidonAssert(_nPhases == rtm.phaseCount());
    PoseidonAssert(_selections.Size() == nSel);
    PoseidonAssert(_nPhases >= 1);

    _phases.Resize(_nPhases);
    _phaseTimes.Resize(_nPhases);
    std::vector<int> boneMap(nSel);
    int bonesUsed = 0;
    for (int i = 0; i < nSel; i++)
    {
        int bone = skelet->FindBone(_selections[i]);
        boneMap[i] = bone;
        if (bonesUsed < bone + 1)
            bonesUsed = bone + 1;
    }
    for (int i = 0; i < _nPhases; i++)
    {
        _phases[i]._matrix.Realloc(bonesUsed);
        _phases[i]._matrix.Resize(bonesUsed);
        _phaseTimes[i] = _phases[i].LoadFromRTM(rtm.phases[i], boneMap.data(), nSel, _reversed);
    }
    RemoveLoopFrame();
}

AnimationRT::~AnimationRT()
{
    if (IsInList())
    {
        GAnimationRTCache.Delete(this);
    }
}

void AnimationRT::FullRelease()
{
    _phases.Clear();
}

const int PersistantLimit = 3;

void AnimationRT::AddPreloadCount()
{
    // Short animations are pinned in memory; preload tracking has no effect on them
    if (_nPhases <= PersistantLimit)
    {
        return;
    }
    _preloadCount++;
    AddLoadCount();
}
void AnimationRT::ReleasePreloadCount()
{
    if (_nPhases <= PersistantLimit)
    {
        return;
    }
    _preloadCount--;
    ReleaseLoadCount();
}

void AnimationRT::Load(QIStream& in, Skeleton* skelet, const char* name, bool reversed)
{
    _loadCount = 0;
    _looped = true;
    _reversed = reversed;
    _step = VZero;
    _phases.Clear();

    Poseidon::Asset::Formats::RTMAnimation rtm;
    bool preload = false;

    if (!Poseidon::Asset::Formats::readRTMHeader(in, rtm))
    {
        _nPhases = 0;
        ErrorMessage("Bad animation file format in file '%s'.", name);
        return;
    }

    int nSel = rtm.boneCount();
    int nAnim = rtm.phaseCount();
    _step = Vector3(rtm.stepX, rtm.stepY, rtm.stepZ);
    _nPhases = nAnim;

    for (int i = 0; i < nSel; i++)
    {
        _selections.Add(rtm.boneNames[i].c_str());
        skelet->NewBone(rtm.boneNames[i].c_str());
    }

    preload = (_preloadCount > 0 || nAnim <= PersistantLimit);

    if (preload)
    {
        if (!Poseidon::Asset::Formats::readRTMPhases(in, rtm))
        {
            _nPhases = 0;
            ErrorMessage("Broken animation phases in file '%s'.", name);
            return;
        }
        _phases.Realloc(nAnim);
        _phases.Resize(nAnim);
        _phaseTimes.Realloc(nAnim);
        _phaseTimes.Resize(nAnim);
        std::vector<int> boneMap(nSel);
        int bonesUsed = 0;
        for (int i = 0; i < nSel; i++)
        {
            int bone = skelet->FindBone(_selections[i]);
            boneMap[i] = bone;
            if (bonesUsed < bone + 1)
                bonesUsed = bone + 1;
        }
        for (int i = 0; i < nAnim; i++)
        {
            _phases[i]._matrix.Realloc(bonesUsed);
            _phases[i]._matrix.Resize(bonesUsed);
            _phaseTimes[i] = _phases[i].LoadFromRTM(rtm.phases[i], boneMap.data(), nSel, reversed);
        }
        _loadCount = 1;
        if (_preloadCount == 0)
            _preloadCount++;
    }
    else
    {
        // Lazy load: allocate slots only; phases filled by FullLoad() on first access
        _phases.Realloc(nAnim);
        _phaseTimes.Realloc(nAnim);
    }
}

void AnimationRT::AddLoadCount()
{
    if (_loadCount++ != 0)
    {
        return;
    }
    FullLoad(_name.skeleton, _name.name);
}
void AnimationRT::ReleaseLoadCount()
{
    if (--_loadCount != 0)
    {
        return;
    }
    FullRelease();
}

void AnimationRT::Load(Skeleton* skelet, const char* file, bool reversed)
{
#if POSEIDON_DIAG
    const auto diagT0 = std::chrono::steady_clock::now(); // OpDiag: the open reads the file too
#endif
    QIFStreamB in;
    in.AutoOpen(file);
    if (in.fail() || in.rest() <= 0)
    {
        LOG_ERROR(Physics, "Animation {} not found or empty", file);
#if POSEIDON_DIAG
        Dev::OpDiag::OnAnimLoad(file, false, 0, 0, VZero);
#endif
        // Synthesize a single identity keyframe so callers have a valid animation
        _phases.Realloc(1);
        _phases.Resize(1);
        _phaseTimes.Realloc(1);
        _phaseTimes.Resize(1);

        AnimationRTPhase& phase = _phases[0];
        phase._matrix.Realloc(skelet->NBones());
        phase._matrix.Resize(skelet->NBones());
        for (int i = 0; i < skelet->NBones(); i++)
        {
            phase._matrix[i] = MIdentity;
        }
        _phaseTimes[0] = 0;
        _step = VZero;
        _looped = true;
        _nPhases = 1;
        _loadCount = 0;

        return;
    }
    std::string bmtr; // Arma 2 binarised animation, converted (RTMReader.hpp)
    if (BinarisedToRtm(in, bmtr, skelet))
    {
        QIStream converted;
        converted.init(bmtr.data(), static_cast<int>(bmtr.size()));
        Load(converted, skelet, file, reversed);
    }
    else
    {
        Load(in, skelet, file, reversed);
    }
#if POSEIDON_DIAG
    // OpDiag: every RTM read (anim_load) and its load time for the slow-frame load list
    Dev::OpDiag::NoteLoad("anim", file,
                          std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - diagT0).count());
    Dev::OpDiag::OnAnimLoad(file, true, _nPhases, _selections.Size(), _step);
#endif
}

void AnimationRT::CombineTransform(const WeightInfo& weights, LODShape* lShape, int level, Matrix4Array& matrices,
                                   Matrix4Par trans, const BlendAnimInfo* blend, int nBlend)
{
    PoseidonAssert(lShape->BoundingCenter().SquareSize() < 1e-10);
    for (int i = 0; i < nBlend; i++)
    {
        const BlendAnimInfo& info = blend[i];
        // convert to matrix index
        int mIndex = info.matrixIndex;
        if (mIndex < 0)
        {
            continue; // no corresponding selection found
        }

        Matrix4& mt = matrices[mIndex];
        float factor = info.factor;
        if (factor > 0.99)
        {
            mt = trans * mt;
        }
        else
        {
            mt = trans * mt * factor + mt * (1 - factor);
        }
    }
}

void AnimationRT::TransformPoint(Vector3& pos, const AnimationRTWeights& lWeights, Shape* shape, Matrix4Par trans,
                                 const BlendAnimInfo* blend, int nBlend, int index)
{
    // CRASH-20261022: a level whose weights were never built has an EMPTY table, and indexing it
    // read through a null array (owner crash in a mission intro: Soldier::Soldier ->
    // RecalcGunTransform -> GetWeaponCenter -> AnimatePoint -> TransformPoint). No weights =
    // nothing to move.
    if (index < 0 || index >= lWeights.Size())
    {
        return;
    }

    const AnimationRTWeight& wg = lWeights[index];
    if (wg.Size() <= 0)
    {
        return;
    }

    Vector3 sPos = pos;

    pos = VZero;
    for (int i = 0; i < wg.Size(); i++)
    {
        const AnimationRTPair& pair = wg[i];
        int matIndex = pair.GetSel(); // _sel stores matrix index, not selection index
        float ww = pair.GetWeight();
        int blendIndex = -1;
        for (int bi = 0; bi < nBlend; bi++)
        {
            if (matIndex == blend[bi].matrixIndex)
            {
                blendIndex = bi;
                break;
            }
        }
        if (blendIndex < 0)
        {
            pos += sPos * ww;
            continue;
        }

        float factor = blend[blendIndex].factor;
        Vector3 tPos = trans.FastTransform(sPos);
        pos += tPos * (factor * ww) + sPos * ((1 - factor) * ww);
    }
}

void AnimationRT::TransformMatrix(Matrix4& mat, const AnimationRTWeights& lWeights, Shape* shape, Matrix4Par trans,
                                  const BlendAnimInfo* blend, int nBlend, int index)
{
    // CRASH-20261022: a level whose weights were never built has an EMPTY table, and indexing it
    // read through a null array (owner crash in a mission intro: Soldier::Soldier ->
    // RecalcGunTransform -> GetWeaponCenter -> AnimatePoint -> TransformPoint). No weights =
    // nothing to move.
    if (index < 0 || index >= lWeights.Size())
    {
        return;
    }

    const AnimationRTWeight& wg = lWeights[index];
    if (wg.Size() <= 0)
    {
        return;
    }

    Fail("Function needs revision - see Transform Point");
}

void AnimationRT::RemoveLoopFrame()
{
    if (_looped && _loadCount > 0)
    {
        for (int i = 0; i < _phases.Size(); i++)
        {
            if (_phaseTimes[i] > 0.999 && i > 0)
            {
                _phases.Resize(i);
                _phaseTimes.Resize(i);
                break;
            }
        }
    }
}

void AnimationRT::SetLooped(bool looped)
{
    if (_looped == looped)
    {
        return;
    }
    _looped = looped;
    RemoveLoopFrame();
}

void Skeleton::Prepare(LODShape* lShape, WeightInfo& weights)
{
    for (int level = 0; level < lShape->NLevels(); level++)
    {
        Shape* shape = lShape->Level(level);
        if (!shape)
        {
            continue;
        }
        weights[level].Init(shape);
        for (int i = 0; i < NBones(); i++)
        {
            RStringB name = GetBone(i);
            int selIndex = shape->FindNamedSel(name);
            if (selIndex >= 0)
            {
                weights[level].AddSelection(shape, selIndex, i);
            }
        }
        // normalize loaded weighting information
        weights[level].Normalize();
    }
}

void AnimationRT::Prepare(LODShape* lShape, Skeleton* skelet, WeightInfo& weights, bool looped)
{
    skelet->Prepare(lShape, weights);
    SetLooped(looped);
}

void AnimationRT::IntroduceStep()
{
    DoAssert(_preloadCount);
    if (_phases.Size() <= 1)
    {
        return;
    }
    for (int i = 0; i < _phases.Size(); i++)
    {
        AnimationRTPhase& phase = _phases[i];
        Vector3 rStep = _step * -_phaseTimes[i];
        for (int m = 0; m < phase._matrix.Size(); m++)
        {
            Matrix4& matrix = phase._matrix[m];
            matrix.SetPosition(matrix.Position() + rStep);
        }
    }
    _step = VZero;
}

void AnimationRT::Find(int& nextIndex, int& prevIndex, float time) const
{
    DoAssert(_loadCount > 0);
    int nIndex;
    for (nIndex = 0; nIndex < _phases.Size(); nIndex++)
    {
        float pTime = _phaseTimes[nIndex];
        if (pTime > time)
        {
            break;
        }
    }
    int pIndex = nIndex - 1;
    if (pIndex < 0)
    {
        pIndex = _looped ? _phases.Size() - 1 : 0;
    }
    if (nIndex >= _phases.Size())
    {
        nIndex = _looped ? 0 : _phases.Size() - 1;
    }
    PoseidonAssert(pIndex >= 0);
    nextIndex = nIndex;
    prevIndex = pIndex;
}

Vector3 AnimationRT::ApplyMatricesPoint(const AnimationRTWeights& lWeights, LODShape* lShape, int level,
                                        const Matrix4Array& matrices, int pointIndex)
{
    Shape* shape = lShape->Level(level);
    if (!shape)
    {
        return VZero;
    }
    shape->SaveOriginalPos();

    // apply transformations to current animation phasis
    // int npos=shape->NPos();
    PoseidonAssert(lShape->BoundingCenter().SquareSize() < 1e-10);
    // Vector3Val bc=lShape->BoundingCenter();
    if (pointIndex < 0 || pointIndex >= lWeights.Size()) // CRASH-20261022: weights never built
    {
        return shape->Pos(pointIndex < 0 ? 0 : pointIndex);
    }
    const AnimationRTWeight& wg = lWeights[pointIndex];
    int wsize = wg.Size();
    // note: animation is calculated before BC centering

    Vector3Val pos = shape->OrigPos(pointIndex);

    // following loop certainly executes at least once
    // and typically once in simple LOD levels
    Vector3 res;
    if (wsize == 1)
    {
        const AnimationRTPair& pw = wg[0];
        // optimized for wg.Size==1
        PoseidonAssert(fabs(pw.GetWeight() - 1) < 1e-6);
        res = matrices[pw.GetSel()] * pos;
    }
    else if (wsize <= 0)
    {
        res = pos;
    }
    else
    {
        const AnimationRTPair& pw = wg[0];
        // do compromises between weighted transformations
        res = matrices[pw.GetSel()] * pos * pw.GetWeight();
        for (int w = 1; w < wsize; w++)
        {
            const AnimationRTPair& pw = wg[w];
            res += matrices[pw.GetSel()] * pos * pw.GetWeight();
        }
    }
    return res;
}

void AnimationRT::ApplyMatricesComplex(const AnimationRTWeights& weights, LODShape* lShape, int level,
                                       const Matrix4Array& matrices)
{
    Shape* shape = lShape->Level(level);
    if (!shape)
    {
        return;
    }
    shape->SaveOriginalPos();

    int npos = shape->NPos();
    PoseidonAssert(lShape->BoundingCenter().SquareSize() < 1e-10);
    for (int i = 0; i < npos; i++)
    {
        const AnimationRTWeight& wg = weights[i];
        int wsize = wg.Size();

        Vector3Val pos = shape->OrigPos(i);
        Vector3Val norm = shape->OrigNorm(i);
#if _KNI
        _mm_prefetch((char*)(&shape->OrigPos(i) + 2), _MM_HINT_NTA);
        _mm_prefetch((char*)(&shape->OrigNorm(i) + 2), _MM_HINT_NTA);
#endif

        Vector3 res, resNorm;
        if (wsize > 0)
        {
            const AnimationRTPair& pw = wg[0];
            // do compromises between weighted transformations
            Matrix4Val mat = matrices[pw.GetSel()];
            res.SetMultiply(mat, pos);
            resNorm.SetMultiply(mat.Orientation(), norm);
            float pww = pw.GetWeight();
            res *= pww;
            resNorm *= pww;
            for (int w = 1; w < wsize; w++)
            {
                const AnimationRTPair& pw = wg[w];
                Matrix4Val mat = matrices[pw.GetSel()];
                Vector3 add, addNorm;
                add.SetMultiply(mat, pos);
                addNorm.SetMultiply(mat.Orientation(), norm);
                float pww = pw.GetWeight();
                add *= pww;
                addNorm *= pww;
                res += add;
                resNorm += addNorm;
            }
        }
        else
        {
            res = pos;
            resNorm = norm;
        }

        shape->SetPos(i) = res;
        shape->SetNorm(i) = resNorm;
    }
    shape->InvalidateBuffer();
    shape->InvalidateNormals();
    lShape->InvalidateConvexComponents(level);
}

void AnimationRT::ApplyMatricesIdentity(LODShape* lShape, int level)
{
    Shape* shape = lShape->Level(level);
    if (!shape)
    {
        return;
    }
    shape->SaveOriginalPos();

    int npos = shape->NPos();
    for (int i = 0; i < npos; i++)
    {
        shape->SetPos(i) = shape->OrigPos(i);
        shape->SetNorm(i) = shape->OrigNorm(i);
    }

    shape->InvalidateBuffer();
    shape->InvalidateNormals();
    if (level == lShape->FindGeometryLevel())
    {
        lShape->InvalidateGeomComponents();
    }
    if (level == lShape->FindFireGeometryLevel())
    {
        lShape->InvalidateFireComponents();
    }
    if (level == lShape->FindViewGeometryLevel())
    {
        lShape->InvalidateViewComponents();
    }
}

void AnimationRT::ApplyMatricesSimple(const AnimationRTWeights& weights, LODShape* lShape, int level,
                                      const Matrix4Array& matrices)
{
    Shape* shape = lShape->Level(level);
    if (!shape)
    {
        return;
    }
    shape->SaveOriginalPos();

    int npos = shape->NPos();
    PoseidonAssert(lShape->BoundingCenter().SquareSize() < 1e-10);
    const AnimationRTWeight* a = weights.Data();
    for (int i = 0; i < npos; i++)
    {
        int pwsel = (*a)[0].GetSel();
        Vector3Val pos = shape->OrigPos(i);
        Vector3Val norm = shape->OrigNorm(i);
        Matrix4Val val = matrices[pwsel];
        shape->SetPos(i) = val * pos;
        shape->SetNorm(i) = val.Orientation() * norm;
        a++;
    }

    shape->InvalidateBuffer();
    shape->InvalidateNormals();
    if (level == lShape->FindGeometryLevel())
    {
        lShape->InvalidateGeomComponents();
    }
    if (level == lShape->FindFireGeometryLevel())
    {
        lShape->InvalidateFireComponents();
    }
    if (level == lShape->FindViewGeometryLevel())
    {
        lShape->InvalidateViewComponents();
    }
}

void AnimationRT::ApplyMatrices(const WeightInfo& lWeights, LODShape* lShape, int level, const Matrix4Array& matrices)
{
    if (matrices.Size() <= 0)
    {
        // restore original shape position
        ApplyMatricesIdentity(lShape, level);
        return;
    }

    // GPU skinning: hand the palette + weights to the renderer for graphical LODs
    if (GEngine && GEngine->UsesGpuSkinning() && lShape->IsNormalLevel(level))
    {
        Shape* shape = lShape->Level(level);
        VertexBuffer* vb = shape ? shape->GetVertexBuffer() : nullptr;
        // FACE-001: `cpuPosed` means this mesh ALSO carries CPU-space vertex offsets this
        // frame (the soldier face rig: lip sync, wink, mimics). No bone matrix can express
        // them, and a GPU-skinned mesh is never re-uploaded, so the offsets would be written
        // and thrown away. Fall through to the CPU skinning below; the backend reads the same
        // flag and draws this mesh unskinned.
        if (shape && vb && vb->cpuPosed)
        {
            // deliberately not diverted to the GPU
            GFaceDiag().cpuSkinKept++;
        }
        else if (shape && vb && shape->OriginalPosValid())
        {
            GFaceDiag().gpuSkinned++;
            vb->SetSkinData(lWeights[level], *shape);
            vb->SetPalette(matrices.Data(), matrices.Size());
            const bool skipCpu = vb->drawnSkinned;
            // the upcoming draw re-sets it if HW-TL
            vb->drawnSkinned = false;
            if (skipCpu)
            {
                return;
            }
        }
    }

    const AnimationRTWeights& weights = lWeights[level];
    if (weights.IsSimple())
    {
        ApplyMatricesSimple(weights, lShape, level, matrices);
    }
    else
    {
        ApplyMatricesComplex(weights, lShape, level, matrices);
    }
}

void AnimationRT::Apply(const WeightInfo& lWeights, LODShape* lShape, int level, float time) const
{
    if (_nPhases <= 0)
    {
        return;
    }

    Shape* shape = lShape->Level(level);
    if (!shape)
    {
        return;
    }

    MATRIX_4_ARRAY(matrix, 128);
    PrepareMatrices(matrix, time, 1);

    ApplyMatrices(lWeights, lShape, level, matrix);
}

bool AnimationRT::CapturePhasePose(AffinePhasePose& pose, float time) const
{
    pose.Clear();
    if (_nPhases <= 0 || !_name.skeleton || !std::isfinite(time)) return false;
    ScopeLock<AnimationRT> load(*this);
    GAnimationRTCache.Load(const_cast<AnimationRT*>(this));
    int nextIndex, prevIndex;
    Find(nextIndex, prevIndex, time);
    const auto& previous = _phases[prevIndex]._matrix;
    const auto& next = _phases[nextIndex]._matrix;
    if (previous.Size() != next.Size()) return false;
    float nextTime = _phaseTimes[nextIndex], prevTime = _phaseTimes[prevIndex];
    if (nextTime <= time) nextTime += 1;
    if (prevTime > time) prevTime -= 1;
    float interpolation = nextTime > prevTime ? (time - prevTime) / (nextTime - prevTime) : 1;
    return pose.Capture(previous.Data(), next.Data(), previous.Size(), _name.skeleton->NBones(), interpolation);
}

void AnimationRT::PrepareMatrices(Matrix4Array& matrix, float time, float factor) const
{
    if (_nPhases <= 0)
    {
        return;
    }
    if (factor < 0.01f)
    {
        return;
    }

    ScopeLock<AnimationRT> load(*this);
    GAnimationRTCache.Load(const_cast<AnimationRT*>(this));

    int nextIndex, prevIndex;
    Find(nextIndex, prevIndex, time);

    const AnimationRTPhase& prevPhaseO = _phases[prevIndex];
    const AnimationRTPhase& nextPhaseO = _phases[nextIndex];

    int nMatricesSkelet = _name.skeleton->NBones();
    int nMatrices = prevPhaseO._matrix.Size();
    bool first = false;
    if (matrix.Size() == 0)
    {
        matrix.Resize(nMatricesSkelet);
#if _KNI
        DoAssert(((int)matrix.Data() & 15) == 0);
#endif
        first = true;
    }
    else if (nMatricesSkelet > matrix.Size())
    {
        int oldSize = matrix.Size();
        matrix.Resize(nMatricesSkelet);
        for (int i = oldSize; i < nMatricesSkelet; i++)
        {
            matrix[i] = MIdentity;
        }
    }

    float nextTime = _phaseTimes[nextIndex];
    float prevTime = _phaseTimes[prevIndex];
    if (nextTime <= time)
    {
        nextTime += 1;
    }
    if (prevTime > time)
    {
        prevTime -= 1;
    }

    float interpol = nextTime > prevTime ? (time - prevTime) / (nextTime - prevTime) : 1;

    float f1 = (1 - interpol) * factor;
    float f2 = interpol * factor;

    if (first)
    {
        for (int i = 0; i < nMatrices; i++)
        {
            matrix[i].InlineSetMultiply(prevPhaseO._matrix[i], f1);
            matrix[i].InlineAddMultiply(nextPhaseO._matrix[i], f2);
        }
        for (int i = nMatrices; i < nMatricesSkelet; i++)
        {
            matrix[i].InlineSetMultiply(MIdentity, factor);
        }
    }
    else
    {
        for (int i = 0; i < nMatrices; i++)
        {
            matrix[i].InlineAddMultiply(prevPhaseO._matrix[i], f1);
            matrix[i].InlineAddMultiply(nextPhaseO._matrix[i], f2);
        }
        for (int i = nMatrices; i < nMatricesSkelet; i++)
        {
            matrix[i].InlineAddMultiply(MIdentity, factor);
        }
    }
}

Vector3 AnimationRT::Point(const WeightInfo& lWeights, LODShape* lShape, int level, float time, int index,
                           Vector3Par origin) const
{
    if (index < 0)
    {
        return VZero;
    }
    Shape* shape = lShape->LevelOpaque(level);
    if (_nPhases <= 0)
    {
        return shape->Pos(index);
    }

    const AnimationRTWeights& weights = lWeights[level];
    if (index >= weights.Size()) // CRASH-20261022: the level's weights were never built
    {
        return shape->Pos(index);
    }
    const AnimationRTWeight& wg = weights[index];
    if (wg.Size() <= 0)
    {
        return shape->Pos(index);
    }

    ScopeLock<AnimationRT> load(*this);
    GAnimationRTCache.Load(const_cast<AnimationRT*>(this));

    int nextIndex, prevIndex;
    Find(nextIndex, prevIndex, time);
    const AnimationRTPhase& prevPhase = _phases[prevIndex];
    const AnimationRTPhase& nextPhase = _phases[nextIndex];

    float nextTime = _phaseTimes[nextIndex];
    float prevTime = _phaseTimes[prevIndex];
    if (nextTime <= time)
    {
        nextTime += 1;
    }
    if (prevTime > time)
    {
        prevTime -= 1;
    }
    float interpol = nextTime > prevTime ? (time - prevTime) / (nextTime - prevTime) : 1;

    shape->SaveOriginalPos();

    PoseidonAssert(lShape->BoundingCenter().SquareSize() < 1e-10);
    Vector3 pos = shape->OrigPos(index) - origin;

    Vector3 res = VZero;
    float f1 = 1 - interpol;
    float f2 = interpol;
    for (int w = 0; w < wg.Size(); w++)
    {
        const AnimationRTPair& pw = wg[w];
        int i = pw.GetSel();
        float wg = pw.GetWeight();
        Matrix4 pm, nm, cm;
        pm.InlineSetMultiply(prevPhase._matrix[i], f1 * wg);
        nm.InlineSetMultiply(nextPhase._matrix[i], f2 * wg);
        cm.InlineSetAdd(pm, nm);
        res += cm * pos;
    }

    PoseidonAssert(lShape->BoundingCenter().SquareSize() < 1e-10);
    return res + origin; // the weights sum to one
}

void AnimationRT::Matrix(Matrix4& mat, float time, const AnimationRTWeight& wgt) const
{
    if (wgt.Size() < 0)
    {
        return;
    }
    if (_nPhases <= 0)
    {
        return; // not animated
    }

    ScopeLock<AnimationRT> load(*this);
    GAnimationRTCache.Load(const_cast<AnimationRT*>(this));

    int nextIndex, prevIndex;
    Find(nextIndex, prevIndex, time);
    const AnimationRTPhase& prevPhase = _phases[prevIndex];
    const AnimationRTPhase& nextPhase = _phases[nextIndex];

    float nextTime = _phaseTimes[nextIndex];
    float prevTime = _phaseTimes[prevIndex];
    if (nextTime <= time)
    {
        nextTime += 1;
    }
    if (prevTime > time)
    {
        prevTime -= 1;
    }
    float interpol = nextTime > prevTime ? (time - prevTime) / (nextTime - prevTime) : 1;

    Vector3 res = VZero;
    float f1 = 1 - interpol;
    float f2 = interpol;
    Matrix4 oMat = mat;
    mat = MZero;
    for (int w = 0; w < wgt.Size(); w++)
    {
        const AnimationRTPair& pw = wgt[w];
        int i = pw.GetSel();
        float wg = pw.GetWeight();

        if (i >= prevPhase._matrix.Size())
        {
            mat += oMat * wg;
        }
        else
        {
            Matrix4 pm, nm, cm;
            pm.InlineSetMultiply(prevPhase._matrix[i], f1 * wg);
            nm.InlineSetMultiply(nextPhase._matrix[i], f2 * wg);
            cm.InlineSetAdd(pm, nm);
            mat += cm * oMat;
        }
    }
}

BankArray<Skeleton> Skeletons;
} // namespace Poseidon
