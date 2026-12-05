
#include <Poseidon/World/Entities/Vehicles/Transport.hpp>
#include <Poseidon/AI/AI.hpp>
#include <Poseidon/World/Entities/Infantry/Person.hpp>
#include <Poseidon/World/Entities/Infantry/UniformWetness.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/World/Weather/RainVolume.hpp>
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <cstdlib>
#include <Poseidon/World/SimVehicleCost.hpp>
#include <Poseidon/World/World.hpp>
#include <Poseidon/Network/Network.hpp>
#include <Poseidon/Network/NetworkCustomAssets.hpp>
#include <Poseidon/Game/UiActions.hpp>
#include <Poseidon/IO/Filesystem/Utf8Paths.hpp>

#include <Poseidon/Foundation/Enums/EnumNames.hpp>
#include <Poseidon/Foundation/Containers/Array.hpp>
#include <Poseidon/Foundation/Framework/DebugLog.hpp>

namespace Poseidon
{
RString GetUserDirectory();

using namespace Foundation;
DEFINE_CASTING(Person)
Person::Person(VehicleType* name, bool fullCreate) : base(name, fullCreate), _sensorRowID(-1), _remotePlayer(1)
{
    _info._rank = RankPrivate;
    _info._experience = 0;
    _info._initExperience = 0;
}

Person::~Person() {}

void Person::SetBrain(AIUnit* brain)
{
    _brain = brain;
}

void Person::ApplyIdentity()
{
    if (_remotePlayer == AI_PLAYER)
    {
        _info._squadTitle = RString();
        _info._squadPicture = nullptr;
        SetFace(_info._face, _info._name);
        SetGlasses(_info._glasses);
        if (_brain)
            _brain->SetSpeaker(_info._speaker, _info._pitch);
        return;
    }

    const PlayerIdentity* identity = GetNetworkManager().FindIdentity(_remotePlayer);
    if (!identity)
        return;

    _info._identityContext = RString();
    _info._name = identity->name;
    _info._face = identity->face;
    _info._glasses = identity->glasses;
    _info._speaker = identity->speaker;
    _info._pitch = identity->pitch;
    _info._squadTitle = RString();
    _info._squadPicture = nullptr;
    if (identity->squad)
    {
        _info._squadTitle = identity->squad->title;
        if (identity->squad->picture.GetLength() > 0)
        {
            const RString picture =
                FindNetworkSquadPicturePath(GetUserDirectory(), identity->squad->nick, identity->squad->picture,
                                            [](const RString& path) { return FileExistsUtf8(path); });
            if (picture.GetLength() > 0)
                _info._squadPicture = GlobLoadTexture(picture);
        }
    }
    SetFace(_info._face, PlayerIdentityKey{_info._name, identity->dpnid});
    SetGlasses(_info._glasses);
    if (_brain)
        _brain->SetSpeaker(_info._speaker, _info._pitch);
}

void Person::SetRemotePlayer(int player)
{
    if (_remotePlayer == player)
        return;

    _remotePlayer = player;
    ApplyIdentity();
}

LODShapeWithShadow* Person::GetOpticsModel(Person* person)
{
    PoseidonAssert(person == this);

    if (_currentWeapon < 0 || _currentWeapon >= NMagazineSlots())
    {
        return nullptr;
    }
    MuzzleType* muzzle = GetMagazineSlot(_currentWeapon)._muzzle;
    if (!muzzle)
    {
        return nullptr;
    }
    return muzzle->_opticsModel;
}

bool Person::GetForceOptics(Person* person) const
{
    PoseidonAssert(person == this);

    if (_currentWeapon < 0 || _currentWeapon >= NMagazineSlots())
    {
        return false;
    }
    MuzzleType* muzzle = GetMagazineSlot(_currentWeapon)._muzzle;
    if (!muzzle)
    {
        return false;
    }
    return muzzle->_forceOptics;
}

PackedColor Person::GetOpticsColor(Person* person)
{
    return PackedWhite; // Note: get from muzzle
}

bool Person::IsNVEnabled() const
{
    return false;
}

bool Person::IsNVWanted() const
{
    return false;
}

void Person::SetNVWanted(bool set) {}

void Person::DrawNVOptics() {}

namespace
{
// POSEIDON_SIM_VEHICLE_COST=1: Person::Simulate split into its base (VehicleSupply ->
// EntityAI) and the uniform-wetness part with its rain-shelter probe, logged every 3000
// calls. MP_Detector's men spend their time below Man::Simulate's own sections.
struct PersonSimProbe
{
    struct Accum
    {
        double ms[2] = {};
        double maxMs[2] = {};
        long long calls = 0, probes = 0;
    };
    static Accum& Totals()
    {
        static Accum a;
        return a;
    }
    bool on = SimVehCost::Enabled();
    std::uint64_t last = on ? SimVehCost::NowNs() : 0;
    void Mark(int i)
    {
        if (!on)
            return;
        const std::uint64_t now = SimVehCost::NowNs();
        const double ms = static_cast<double>(now - last) * 1.0e-6;
        last = now;
        Accum& a = Totals();
        a.ms[i] += ms;
        if (ms > a.maxMs[i])
            a.maxMs[i] = ms;
    }
    ~PersonSimProbe()
    {
        if (!on)
            return;
        Accum& a = Totals();
        if (++a.calls < 3000)
            return;
        const double inv = 1.0 / static_cast<double>(a.calls);
        LOG_INFO(World, "Person::Simulate ms/call (avg/max) over {} calls: base={:.3f}/{:.1f} wet={:.3f}/{:.1f} (shelter probes {})",
                 a.calls, a.ms[0] * inv, a.maxMs[0], a.ms[1] * inv, a.maxMs[1], a.probes);
        a = Accum();
    }
};
} // namespace

void Person::Simulate(float deltaT, SimulationImportance prec)
{
    PersonSimProbe probe;
    base::Simulate(deltaT, prec);
    probe.Mark(0);
    struct MarkWet
    {
        PersonSimProbe& p;
        ~MarkWet() { p.Mark(1); }
    } markWet{probe};
    if (GLandscape == nullptr || !std::isfinite(deltaT) || deltaT <= 0.0f)
        return;
    const float weatherRain = GLandscape->GetLiquidRainDensity();
    const float particleRain = GRain.EffectiveDensity();
    const bool particleSnowflakes = GRain.Params().snowflakes;
    const float rain = UniformWettingDensity(weatherRain, particleRain, particleSnowflakes);
    _uniformWetnessProbeDue -= deltaT;
    _uniformShelterProbeAge += deltaT;
    // The answer only changes when he moves or what is above him does. A man who stayed
    // within half a metre keeps it, and asks again every 10 s for a roof that went away:
    // the two 30 m rays cost 1-2 ms on Chernarus, and MP_Detector's 431 men in the rain
    // spent 0.15-0.25 ms of every Man::Simulate on them (100 ms a second of simulation).
    if (rain > 0.0f && _uniformWetnessProbeDue <= 0.0f &&
        Position().Distance2(_uniformShelterProbePos) < Square(0.5f) && _uniformShelterProbeAge < 10.0f)
        _uniformWetnessProbeDue = 1.0f;
    if (rain > 0.0f && _uniformWetnessProbeDue <= 0.0f)
    {
        // The smoke rain query does not ignore its emitter. Ignore this actor
        // explicitly, otherwise its own skin/helmet can act as a permanent roof.
        CollisionBuffer hits;
        const Vector3 origin = AimingPosition() + Vector3(0.0f, 0.15f, 0.0f);
        GLandscape->ObjectCollision(hits, nullptr, this, origin, origin + Vector3(0.0f, 30.0f, 0.0f),
                                   0.05f, ObjIntersectFire);
        // Bullet-permeable covers can still stop rain. Stock CampEastC has
        // an explicitly empty FireGeometry LOD, but a closed ViewGeometry roof;
        // ShapeLOD falls back only for an absent LOD, not an empty authored one.
        // Preserve existing fire hits, then include view blockers (also glass).
        if (hits.Size() == 0)
            GLandscape->ObjectCollision(hits, nullptr, this, origin, origin + Vector3(0.0f, 30.0f, 0.0f),
                                       0.05f, ObjIntersectView);
        _uniformRainSheltered = hits.Size() > 0;
        _uniformWetnessProbeDue = 1.0f;
        _uniformShelterProbePos = Position();
        _uniformShelterProbeAge = 0.0f;
        if (probe.on)
            PersonSimProbe::Totals().probes++;
    }
    if (!(rain > 0.0f))
        _uniformWetnessProbeDue = 0.0f; // first returning rain samples shelter immediately
    _uniformWetness = AdvanceUniformWetness(_uniformWetness, rain, _uniformRainSheltered, deltaT);
    static const bool trace = [] {
        const char* value = std::getenv("POSEIDON_UNIFORM_WET_TRACE");
        return value && value[0] == '1';
    }();
    if (trace && _uniformWetnessProbeDue == 1.0f)
        LOG_INFO(Graphics, "UNIFORM_WET model={} rain={:.3f} sheltered={} wet={:.4f} weatherRain={:.3f} particleRain={:.3f} particleSnowflakes={}",
                 GetShape() ? static_cast<const char*>(GetShape()->GetName()) : "", rain,
                 _uniformRainSheltered, _uniformWetness, weatherRain, particleRain, particleSnowflakes);
}

TargetSide Person::GetTargetSide() const
{
    return base::GetTargetSide();
}

bool Person::QIsManual() const
{
    if (!GLOB_WORLD->PlayerManual())
    {
        return false;
    }
    if (!GLOB_WORLD->PlayerOn())
    {
        return false;
    }
    return GLOB_WORLD->PlayerOn() == this;
}

void Person::SetFace(RString name, RString player) {}

void Person::SetFace(RString name, const PlayerIdentityKey& player)
{
    SetFace(name, player.name);
}

float Person::GetLegPhase() const
{
    return 0;
}

void Person::SetGlasses(RString name) {}

void Person::ResetStatus()
{
    _sensorRowID = SensorRowID(-1);
    _uniformWetness = 0.0f;
    _uniformWetnessProbeDue = 0.0f;
    _uniformRainSheltered = false;
    base::ResetStatus();
}

UnitPosition Person::GetUnitPosition() const
{
    return UPAuto;
}

void Person::SetUnitPosition(UnitPosition status) {}

ActionContextBase::ActionContextBase()
{
    function = MoveFinishF(0);
}

bool Person::PlayAction(ManAction action, ActionContextBase* context)
{
    return false;
}

bool Person::SwitchAction(ManAction action, ActionContextBase* context)
{
    return false;
}

void Person::SwitchVehicleAction(ManVehAction action) {}

void Person::CheckAmmo(const MuzzleType*& muzzle1, const MuzzleType*& muzzle2, int& slots1, int& slots2, int& slots3)
{
    Person* man = this;
    int slotsMax = GetItemSlotsCount(man->GetType()->_weaponSlots);

    // primary and secondary weapon
    int index = man->FindWeaponType(MaskSlotPrimary);
    const WeaponType* primary = index >= 0 ? man->GetWeaponSystem(index) : nullptr;
    index = man->FindWeaponType(MaskSlotSecondary);
    const WeaponType* secondary = index >= 0 ? man->GetWeaponSystem(index) : nullptr;

    // calculate maximal usable slots
    muzzle1 = nullptr;
    if (primary && primary->_muzzles.Size() > 0)
    {
        muzzle1 = primary->_muzzles[0];
    }
    slots1 = 0;
    if (muzzle1)
    {
        slots1 = slotsMax < 4 ? slotsMax : 4;
    }

    muzzle2 = nullptr;
    if (secondary && secondary->_muzzles.Size() > 0)
    {
        muzzle2 = secondary->_muzzles[0];
    }
    else if (primary && primary->_muzzles.Size() > 1)
    {
        muzzle2 = primary->_muzzles[1];
    }
    slots2 = 0;
    if (muzzle2)
    {
        slots2 = slotsMax - slots1;
    }

    slots3 = slotsMax - slots1 - slots2;

    // remove used slots
    for (int i = 0; i < man->NMagazines(); i++)
    {
        const Magazine* magazine = man->GetMagazine(i);
        if (!magazine)
        {
            continue;
        }
        if (magazine->_ammo == 0)
        {
            continue;
        }
        const MagazineType* type = magazine->_type;
        int slots = GetItemSlotsCount(type->_magazineType);
        if (slots == 0)
        {
            continue;
        }
        // muzzle1
        if (muzzle1)
        {
            for (int j = 0; j < muzzle1->_magazines.Size(); j++)
            {
                if (muzzle1->_magazines[j] == type)
                {
                    if (slots1 >= slots)
                    {
                        slots1 -= slots;
                        slots = 0;
                    }
                    else
                    {
                        slots -= slots1;
                        slots1 = 0;
                        if (slots3 >= slots)
                        {
                            slots3 -= slots;
                            slots = 0;
                        }
                        else
                        {
                            slots -= slots3;
                            slots3 = 0;
                            if (slots2 >= slots)
                            {
                                slots2 -= slots;
                                slots = 0;
                            }
                            else
                            {
                                return; // no empty slots
                            }
                        }
                    }
                }
            }
        }
        if (slots == 0)
        {
            continue;
        }
        // muzzle2
        if (muzzle2)
        {
            for (int j = 0; j < muzzle2->_magazines.Size(); j++)
            {
                if (muzzle2->_magazines[j] == type)
                {
                    if (slots2 >= slots)
                    {
                        slots2 -= slots;
                        slots = 0;
                    }
                    else
                    {
                        slots -= slots2;
                        slots2 = 0;
                        if (slots3 >= slots)
                        {
                            slots3 -= slots;
                            slots = 0;
                        }
                        else
                        {
                            slots -= slots3;
                            slots3 = 0;
                            if (slots1 >= slots)
                            {
                                slots1 -= slots;
                                slots = 0;
                            }
                            else
                            {
                                return; // no empty slots
                            }
                        }
                    }
                }
            }
        }
        if (slots == 0)
        {
            continue;
        }
        // other
        if (slots3 >= slots)
        {
            slots3 -= slots;
            slots = 0;
        }
        else
        {
            slots -= slots3;
            slots3 = 0;
            if (slots2 >= slots)
            {
                slots2 -= slots;
                slots = 0;
            }
            else
            {
                slots -= slots2;
                slots2 = 0;
                if (slots1 >= slots)
                {
                    slots1 -= slots;
                    slots = 0;
                }
                else
                {
                    return; // no empty slots
                }
            }
        }
    }
}

EntityAI* Person::GetFlagCarrier()
{
    return nullptr;
}

void Person::SetFlagCarrier(EntityAI* veh) {}

void Person::CatchLadder(Building* obj, int ladder, bool up) {}

void Person::DropLadder(Building* obj, int ladder) {}

bool Person::IsOnLadder(Building* obj, int ladder) const
{
    return false;
}

LSError Person::Serialize(ParamArchive& ar)
{
    // Cosmetic mission-local history has no save/network field. A load can
    // reuse a Person, so clear that history on the existing first load pass.
    if (ar.IsLoading() && ar.GetPass() == ParamArchive::PassFirst && !IS_UNIT_STATUS_BRANCH(ar.GetArVersion()))
    {
        _uniformWetness = 0.0f;
        _uniformWetnessProbeDue = 0.0f;
        _uniformRainSheltered = false;
    }
    PARAM_CHECK(base::Serialize(ar))
    if (IS_UNIT_STATUS_BRANCH(ar.GetArVersion()))
    {
        PARAM_CHECK(SerializeIdentity(ar))
    }
    else
    {
        // get / set brain from AI structure
        PARAM_CHECK(ar.SerializeRef("Brain", _brain, 1))
        PARAM_CHECK(ar.Serialize("sensorRowID", _sensorRowID, 1))
    }
    return LSOK;
}

LSError Person::SerializeIdentity(ParamArchive& ar)
{
    PARAM_CHECK(ar.Serialize("Info", _info, 1))
    if (ar.IsSaving())
    {
        float skill = _brain ? _brain->GetAbility() : 1.0;
        PARAM_CHECK(ar.Serialize("skill", skill, 1, 1.0))
    }
    else if (ar.GetPass() == ParamArchive::PassSecond)
    {
        ar.FirstPass();
        if (_brain)
        {
            float skill;
            PARAM_CHECK(ar.Serialize("skill", skill, 1, 1.0))
            _brain->SetAbility(skill);
        }
        ar.SecondPass();

        if (_info._face.GetLength() > 0)
        {
            SetFace(_info._face);
        }

        if (_info._glasses.GetLength() > 0)
        {
            SetGlasses(_info._glasses);
        }

        if (_info._speaker.GetLength() > 0 && _brain)
        {
            _brain->SetSpeaker(_info._speaker, _info._pitch);
        }
    }

    return LSOK;
}

NetworkMessageType Person::GetNMType(NetworkMessageClass cls) const
{
    switch (cls)
    {
        case NMCUpdateGeneric:
            return NMTUpdateVehicleBrain;
        default:
            return base::GetNMType(cls);
    }
}

IndicesUpdateVehicleBrain::IndicesUpdateVehicleBrain()
{
    remotePlayer = -1;
}

void IndicesUpdateVehicleBrain::Scan(NetworkMessageFormatBase* format)
{
    base::Scan(format);

    SCAN(remotePlayer)
}

} // namespace Poseidon
NetworkMessageIndices* GetIndicesUpdateVehicleBrain()
{
    using namespace Poseidon;
    return new IndicesUpdateVehicleBrain();
}
namespace Poseidon
{

NetworkMessageFormat& Person::CreateFormat(NetworkMessageClass cls, NetworkMessageFormat& format)
{
    switch (cls)
    {
        case NMCUpdateGeneric:
            base::CreateFormat(cls, format);
            format.Add("remotePlayer", NDTInteger, NCTNone, DEFVALUE(int, 1),
                       DOC_MSG("Person is controled by player on some client"), ET_NOT_EQUAL, ERR_COEF_MODE);
            break;
        default:
            base::CreateFormat(cls, format);
            break;
    }
    return format;
}

TMError Person::TransferMsg(NetworkMessageContext& ctx)
{
    switch (ctx.GetClass())
    {
        case NMCUpdateGeneric:
            TMCHECK(base::TransferMsg(ctx))
            {
                PoseidonAssert(dynamic_cast<const IndicesUpdateVehicleBrain*>(ctx.GetIndices()))
                    const IndicesUpdateVehicleBrain* indices =
                        static_cast<const IndicesUpdateVehicleBrain*>(ctx.GetIndices());
                if (ctx.IsSending())
                {
                    if (this == GWorld->GetRealPlayer())
                    {
                        SetRemotePlayer(GetNetworkManager().GetPlayer());
                    }
                    ITRANSF(remotePlayer)
                }
                else
                {
                    int remotePlayer;
                    TMCHECK(ctx.IdxTransfer(indices->remotePlayer, remotePlayer))
                    SetRemotePlayer(remotePlayer);
                }
            }
            break;
        default:
            return base::TransferMsg(ctx);
    }
    return TMOK;
}

float Person::CalculateError(NetworkMessageContext& ctx)
{
    float error = 0;
    switch (ctx.GetClass())
    {
        case NMCUpdateGeneric:
            error += base::CalculateError(ctx);
            {
                PoseidonAssert(dynamic_cast<const IndicesUpdateVehicleBrain*>(ctx.GetIndices()))
                    const IndicesUpdateVehicleBrain* indices =
                        static_cast<const IndicesUpdateVehicleBrain*>(ctx.GetIndices());
                ICALCERR_NEQ(int, remotePlayer, ERR_COEF_MODE)
            }
            break;
        default:
            error += base::CalculateError(ctx);
            break;
    }
    return error;
}

bool Person::IsNetworkPlayer() const
{
    return _remotePlayer != 1 || this == GWorld->GetRealPlayer();
}

void Person::KilledBy(EntityAI* owner) {}
} // namespace Poseidon

namespace Poseidon::Foundation
{
template class Ref<LightReflectorOnVehicle>;
} // namespace Poseidon::Foundation
