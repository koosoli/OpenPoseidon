// TUNNEL-GRADE (owner 18.11.): load the colour LUT of the underground grade (SQF setTunnelGrade,
// Engine::SetTunnelGrade; start files: WGR_TUNNEL_GRADE_LUT_FILE) and hand it to the renderer.
//
// The LUT is Unreal's strip -- 256 x 16 RGBA, 16 slices along blue, x inside a slice = red,
// y = green (e.g. T_LUT_Grading exported as TGA). The renderer builds the 16^3 volume from it
// (tunnel_grade.rs) and blends it into the tonemap resolve below the ground only. The file stays on
// the player's PC; nothing of it is shipped.
//
// A relative path is tried against the working directory and up to three folders above it, because
// the start files run the game from a `bin\` folder below the game folder.

#include "EngineWgpu.hpp"

#include <Poseidon/Foundation/Framework/Log.hpp>

#include <stb_image.h>

#include <string>

namespace Poseidon
{

bool EngineWgpu::SetTunnelGradeLut(const char* path)
{
    if (path == nullptr || path[0] == '\0')
    {
        wgr_set_tunnel_grade_lut(nullptr, 0, 0);
        return true;
    }
    std::string given = path;
#ifndef _WIN32
    for (char& c : given)
        if (c == '\\')
            c = '/';
    const char* sep = "/";
#else
    const char* sep = "\\";
#endif
    const bool absolute = given[0] == '/' || given[0] == '\\' || (given.size() > 1 && given[1] == ':');
    std::string tried;
    for (int up = 0; up < (absolute ? 1 : 4); ++up)
    {
        std::string candidate;
        for (int i = 0; i < up; ++i)
            candidate += std::string("..") + sep;
        candidate += given;
        int w = 0, h = 0, channels = 0;
        stbi_uc* rgba = stbi_load(candidate.c_str(), &w, &h, &channels, 4);
        if (!rgba)
        {
            tried += (tried.empty() ? "" : ", ") + candidate;
            continue;
        }
        const uint32_t ok = wgr_set_tunnel_grade_lut(rgba, static_cast<uint32_t>(w), static_cast<uint32_t>(h));
        stbi_image_free(rgba);
        if (ok == 0)
        {
            LOG_WARN(Graphics, "TUNNEL-GRADE: {} is {}x{}, expected Unreal's 256x16 LUT strip -- no LUT",
                     candidate, w, h);
            wgr_set_tunnel_grade_lut(nullptr, 0, 0); // a failed request must not keep an older LUT
            return false;
        }
        LOG_INFO(Graphics, "TUNNEL-GRADE: LUT {} ({}x{}) loaded", candidate, w, h);
        return true;
    }
    LOG_WARN(Graphics, "TUNNEL-GRADE: LUT file not found or unreadable (tried {}) -- no LUT", tried);
    wgr_set_tunnel_grade_lut(nullptr, 0, 0); // a failed request must not keep an older LUT
    return false;
}

} // namespace Poseidon
