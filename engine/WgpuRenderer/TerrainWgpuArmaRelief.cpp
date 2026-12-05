// SPDX-License-Identifier: GPL-3.0-or-later
#include "TerrainWgpuArmaRelief.hpp"
#include "TextureWgpu.hpp"
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace Poseidon
{
namespace
{
using Cf = std::complex<float>;

// in-place iterative radix-2 FFT of n (a power of two) values spaced `stride` apart
void Fft(Cf* a, int n, int stride, bool inverse)
{
    for (int i = 1, j = 0; i < n; ++i)
    {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j)
            std::swap(a[size_t(i) * stride], a[size_t(j) * stride]);
    }
    for (int len = 2; len <= n; len <<= 1)
    {
        const double ang = 2.0 * 3.14159265358979323846 / len * (inverse ? 1.0 : -1.0);
        const Cf wl(float(std::cos(ang)), float(std::sin(ang)));
        for (int i = 0; i < n; i += len)
        {
            Cf w(1.0f, 0.0f);
            for (int k = 0; k < len / 2; ++k)
            {
                Cf& u = a[size_t(i + k) * stride];
                Cf& v = a[size_t(i + k + len / 2) * stride];
                const Cf t = v * w;
                v = u - t;
                u = u + t;
                w *= wl;
            }
        }
    }
}

void Fft2(std::vector<Cf>& a, int w, int h, bool inverse)
{
    for (int y = 0; y < h; ++y)
        Fft(&a[size_t(y) * w], w, 1, inverse);
    for (int x = 0; x < w; ++x)
        Fft(&a[size_t(x)], h, w, inverse);
}

bool PowerOfTwo(int v) { return v > 0 && (v & (v - 1)) == 0; }

struct Px
{
    float r, g, b, a;
};

Px Unpack(uint32_t c)
{
    return {float((c >> 16) & 255u) / 255.0f, float((c >> 8) & 255u) / 255.0f, float(c & 255u) / 255.0f,
            float((c >> 24) & 255u) / 255.0f};
}

float Corr(const std::vector<float>& a, const std::vector<float>& b)
{
    const size_t n = a.size();
    double ma = 0, mb = 0;
    for (size_t i = 0; i < n; ++i)
    {
        ma += a[i];
        mb += b[i];
    }
    ma /= double(n);
    mb /= double(n);
    double sab = 0, saa = 0, sbb = 0;
    for (size_t i = 0; i < n; ++i)
    {
        const double da = a[i] - ma, db = b[i] - mb;
        sab += da * db;
        saa += da * da;
        sbb += db * db;
    }
    return saa > 0 && sbb > 0 ? float(sab / std::sqrt(saa * sbb)) : 0.0f;
}

DecodedImage Pack(const std::vector<uint32_t>& px, int w, int h, const std::vector<float>& height)
{
    DecodedImage out;
    out.width = w;
    out.height = h;
    out.rgba.resize(size_t(w) * h * 4);
    for (size_t i = 0; i < size_t(w) * h; ++i)
    {
        const uint32_t c = px[i];
        out.rgba[i * 4 + 0] = uint8_t(std::clamp(height[i] * 255.0f + 0.5f, 0.0f, 255.0f));
        out.rgba[i * 4 + 1] = uint8_t((c >> 8) & 255u);
        out.rgba[i * 4 + 2] = uint8_t(c & 255u);
        out.rgba[i * 4 + 3] = uint8_t((c >> 24) & 255u);
    }
    return out;
}

// Frankot-Chellappa: the periodic height whose gradient is closest to the normal's, with the slowest
// undulations (under 3 periods per image) faded out so the relief is the surface's grain, not a tilt.
// Normalised to mean 0.5 and standard deviation 0.15 -- the spread the Arma 3 `_nopx` heights author.
std::vector<float> Integrate(const std::vector<uint32_t>& px, int w, int h)
{
    const size_t n = size_t(w) * h;
    std::vector<Cf> p(n), q(n);
    for (size_t i = 0; i < n; ++i)
    {
        const Px c = Unpack(px[i]);
        const float x = c.a * 2.0f - 1.0f, y = c.g * 2.0f - 1.0f;
        const float z = std::sqrt(std::max(1.0f - x * x - y * y, 0.05f));
        // Arma 3's sign (census): d(height)/dx follows +X, d(height)/d(row) follows -Y
        p[i] = Cf(x / z, 0.0f);
        q[i] = Cf(-y / z, 0.0f);
    }
    Fft2(p, w, h, false);
    Fft2(q, w, h, false);
    const float tau = 6.2831853f;
    for (int ky = 0; ky < h; ++ky)
        for (int kx = 0; kx < w; ++kx)
        {
            const size_t i = size_t(ky) * w + kx;
            const float fx = float(kx <= w / 2 ? kx : kx - w), fy = float(ky <= h / 2 ? ky : ky - h);
            const float wx = tau * fx / float(w), wy = tau * fy / float(h);
            const float den = wx * wx + wy * wy;
            if (den <= 0.0f)
            {
                p[i] = Cf(0.0f, 0.0f);
                continue;
            }
            const float cycles = std::sqrt(fx * fx + fy * fy);
            const float keep = 1.0f - std::exp(-(cycles / 3.0f) * (cycles / 3.0f));
            // (-i wx P - i wy Q) / |w|^2
            p[i] = (p[i] * Cf(0.0f, -wx) + q[i] * Cf(0.0f, -wy)) * (keep / den);
        }
    Fft2(p, w, h, true);
    std::vector<float> z(n);
    double mean = 0;
    for (size_t i = 0; i < n; ++i)
    {
        z[i] = p[i].real();
        mean += z[i];
    }
    mean /= double(n);
    double var = 0;
    for (size_t i = 0; i < n; ++i)
        var += (z[i] - mean) * (z[i] - mean);
    const float sd = float(std::sqrt(var / double(n)));
    const float k = sd > 1e-9f ? 0.15f / sd : 0.0f;
    for (size_t i = 0; i < n; ++i)
        z[i] = std::clamp(0.5f + (z[i] - float(mean)) * k, 0.0f, 1.0f);
    return z;
}
} // namespace

bool ArmaRelief::Enabled()
{
    static const bool on = []
    {
        const char* v = std::getenv("WGR_ARMA_GROUND_POM");
        return !(v != nullptr && std::strcmp(v, "0") == 0);
    }();
    return on;
}

const char* ArmaRelief::Name(Verdict v)
{
    switch (v)
    {
    case Verdict::Authored: return "authored";
    case Verdict::Inverted: return "inverted";
    case Verdict::Derived: return "derived";
    default: return "unreadable";
    }
}

DecodedImage ArmaRelief::Prepare(const Texture* normal, Verdict& verdict, float& slope)
{
    verdict = Verdict::Unreadable;
    slope = 0.0f;
    const auto* t = static_cast<const TextureWgpu*>(normal);
    std::vector<uint32_t> px;
    int w = 0, h = 0;
    // measured on a <= 512 mip: the census resolution, and cheap
    if (t == nullptr || !t->DecodeSmallMipArgb(512, px, w, h) || w < 8 || h < 8)
        return {};
    const size_t n = size_t(w) * h;
    std::vector<float> red(n), dx(n), nx(n);
    double mean = 0;
    for (size_t i = 0; i < n; ++i)
    {
        const Px c = Unpack(px[i]);
        red[i] = c.r;
        nx[i] = c.a;
        mean += c.r;
    }
    mean /= double(n);
    double var = 0;
    for (size_t i = 0; i < n; ++i)
        var += (red[i] - mean) * (red[i] - mean);
    const float sd = float(std::sqrt(var / double(n)));
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            dx[size_t(y) * w + x] = red[size_t(y) * w + (x + 1) % w] - red[size_t(y) * w + (x + w - 1) % w];
    slope = sd >= 0.004f ? Corr(dx, nx) : 0.0f;

    if (sd >= 0.004f && slope >= -0.15f)
    {
        verdict = Verdict::Authored;
        return {};
    }
    // the full image for a replacement (capped at 2048: the integration's cost grows with it)
    if (!t->DecodeSmallMipArgb(2048, px, w, h) || !PowerOfTwo(w) || !PowerOfTwo(h))
        return {};
    std::vector<float> height(size_t(w) * h);
    if (sd >= 0.004f)
    {
        verdict = Verdict::Inverted;
        for (size_t i = 0; i < height.size(); ++i)
            height[i] = 1.0f - float((px[i] >> 16) & 255u) / 255.0f;
    }
    else
    {
        verdict = Verdict::Derived;
        height = Integrate(px, w, h);
    }
    return Pack(px, w, h, height);
}
} // namespace Poseidon
