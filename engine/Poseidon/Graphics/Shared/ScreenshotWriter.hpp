#pragma once
#include <Poseidon/Graphics/Shared/PNGWriter.hpp>
#include <Poseidon/Graphics/Shared/BMPWriter.hpp>
#include <cstring>
#include <string>
#include <vector>
#include <algorithm>
#include <Poseidon/Foundation/platform.hpp>

namespace Poseidon
{
namespace ScreenshotWriter
{

// VFX-VIDEO: options set by triCaptureFrames while it records and reset afterwards.
// downscale N > 1 box-filters the picture to 1/N of its size before it is written;
// jpgQuality applies to .jpg paths. Defaults leave every other screenshot unchanged.
struct CaptureOptions
{
    int downscale = 1;
    int jpgQuality = 90;
};
inline CaptureOptions& Options()
{
    static CaptureOptions options;
    return options;
}

// Box-filter top-down RGB by an integer factor (edge pixels that do not fill a block are dropped).
inline std::vector<uint8_t> DownscaleRGB(int& w, int& h, const uint8_t* rgb, int factor)
{
    const int ow = w / factor, oh = h / factor;
    std::vector<uint8_t> out(static_cast<size_t>(ow) * oh * 3);
    const int area = factor * factor;
    for (int y = 0; y < oh; y++)
        for (int x = 0; x < ow; x++)
            for (int c = 0; c < 3; c++)
            {
                int sum = 0;
                for (int dy = 0; dy < factor; dy++)
                {
                    const uint8_t* row = rgb + (static_cast<size_t>(y * factor + dy) * w + x * factor) * 3 + c;
                    for (int dx = 0; dx < factor; dx++)
                        sum += row[dx * 3];
                }
                out[(static_cast<size_t>(y) * ow + x) * 3 + c] = static_cast<uint8_t>((sum + area / 2) / area);
            }
    w = ow;
    h = oh;
    return out;
}

// Write screenshot in format determined by file extension.
// Input: top-down RGB (row 0 = top of image, standard D3D convention).
// .png  → PNG only
// .bmp  → BMP only
// .jpg  → JPEG only (VFX-VIDEO, quality from Options())
// other/none → both PNG and BMP (base path + .png / .bmp)
inline void WriteRGB(const char* path, int w, int h, const uint8_t* rgb)
{
    std::vector<uint8_t> scaled;
    const int factor = Options().downscale;
    if (factor > 1 && w / factor > 0 && h / factor > 0)
    {
        scaled = DownscaleRGB(w, h, rgb, factor);
        rgb = scaled.data();
    }
    const char* ext = strrchr(path, '.');
    const char* lastSep = strrchr(path, '/');
    const char* lastBSep = strrchr(path, '\\');
    if (lastSep && ext < lastSep)
        ext = nullptr;
    if (lastBSep && ext < lastBSep)
        ext = nullptr;

    auto writePNG = [&](const char* p) { PNGWriter::WriteRGB(p, w, h, rgb); };

    // BMPWriter expects bottom-up row order; flip top-down input
    auto writeBMP = [&](const char* p)
    {
        int rowBytes = w * 3;
        std::vector<uint8_t> flipped(rgb, rgb + rowBytes * h);
        for (int y = 0; y < h / 2; y++)
        {
            uint8_t* top = flipped.data() + y * rowBytes;
            uint8_t* bot = flipped.data() + (h - 1 - y) * rowBytes;
            std::swap_ranges(top, top + rowBytes, bot);
        }
        BMPWriter::WriteBMP(p, w, h, flipped.data());
    };

    if (ext && _stricmp(ext, ".png") == 0)
    {
        writePNG(path);
    }
    else if (ext && _stricmp(ext, ".bmp") == 0)
    {
        writeBMP(path);
    }
    else if (ext && (_stricmp(ext, ".jpg") == 0 || _stricmp(ext, ".jpeg") == 0))
    {
        PNGWriter::WriteJPG(path, w, h, 3, rgb, Options().jpgQuality);
    }
    else
    {
        std::string base(path);
        writePNG((base + ".png").c_str());
        writeBMP((base + ".bmp").c_str());
    }
}

} // namespace ScreenshotWriter

} // namespace Poseidon
