#pragma once

// The free-fly readout the Game tab shows and copies, and its parser (header-only, unit-tested in
// tests/unit/engine/Poseidon/Dev/Debug/test_freefly_pose_string.cpp).
//
// The owner copies this line and sends it to us. The old line carried only the pose:
//     freefly [5018.82, 12033.21, 49.45]  az 254.7  el -74.5  (active)
// which cannot be reproduced without knowing the map and the time. The new line adds them as
// '|'-separated sections after the pose:
//     freefly Everon(eden) [5018.82, 12033.21, 49.45] az 254.7 el -74.5 | 1985-06-12 14:30
//         | overcast 0.30 fog 0.10 rain 0.00 | type native | 1cb4ca5
// Optional sections: `lat 38.722300 lon -9.139340` (whole-world Earth), `mod <paths>` (the --mod
// list), `type native|testworld <file>|reforger <name>|earth`, and the build's short git sha last.
//
// The parser takes either form, so an old string still pastes. Order inside the brackets is X, Z,
// ALTITUDE -- the order the readout prints and --test-world-freefly takes. Nothing before '[' is
// read as a number, so a world name with digits in it cannot shift the pose.
//
// scripts/Capture-FreeflyString.ps1 parses the same line to relaunch the pose; keep the two in step.

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>

namespace Poseidon::Dev
{
struct FreeflyPoseString
{
    std::string label = "freefly";
    std::string world;      // display name, "Everon"; may be empty
    std::string worldClass; // CfgWorlds class / mission suffix, "eden"; may be empty
    double x = 0, z = 0, altitude = 0;
    double azimuth = 0, elevation = 0;
    bool hasDate = false;
    int year = 0, month = 0, day = 0, hour = 0, minute = 0;
    bool hasGeo = false;
    double latitude = 0, longitude = 0;
    bool hasWeather = false;
    double overcast = 0, fog = 0, rain = 0;
    std::string worldType; // "native", "testworld stratis.wrp", "reforger Eden", "earth"
    std::string mod;
    std::string build;
    std::string state; // the old "(active)" suffix, kept only when parsed
};

namespace FreeflyPoseDetail
{
inline std::string_view Trim(std::string_view s)
{
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
        s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
        s.remove_suffix(1);
    return s;
}

// Read one number at p (skipping spaces and commas first); false when there is none.
inline bool Number(std::string_view s, size_t& p, double& out)
{
    while (p < s.size() && (s[p] == ' ' || s[p] == ',' || s[p] == '\t'))
        ++p;
    if (p >= s.size())
        return false;
    const std::string tmp(s.substr(p, 40));
    char* end = nullptr;
    out = std::strtod(tmp.c_str(), &end);
    if (end == tmp.c_str())
        return false;
    p += size_t(end - tmp.c_str());
    return true;
}

// The number after the word `key` (a whole word) in s; false when absent.
inline bool Keyed(std::string_view s, std::string_view key, double& out)
{
    for (size_t at = s.find(key); at != std::string_view::npos; at = s.find(key, at + 1))
    {
        const bool startOk = at == 0 || !std::isalpha(static_cast<unsigned char>(s[at - 1]));
        const size_t after = at + key.size();
        const bool endOk = after >= s.size() || !std::isalpha(static_cast<unsigned char>(s[after]));
        if (!startOk || !endOk)
            continue;
        size_t p = after;
        if (Number(s, p, out))
            return true;
    }
    return false;
}

inline bool IsHexToken(std::string_view s)
{
    if (s.size() < 7 || s.size() > 40)
        return false;
    for (const char c : s)
        if (!std::isxdigit(static_cast<unsigned char>(c)))
            return false;
    return true;
}
} // namespace FreeflyPoseDetail

/// Format the readout. `precision` is the number of decimals for the position (the panel's slider).
inline std::string FormatFreeflyPoseString(const FreeflyPoseString& pose, int precision = 2)
{
    char buf[256];
    std::string out = pose.label.empty() ? std::string("freefly") : pose.label;
    if (!pose.world.empty() || !pose.worldClass.empty())
    {
        out += ' ';
        if (pose.world.empty() || pose.world == pose.worldClass)
            out += pose.worldClass.empty() ? pose.world : pose.worldClass;
        else if (pose.worldClass.empty())
            out += pose.world;
        else
            out += pose.world + "(" + pose.worldClass + ")";
    }
    std::snprintf(buf, sizeof(buf), " [%.*f, %.*f, %.*f] az %.1f el %.1f", precision, pose.x, precision, pose.z,
                  precision, pose.altitude, pose.azimuth, pose.elevation);
    out += buf;
    if (pose.hasDate)
    {
        std::snprintf(buf, sizeof(buf), " | %04d-%02d-%02d %02d:%02d", pose.year, pose.month, pose.day, pose.hour,
                      pose.minute);
        out += buf;
    }
    if (pose.hasGeo)
    {
        std::snprintf(buf, sizeof(buf), " | lat %.6f lon %.6f", pose.latitude, pose.longitude);
        out += buf;
    }
    if (pose.hasWeather)
    {
        std::snprintf(buf, sizeof(buf), " | overcast %.2f fog %.2f rain %.2f", pose.overcast, pose.fog, pose.rain);
        out += buf;
    }
    if (!pose.worldType.empty())
        out += " | type " + pose.worldType;
    if (!pose.mod.empty())
        out += " | mod " + pose.mod;
    if (!pose.build.empty())
        out += " | " + pose.build;
    return out;
}

/// Parse a readout, old or new. nullopt when the text has no `[x, z, alt]` with az/el after it --
/// callers then fall back to reading bare numbers (ParseZeusGoto) or GPS coordinates.
inline std::optional<FreeflyPoseString> ParseFreeflyPoseString(std::string_view text)
{
    using namespace FreeflyPoseDetail;
    const size_t open = text.find('[');
    const size_t close = open == std::string_view::npos ? open : text.find(']', open);
    if (close == std::string_view::npos)
        return std::nullopt;

    FreeflyPoseString pose;
    // Head: label, then the world ("Everon(eden)", "eden", "Malden 2035(mal35)"), all optional.
    std::string_view head = Trim(text.substr(0, open));
    if (!head.empty())
    {
        size_t space = 0;
        while (space < head.size() && !std::isspace(static_cast<unsigned char>(head[space])))
            ++space;
        pose.label = std::string(head.substr(0, space));
        std::string_view world = Trim(head.substr(space));
        if (!world.empty() && world.back() == ')')
        {
            const size_t paren = world.rfind('(');
            if (paren != std::string_view::npos)
            {
                pose.worldClass = std::string(Trim(world.substr(paren + 1, world.size() - paren - 2)));
                world = Trim(world.substr(0, paren));
            }
        }
        pose.world = std::string(world);
        if (pose.worldClass.empty())
            pose.worldClass = pose.world;
        if (pose.world.empty())
            pose.world = pose.worldClass;
    }

    const std::string_view inside = text.substr(open + 1, close - open - 1);
    size_t p = 0;
    if (!Number(inside, p, pose.x) || !Number(inside, p, pose.z) || !Number(inside, p, pose.altitude))
        return std::nullopt;

    // After the bracket: "az A el E" then the sections.
    const std::string_view rest = text.substr(close + 1);
    const size_t bar = rest.find('|');
    const std::string_view orientation = rest.substr(0, bar);
    if (!Keyed(orientation, "az", pose.azimuth) || !Keyed(orientation, "el", pose.elevation))
        return std::nullopt;
    if (const size_t paren = orientation.find('('); paren != std::string_view::npos)
    {
        const size_t end = orientation.find(')', paren);
        if (end != std::string_view::npos)
            pose.state = std::string(orientation.substr(paren + 1, end - paren - 1));
    }

    for (size_t from = bar; from != std::string_view::npos;)
    {
        const size_t next = rest.find('|', from + 1);
        const std::string_view section =
            Trim(rest.substr(from + 1, next == std::string_view::npos ? std::string_view::npos : next - from - 1));
        from = next;
        if (section.empty())
            continue;
        int y = 0, mo = 0, d = 0, h = 0, mi = 0;
        double a = 0, b = 0;
        if (std::sscanf(std::string(section).c_str(), "%d-%d-%d %d:%d", &y, &mo, &d, &h, &mi) == 5 && mo >= 1 &&
            mo <= 12 && d >= 1 && d <= 31 && h >= 0 && h <= 24 && mi >= 0 && mi < 60)
        {
            pose.hasDate = true;
            pose.year = y, pose.month = mo, pose.day = d, pose.hour = h, pose.minute = mi;
        }
        else if (Keyed(section, "lat", a) && Keyed(section, "lon", b))
        {
            pose.hasGeo = true;
            pose.latitude = a, pose.longitude = b;
        }
        else if (Keyed(section, "overcast", a))
        {
            pose.hasWeather = true;
            pose.overcast = a;
            Keyed(section, "fog", pose.fog);
            Keyed(section, "rain", pose.rain);
        }
        else if (section.substr(0, 5) == "type ")
            pose.worldType = std::string(Trim(section.substr(5)));
        else if (section.substr(0, 4) == "mod ")
            pose.mod = std::string(Trim(section.substr(4)));
        else if (section.substr(0, 6) == "build ")
            pose.build = std::string(Trim(section.substr(6)));
        else if (IsHexToken(section))
            pose.build = std::string(section);
    }
    return pose;
}
/// What the Zeus tab's "Go to coordinates" box makes of a paste (DebugOverlay.cpp GoToZeusCoordinates):
/// the freefly readout, old or new, or bare numbers `X Z [ALT [AZ EL]]` (a log line, the
/// --test-world-freefly arguments). `count` is how many of x, z, altitude, azimuth, elevation were given.
struct ZeusGotoText
{
    double x = 0, z = 0, altitude = 0, azimuth = 0, elevation = 0;
    int count = 0;
    std::optional<FreeflyPoseString> readout; // set when the paste was a readout
};

inline ZeusGotoText ParseZeusGotoText(std::string_view text)
{
    ZeusGotoText out;
    if (auto readout = ParseFreeflyPoseString(text))
    {
        out.x = readout->x, out.z = readout->z, out.altitude = readout->altitude;
        out.azimuth = readout->azimuth, out.elevation = readout->elevation;
        out.count = 5;
        out.readout = std::move(readout);
        return out;
    }
    // Bare numbers. A leading sign belongs to its number; anything else non-numeric ends one.
    double values[5] = {};
    size_t p = 0;
    while (p < text.size() && out.count < 5)
    {
        const char c = text[p];
        const char n = p + 1 < text.size() ? text[p + 1] : 0;
        const bool numeric = (c >= '0' && c <= '9') || c == '.' ||
                             ((c == '-' || c == '+') && ((n >= '0' && n <= '9') || n == '.'));
        size_t at = p;
        double v = 0;
        if (!numeric || !FreeflyPoseDetail::Number(text, at, v) || at == p)
        {
            ++p;
            continue;
        }
        values[out.count++] = v;
        p = at;
    }
    out.x = values[0], out.z = values[1], out.altitude = values[2], out.azimuth = values[3], out.elevation = values[4];
    return out;
}

/// Empty when the paste may be flown to on the loaded world; otherwise the message to show instead
/// of moving. A readout names its map, and a pose from another map is a place that does not exist
/// here -- teleporting there silently is exactly the wrong-place view this format exists to prevent.
/// Bare numbers and an old readout name no map, so they are always taken.
inline std::string ZeusGotoWorldRefusal(const ZeusGotoText& paste, std::string_view loadedWorldClass, bool earthLoaded)
{
    if (!paste.readout)
        return {};
    const FreeflyPoseString& r = *paste.readout;
    char buf[320];
    if (r.hasGeo)
    {
        if (earthLoaded)
            return {};
        std::snprintf(buf, sizeof(buf),
                      "Not moved: that pose is on Earth (lat %.6f lon %.6f); start the whole-world Earth to go there.",
                      r.latitude, r.longitude);
        return buf;
    }
    if (r.worldClass.empty())
        return {};
    bool same = r.worldClass.size() == loadedWorldClass.size() && !earthLoaded;
    for (size_t i = 0; same && i < loadedWorldClass.size(); ++i)
        same = std::tolower(static_cast<unsigned char>(r.worldClass[i])) ==
               std::tolower(static_cast<unsigned char>(loadedWorldClass[i]));
    if (same)
        return {};
    const std::string here = earthLoaded ? std::string("Earth") : std::string(loadedWorldClass);
    std::snprintf(buf, sizeof(buf),
                  "Not moved: that pose is from %s (%s), but the loaded map is %s. Load %s first, or paste only the "
                  "numbers to force it.",
                  r.world.c_str(), r.worldClass.c_str(), here.empty() ? "none" : here.c_str(), r.worldClass.c_str());
    return buf;
}

} // namespace Poseidon::Dev
