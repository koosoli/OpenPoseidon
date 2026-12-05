#include "../../../../engine/WgpuRenderer/ReflectMaterial.hpp"
#include <cassert>
#include <cmath>

using namespace Poseidon::ReflectMaterial;

static SurfaceClass ClassOf(Inputs in)
{
    return Classify(in).cls;
}

// The part / body rules on their own, before the owner's per-origin overrides (military matt,
// OFP glass-only): what an OFP texture WOULD be if it were Arma content.
static SurfaceClass RuleOf(Inputs in)
{
    return ClassifyRules(in).cls;
}

// shader3d.wgsl / shading.wgsl read the class back as these numbers.
static_assert(int(SurfaceClass::Glass) == 6 && int(SurfaceClass::BuildingGlass) == 13);

int main()
{
    // Parts are read from the file name, Czech or English, either slash.
    Inputs glass;
    glass.texture = "Data3D\\Jeep_Sklo.paa";
    glass.isVehicle = true;
    assert(ClassOf(glass) == SurfaceClass::Glass);
    assert(Classify(glass).source == Source::PartRule);

    // A token in a folder name must not classify the texture.
    Inputs folder;
    folder.texture = "\\cars\\glassworks\\body.paa";
    folder.isVehicle = true;
    assert(RuleOf(folder) == SurfaceClass::PaintGloss);

    // "paint_" must not read as interior.
    Inputs paint;
    paint.texture = "\\car\\paint_red.paa";
    paint.isVehicle = true;
    assert(RuleOf(paint) == SurfaceClass::PaintGloss);

    // Owner decision 2: military matt, civil gloss, same part logic on both.
    Inputs body;
    body.texture = "data3d\\humr_body.paa";
    body.isVehicle = true;
    body.military = true;
    assert(ClassOf(body) == SurfaceClass::PaintMatt);
    Inputs milMirror = body;
    milMirror.texture = "data3d\\humr_zrcatko.paa";
    assert(ClassOf(milMirror) == SurfaceClass::Mirror);

    // Owner, 2026-10-23: a military vehicle reflects only its glass -- chrome and metal go matt.
    Inputs milChrome = body;
    milChrome.texture = "data3d\\t72_chrom.paa";
    assert(ClassOf(milChrome) == SurfaceClass::PaintMatt);
    Inputs milGlass = body;
    milGlass.texture = "data3d\\t72_sklo.paa";
    assert(ClassOf(milGlass) == SurfaceClass::Glass);
    Inputs milEnv = body;
    milEnv.texture = "ca\\tracked\\data\\t72_body_co.paa";
    milEnv.hasEnvMap = true;
    assert(ClassOf(milEnv) == SurfaceClass::PaintMatt);

    // Owner decision 1: headlights by era.
    Inputs lamp;
    lamp.texture = "data3d\\skoda_svetla.paa";
    lamp.isVehicle = true;
    assert(RuleOf(lamp) == SurfaceClass::LampGlass);
    lamp.model = "a3\\soft_f_gamma\\hatchback_01\\hatchback_01_f.p3d";
    lamp.texture = "a3\\soft_f_gamma\\hatchback_01\\data\\lights_ca.paa";
    assert(ClassOf(lamp) == SurfaceClass::LampPlastic);
    lamp.model = "ca\\wheeled\\skodovka.p3d";
    assert(ClassOf(lamp) == SurfaceClass::LampGlass);

    // RVMAT: a Glass shader or fresnelGlass is glass even without a name hint.
    Inputs rv;
    rv.texture = "ca\\wheeled\\data\\body_co.paa";
    rv.material = "ca\\wheeled\\data\\body_a.rvmat";
    rv.pixelShader = "Glass";
    assert(ClassOf(rv) == SurfaceClass::Glass);
    assert(Classify(rv).source == Source::Rvmat);
    rv.pixelShader = "Super";
    rv.fresnelGlass = true;
    rv.material = "ca\\wheeled\\data\\mirror.rvmat";
    assert(ClassOf(rv) == SurfaceClass::Mirror);

    // Civil body with an env map reads as metallic; military with one stays matt.
    Inputs env;
    env.texture = "ca\\wheeled\\data\\sedan_body_co.paa";
    env.isVehicle = true;
    env.hasEnvMap = true;
    env.specularPower = 40.0f;
    assert(ClassOf(env) == SurfaceClass::PaintMetallic);
    env.military = true;
    assert(ClassOf(env) == SurfaceClass::PaintMatt);
    // Arma 3 paint: env map AND a high power -- still paint, never chrome.
    Inputs a3paint;
    a3paint.texture = "a3\\soft_f_gamma\\suv_01\\data\\suv_01_ext_co.paa";
    a3paint.material = "a3\\soft_f_gamma\\suv_01\\data\\suv_01_ext.rvmat";
    a3paint.isVehicle = true;
    a3paint.hasEnvMap = true;
    a3paint.specularPower = 120.0f;
    a3paint.specular = 0.8f;
    assert(ClassOf(a3paint) == SurfaceClass::PaintMetallic);

    // Names from the first logged class run (2026-10-22).
    Inputs part;
    part.isVehicle = true;
    part.texture = "data\\v3s_zrc_l_b.paa";
    assert(ClassOf(part) == SurfaceClass::Mirror);
    part.texture = "data\\sk_palubka.pac";
    assert(RuleOf(part) == SurfaceClass::Plastic);
    part.texture = "humr\\hmmwv_in_strop.pac";
    assert(RuleOf(part) == SurfaceClass::Plastic);
    part.military = true; // F.7: nothing on a military vehicle but glass and lamps keeps a sheen
    assert(ClassOf(part) == SurfaceClass::PaintMatt);
    part.texture = "data\\t72_kola.pac";
    assert(ClassOf(part) == SurfaceClass::PaintMatt);
    part.military = false;
    assert(RuleOf(part) == SurfaceClass::Rubber);
    part.texture = "a3\\soft_f_gamma\\suv_01\\data\\suv_01_int_base_co.paa";
    part.hasEnvMap = true;
    assert(ClassOf(part) == SurfaceClass::Plastic);
    part.texture = "data\\red_sk_kapot.pac"; // body paint must not read as interior
    assert(RuleOf(part) == SurfaceClass::PaintMetallic);
    part.hasEnvMap = false;
    part.texture = "o\\vehl\\cj5_podvozek.pac";
    assert(ClassOf(part) == SurfaceClass::Matt);
    part.texture = "data\\v3s_odrazka_l.paa";
    assert(RuleOf(part) == SurfaceClass::LampGlass);

    // Owner, 2026-10-25: OFP / CWA vehicles reflect only their glass; Arma content is unchanged.
    Inputs ofp;
    ofp.isVehicle = true;
    ofp.texture = "data\\skodovka_kapota.paa";      // civil body paint
    assert(ClassOf(ofp) == SurfaceClass::Matt);
    ofp.texture = "data\\skodovka_chrom.paa";       // chrome trim
    assert(ClassOf(ofp) == SurfaceClass::Matt);
    ofp.texture = "data\\skoda_svetla.paa";         // headlight
    assert(ClassOf(ofp) == SurfaceClass::Matt);
    ofp.texture = "data\\jeep_kab_sklo1.paa";       // window glass keeps its reflection
    ofp.material = "#SpecularGlass";
    assert(ClassOf(ofp) == SurfaceClass::Glass);
    ofp.material = "";
    ofp.texture = "data\\v3s_zrc_l_b.paa";          // and so does mirror glass
    assert(ClassOf(ofp) == SurfaceClass::Mirror);
    ofp.texture = "data\\civil_tvar1.paa";          // a passenger, drawn under the car
    assert(ClassOf(ofp) == SurfaceClass::Matt);
    ofp.texture = "\\p406\\tex.paa";              // the Peugeot's undeclared interior
    assert(ClassOf(ofp) == SurfaceClass::Matt);
    ofp.texture = "\\p406\\lak_green.paa";        // ... while its declared paint stays paint
    ofp.declared = SurfaceClass::PaintMetallic;
    assert(ClassOf(ofp) == SurfaceClass::PaintMetallic);
    assert(Classify(ofp).source == Source::Declared);
    ofp.declared = SurfaceClass::None;
    ofp.texture = "data\\t72_body.paa";             // military OFP: matt as before
    ofp.military = true;
    assert(ClassOf(ofp) == SurfaceClass::PaintMatt);
    ofp.military = false;
    Inputs arma = ofp;                               // Arma content keeps the old rules
    arma.texture = "ca\\wheeled\\data\\skodovka_body_co.paa";
    assert(ClassOf(arma) == SurfaceClass::PaintGloss);
    arma.texture = "a3\\soft_f_gamma\\suv_01\\data\\suv_01_ext_co.paa";
    assert(ClassOf(arma) == SurfaceClass::PaintGloss);
    arma.texture = "data\\coyota_trup1.paa";        // an Arma 1/2 texture outside ca\ with an RVMAT
    arma.material = "mirror.rvmat";
    arma.hasEnvMap = true;
    assert(ClassOf(arma) == SurfaceClass::PaintMetallic);

    // Arma 1/2 Hilux: mirror.rvmat on the body atlas is shiny paint, not a mirror.
    Inputs hilux;
    hilux.isVehicle = true;
    hilux.texture = "data\\coyota_trup1.paa";
    hilux.material = "mirror.rvmat";
    hilux.hasEnvMap = true;
    assert(ClassOf(hilux) == SurfaceClass::PaintMetallic);
    hilux.texture = "data\\hilux_pristroje.paa";
    hilux.material = "data\\default.rvmat";
    assert(ClassOf(hilux) == SurfaceClass::Plastic);
    Inputs suvLamp; // an emissive light material on the body texture is body paint
    suvLamp.isVehicle = true;
    suvLamp.texture = "a3\\soft_f_gamma\\suv_01\\data\\suv_01_ext_co.paa";
    suvLamp.material = "a3\\data_f\\lights\\car_headlight_emit.rvmat";
    assert(ClassOf(suvLamp) == SurfaceClass::PaintGloss);
    suvLamp.texture = "a3\\soft_f_gamma\\hatchback_01\\data\\hatchback_01_lights_ca.paa";
    assert(ClassOf(suvLamp) == SurfaceClass::LampPlastic); // a lamp texture stays a lamp
    Inputs a3mirror; // a mirror material on a non-body texture stays a mirror
    a3mirror.isVehicle = true;
    a3mirror.texture = "#(argb,8,8,3)color(0.75,0.75,0.75,1.0,co)";
    a3mirror.material = "a3\\data_f\\mirror.rvmat";
    assert(ClassOf(a3mirror) == SurfaceClass::Mirror);

    // Declared entries win over every rule and may override single values.
    Inputs own;
    own.texture = "\\p406\\tex\\glass.paa";
    own.declared = ClassFromName("paint_metallic");
    own.declaredCoatRoughness = 0.02f;
    const Params ownP = Classify(own);
    assert(ownP.cls == SurfaceClass::PaintMetallic && ownP.source == Source::Declared);
    assert(std::fabs(ownP.coatRoughness - 0.02f) < 1e-6f);
    assert(ClassFromName("Paint_Pearl") == SurfaceClass::PaintMetallic);
    assert(ClassFromName("velvet") == SurfaceClass::None);

    // Non-vehicles keep their legacy highlight as a roughness.
    Inputs rifle;
    rifle.texture = "data3d\\m16.paa";
    rifle.specular = 0.5f;
    rifle.specularPower = 30.0f;
    const Params rp = Classify(rifle);
    assert(rp.cls == SurfaceClass::Matt && rp.source == Source::Default);
    assert(rp.roughness < 0.6f && rp.roughness > 0.4f);
    assert(RoughnessFromBlinn(0.0f) == 0.85f);
    assert(RoughnessFromBlinn(2000.0f) < RoughnessFromBlinn(20.0f));

    // WGR_WINDOW_GLASS: building panes, read from the texture's alpha histogram (values measured on
    // the retail Data.pbo with PoseidonTools image inspect, 2026-10-31).
    Inputs pane;
    pane.texture = "data\\a10_sklo.paa"; // the cafe's separate panes: alpha 51 on every texel
    pane.windowGlass = true;
    pane.reflectAll = false;
    pane.isBuilding = true;
    pane.alphaBlend = true;
    pane.alphaMin = 51;
    pane.alphaPctClear = 0.0f;
    pane.alphaPctOpaque = 0.0f;
    assert(IsBuildingGlass(pane));
    assert(ClassOf(pane) == SurfaceClass::BuildingGlass && Classify(pane).source == Source::PartRule);
    assert(Classify(pane).f0 > 0.03f && Classify(pane).f0 < 0.05f && Classify(pane).metal == 0.0f);

    // The Morton cafe's facade carries its panes: opaque wall, windows at alpha 102, no holes.
    Inputs facade = pane;
    facade.texture = "data\\hospa_s2_tga.paa";
    facade.alphaMin = 102;
    facade.alphaPctOpaque = 90.0f;
    assert(ClassOf(facade) == SurfaceClass::BuildingGlass);

    // Not glass: the dirt decal under the cafe's windows (fades to clear), the same facade on a
    // vehicle, an opaque or cutout window frame, a frame with soft edges, a pane-less window.
    Inputs dirt = facade;
    dirt.texture = "data\\hospoda_spina.paa";
    dirt.alphaMin = 0;
    dirt.alphaPctClear = 22.0f;
    dirt.alphaPctOpaque = 6.8f;
    assert(!IsBuildingGlass(dirt) && ClassOf(dirt) == SurfaceClass::None);
    Inputs onVehicle = pane;
    onVehicle.isBuilding = false;
    onVehicle.isVehicle = true;
    assert(!IsBuildingGlass(onVehicle) && ClassOf(onVehicle) == SurfaceClass::None);
    Inputs frame = pane;
    frame.texture = "data\\hospoda_okno.pac"; // DXT1: the frame, its pane punched out
    frame.alphaBlend = false;
    assert(!IsBuildingGlass(frame));
    Inputs softFrame = pane;
    softFrame.texture = "data\\kostel_t_okno1.paa";
    softFrame.alphaMin = 0;
    softFrame.alphaPctClear = 75.0f;
    softFrame.alphaPctOpaque = 22.9f;
    assert(!IsBuildingGlass(softFrame));
    Inputs noPane = pane;
    noPane.texture = "data\\cihl_okno2sklobez.pac";
    assert(!IsBuildingGlass(noPane));
    // A wall-and-windows sheet named for its windows (the hangar's): glass by name.
    Inputs hangar = pane;
    hangar.texture = "data\\hang_okna.paa";
    hangar.alphaMin = 119;
    hangar.alphaPctOpaque = 2.8f;
    assert(ClassOf(hangar) == SurfaceClass::BuildingGlass);
    assert(HasGlassToken("jeep_ciferniky_skla") && !HasGlassToken("sklad_dvere"));

    // Off unless switched on; with WGR_REFLECT alone a pane keeps its old class (Glass by name).
    Inputs switchedOff = pane;
    switchedOff.windowGlass = false;
    switchedOff.reflectAll = true;
    assert(ClassOf(switchedOff) == SurfaceClass::Glass);
    // Both switches: the pane is building glass, vehicles keep the REFLECT rules.
    Inputs both = pane;
    both.reflectAll = true;
    assert(ClassOf(both) == SurfaceClass::BuildingGlass);
    Inputs bothVehicle = glass;
    bothVehicle.windowGlass = true;
    assert(ClassOf(bothVehicle) == SurfaceClass::Glass);
    // WGR_WINDOW_GLASS alone classifies nothing but building panes.
    Inputs onlyWindows = glass;
    onlyWindows.windowGlass = true;
    onlyWindows.reflectAll = false;
    assert(ClassOf(onlyWindows) == SurfaceClass::None && Classify(onlyWindows).roughness == 0.0f);
    Inputs onlyWall = facade;
    onlyWall.texture = "data\\hospoda_stena.pac";
    onlyWall.alphaBlend = false;
    assert(ClassOf(onlyWall) == SurfaceClass::None);
    // An addon may declare it.
    Inputs declaredPane = rifle;
    declaredPane.windowGlass = true;
    declaredPane.reflectAll = false;
    declaredPane.declared = ClassFromName("window_glass");
    assert(ClassOf(declaredPane) == SurfaceClass::BuildingGlass && Classify(declaredPane).source == Source::Declared);

    // Breaking (WindowGlassRule, World/Effects/WindowGlass.cpp): which texel a round hits is glass,
    // where the segment crosses the pane, and whether that spot is already broken.
    namespace WG = Poseidon::WindowGlassRule;
    assert(WG::TexelGlassWeight(51.0f / 255.0f) > 0.99f);   // a10_sklo
    assert(WG::TexelGlassWeight(102.0f / 255.0f) > 0.99f);  // the cafe facade's panes
    assert(WG::TexelGlassWeight(1.0f) == 0.0f);             // its wall
    assert(WG::TexelGlassWeight(0.0f) == 0.0f);             // a hole
    float t = 0, u = 0, v = 0;
    // A pane in the x/y plane at z = 0; a round from z = -1 to z = +1 through (0.25, 0.25).
    const WG::V3 pa{0, 0, 0}, pb{1, 0, 0}, pc{0, 1, 0};
    assert(WG::SegmentTriangle({0.25f, 0.25f, -1.0f}, {0.25f, 0.25f, 1.0f}, pa, pb, pc, t, u, v));
    assert(std::fabs(t - 0.5f) < 1e-5f && std::fabs(u - 0.25f) < 1e-5f && std::fabs(v - 0.25f) < 1e-5f);
    // From the other side too (a pane is seen from the street and from the room).
    assert(WG::SegmentTriangle({0.25f, 0.25f, 1.0f}, {0.25f, 0.25f, -1.0f}, pa, pb, pc, t, u, v));
    // Short of the pane, beside it, and parallel to it: no hit.
    assert(!WG::SegmentTriangle({0.25f, 0.25f, -1.0f}, {0.25f, 0.25f, -0.1f}, pa, pb, pc, t, u, v));
    assert(!WG::SegmentTriangle({0.9f, 0.9f, -1.0f}, {0.9f, 0.9f, 1.0f}, pa, pb, pc, t, u, v));
    assert(!WG::SegmentTriangle({0.1f, 0.1f, 0.5f}, {0.5f, 0.1f, 0.5f}, pa, pb, pc, t, u, v));
    assert(WG::InsideSphere({0.3f, 0, 0}, {0, 0, 0}, 0.6f, 0.85f));
    assert(!WG::InsideSphere({0.55f, 0, 0}, {0, 0, 0}, 0.6f, 0.85f)); // the edge still has glass

    float n = 0, k = 0;
    assert(ParseFresnel("#(ai,64,64,1)fresnel(1.3,7)", n, k) && std::fabs(n - 1.3f) < 1e-5f &&
           std::fabs(k - 7.0f) < 1e-5f);
    assert(!ParseFresnel("#(ai,64,64,1)fresnelGlass()", n, k));
    return 0;
}
