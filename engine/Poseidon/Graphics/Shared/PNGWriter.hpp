#pragma once
#include <cstdint>
#include <string>

namespace Poseidon
{
namespace PNGWriter
{

bool WritePNG(const char* path, int w, int h, int channels, const uint8_t* pixels);

// VFX-VIDEO: baseline JPEG (stb), quality 1..100. Used by triCaptureFrames to keep frame
// sequences small; nothing else writes JPEG.
bool WriteJPG(const char* path, int w, int h, int channels, const uint8_t* pixels, int quality);

// RGBA convenience
inline bool WriteRGBA(const char* path, int w, int h, const uint8_t* rgba)
{
    return WritePNG(path, w, h, 4, rgba);
}

// RGB convenience
inline bool WriteRGB(const char* path, int w, int h, const uint8_t* rgb)
{
    return WritePNG(path, w, h, 3, rgb);
}

} // namespace PNGWriter

} // namespace Poseidon
