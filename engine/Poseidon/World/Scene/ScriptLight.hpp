// LGT-SCRIPT-001: lights a mission script creates with "#lightpoint" createVehicle.
//
// Arma 1 introduced them and every later title kept the same five commands:
//     _l = "#lightpoint" createVehicle _pos;      // or createVehicleLocal
//     _l setLightColor [r,g,b];  _l setLightAmbient [r,g,b];  _l setLightBrightness b;
//     _l lightAttachObject [object, [x,y,z]];      lightDetachObject _l;   deleteVehicle _l;
// Until now they came back as objNull and their setters were ignored, so neither Arma
// missions nor CWA addons could light anything from a script (a vehicle's own lamps are
// limited to the config Reflectors, which only follow the headlight switch).
//
// The handle is a shapeless Object that never enters the world's vehicle lists: it is only
// something a script can hold, compare and delete. The light itself is the engine's existing
// LightPointOnVehicle (the fireplace and marker lights), so it is drawn by the same local-light
// path and follows the object it is attached to through World::_attached, every frame.
//
// One extension over Arma: lightAttachObject also accepts a memory-point NAME in place of the
// offset, [object, "point"], so an addon can put a lamp exactly where its model says the bulb is
// without knowing the model's bounding-centre offset.
#pragma once

#include <Poseidon/World/Scene/Object.hpp>

namespace Poseidon
{
class LightPointOnVehicle;
class LightReflectorOnVehicle;
class Light;

class ScriptLight : public Object
{
    typedef Object base;

    Ref<LightPointOnVehicle> _light;
    //! TUNNEL-LIGHT: the same light as a spot when a cone and a direction are set
    //! (lightAttachObject [obj, "pos", "dirPoint"] + setLightCone). Exactly one of the two is live.
    Ref<LightReflectorOnVehicle> _spot;
    Vector3 _dirModel = VZero; //!< model-space beam direction, zero = omnidirectional
    float _coneHalf = 0;       //!< outer half-angle, radians; 0 = point light
    Color _diffuse;
    Color _ambient;
    float _brightness;
    OLink<Object> _attachedTo; //!< null while free-standing
    Vector3 _offset;           //!< model-space offset on _attachedTo
    float _a3Intensity = -1;   //!< < 0: not set by an Arma 3 script
    float _a3Reach = -1;       //!< hard attenuation limit in metres, < 0: not set
    bool _dayLight = true;     //!< Arma 3 setLightDayLight (kept, lights are not dimmed by day here)
    float _sourceRadius = 0;   //!< LAMP-CORE: emitter radius in metres, 0 = the core (today's light)

    float EffectiveBrightness() const;
    Color EffectiveDiffuse() const;
    void Apply(); //!< pushes colour/ambient/brightness to the engine light

    void Rebuild(); //!< (re)creates the engine light for the current attachment and settings

  public:
    explicit ScriptLight(Vector3Par position);
    ~ScriptLight() override;

    void SetColor(ColorVal color);
    void SetAmbient(ColorVal color);
    //! Arma semantics: the light's reach scales with it (LightPoint core = 50 m * brightness).
    //! 0 or less switches the light off without deleting it.
    void SetBrightness(float brightness);
    void AttachTo(Object* object, Vector3Par modelOffset);
    //! TUNNEL-LIGHT: attach with a beam direction (model space, need not be normalised).
    void AttachTo(Object* object, Vector3Par modelOffset, Vector3Par modelDirection);
    //! TUNNEL-LIGHT: outer half-angle of the beam in DEGREES (Unreal's outer_cone_angle); 0 = point.
    void SetCone(float halfAngleDeg);
    //! LAMP-CORE: the emitter's radius in metres (Unreal's source_radius). The brightness keeps
    //! setting the INTENSITY (irradiance core^2/d^2, core = 50 m * brightness); only the flat cap
    //! near the lamp shrinks from the core to this radius. 0 or less, or a radius not below the
    //! core, is today's light (flat out to the core).
    void SetSourceRadius(float metres);
    void Detach();
    void MoveTo(Vector3Par position);
    void SwitchOff();
    //! Arma 3: setLightIntensity / setLightAttenuation / setLightDayLight. A3 describes a lamp by
    //! an intensity (~100..10000) and an attenuation curve with a hard cut-off; here that becomes
    //! the colour strength and the LightPoint reach (see ScriptLight.cpp, EffectiveBrightness).
    void SetIntensity(float intensity);
    void SetAttenuationLimit(float hardLimitEnd);
    void SetDayLight(bool on) { _dayLight = on; }

    Object* AttachedTo() const { return _attachedTo; }

    USE_CASTING(base)
};

//! Creates a light and keeps it alive until deleteVehicle or the end of the mission.
ScriptLight* CreateScriptLight(Vector3Par position);
//! deleteVehicle on a script light. Returns false if obj is not one.
bool DeleteScriptLight(Object* obj);
//! Mission end (World::CleanUpDeinit): every script light goes.
void ClearScriptLights();
int NScriptLights();
} // namespace Poseidon
