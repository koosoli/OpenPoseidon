// SPDX-License-Identifier: GPL-3.0-or-later
#include <Poseidon/Foundation/PoseidonPCH.hpp>
#include <Poseidon/AI/VisionModes.hpp>
#include <Poseidon/IO/ParamFile/ParamFile.hpp>
#include <Poseidon/World/Scene/ThermalModel.hpp>

#include <cctype>
#include <cmath>
#include <cstdlib>
#include <string>

namespace Poseidon::VisionModes
{
namespace
{
Step s_current = Step::Normal;
bool s_ownsThermal = false;

std::string Lower(const char* s)
{
    std::string r = s ? s : "";
    for (char& c : r)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return r;
}

struct Found
{
    bool visionNV = false, visionTi = false, hasThermalMode = false, white = false, black = false;
};

void Scan(const ParamEntry& cls, Found& f, int depth)
{
    if (const ParamEntry* vm = cls.FindEntryNoInheritance("visionMode"); vm && vm->IsArray())
    {
        for (int i = 0; i < vm->GetSize(); i++)
        {
            const std::string n = Lower((const char*)(RStringB)(*vm)[i]);
            if (n == "nvg")
                f.visionNV = true;
            else if (n == "ti")
                f.visionTi = true;
        }
    }
    if (const ParamEntry* tm = cls.FindEntryNoInheritance("thermalMode"); tm && tm->IsArray())
    {
        f.hasThermalMode = true;
        for (int i = 0; i < tm->GetSize(); i++)
        {
            const float v = (float)(*tm)[i];
            if (!std::isfinite(v))
                continue;
            // setCamUseTi's convention: even white hot, odd black hot
            if ((static_cast<int>(v) & 1) == 0)
                f.white = true;
            else
                f.black = true;
        }
    }
    if (depth >= 4)
        return;
    const ParamEntry* turrets = cls.FindEntry("Turrets");
    if (!turrets || !turrets->IsClass())
        return;
    for (int i = 0; i < turrets->GetEntryCount(); i++)
    {
        const ParamEntry& t = turrets->GetEntry(i);
        if (t.IsClass())
            Scan(t, f, depth + 1);
    }
}
} // namespace

Capability ParseConfig(const ParamEntry& cls, bool legacyNightVision)
{
    Found f;
    Scan(cls, f, 0);
    Capability c;
    c.nv = legacyNightVision || f.visionNV;
    if (f.visionTi)
    {
        // no thermalMode[] means both polarities
        c.whiteHot = f.hasThermalMode ? f.white : true;
        c.blackHot = f.hasThermalMode ? f.black : true;
    }
    // dev/capture override: OP_VEHICLE_VISION=nv,ti gives every vehicle those modes (stock OFP has no thermal)
    if (const char* force = std::getenv("OP_VEHICLE_VISION"))
    {
        const std::string v = Lower(force);
        c.nv = c.nv || v.find("nv") != std::string::npos;
        if (v.find("ti") != std::string::npos)
            c.whiteHot = c.blackHot = true;
    }
    return c;
}

Step Next(const Capability& cap, Step current)
{
    static const Step order[] = {Step::Normal, Step::NightVision, Step::ThermalWhite, Step::ThermalBlack};
    const auto has = [&](Step s) {
        switch (s)
        {
        case Step::NightVision:
            return cap.nv;
        case Step::ThermalWhite:
            return cap.whiteHot;
        case Step::ThermalBlack:
            return cap.blackHot;
        default:
            return true;
        }
    };
    int idx = static_cast<int>(current);
    for (int n = 0; n < 4; n++)
    {
        idx = (idx + 1) % 4;
        if (has(order[idx]))
            return order[idx];
    }
    return Step::Normal;
}

Step Clamp(const Capability& cap, Step current)
{
    switch (current)
    {
    case Step::NightVision:
        return cap.nv ? current : Step::Normal;
    case Step::ThermalWhite:
        return cap.whiteHot ? current : Step::Normal;
    case Step::ThermalBlack:
        return cap.blackHot ? current : Step::Normal;
    default:
        return Step::Normal;
    }
}

int A2Mode(Step s)
{
    switch (s)
    {
    case Step::NightVision:
        return 1;
    case Step::ThermalWhite:
    case Step::ThermalBlack:
        return 2;
    default:
        return 0;
    }
}

const char* Name(Step s)
{
    switch (s)
    {
    case Step::NightVision:
        return "Night vision";
    case Step::ThermalWhite:
        return "Thermal (white hot)";
    case Step::ThermalBlack:
        return "Thermal (black hot)";
    default:
        return "Normal vision";
    }
}

Step Current() { return s_current; }
void Set(Step s) { s_current = s; }

Step Cycle(const Capability& cap)
{
    s_current = Next(cap, Clamp(cap, s_current));
    return s_current;
}

bool Tick(const Capability* cap)
{
    s_current = cap ? Clamp(*cap, s_current) : Step::Normal;
    const bool thermal = s_current == Step::ThermalWhite || s_current == Step::ThermalBlack;
    if (thermal)
    {
        Thermal::SetViewMode(s_current == Step::ThermalWhite ? 1 : 2);
        s_ownsThermal = true;
    }
    else if (s_ownsThermal)
    {
        // only take the view back that this switch set; a script's setThermalView is left alone
        Thermal::SetViewMode(0);
        s_ownsThermal = false;
    }
    return s_current == Step::NightVision;
}
} // namespace Poseidon::VisionModes
