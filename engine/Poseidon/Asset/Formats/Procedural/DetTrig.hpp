// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// GROVE-INGAME-GEN determinism: sin/cos for the forest-block and single-tree rebuild that give the same bits on every
// machine. std::sin/std::cos come from the C runtime, and MSVC's UCRT picks its code path by CPU (FMA3/AVX2), glibc
// another algorithm again, so the per-tree yaw, lean and crown shift could differ in the last bit between players.
// Range reduction and the kernels (musl's __sindf / __cosdf coefficients, |error| < 1 ulp of float for the
// arguments used here: |x| < 1e5) run in double with plain + - * only, contraction to FMA switched off.

#if defined(__clang__)
#pragma clang fp contract(off)
#endif

namespace Poseidon::Asset::Formats::Procedural::DetTrig
{
namespace Detail
{
inline double SinKernel(double x) // |x| <= pi/4
{
    const double S1 = -0x15555554cbac77.0p-55, S2 = 0x111110896efbb2.0p-59, S3 = -0x1a00f9e2cae774.0p-65,
                 S4 = 0x16cd878c3b46a7.0p-71;
    const double z = x * x, w = z * z, r = S3 + z * S4, s = z * x;
    return (x + s * (S1 + z * S2)) + s * w * r;
}
inline double CosKernel(double x) // |x| <= pi/4
{
    const double C0 = -0x1ffffffd0c5e81.0p-54, C1 = 0x155553e1053a42.0p-57, C2 = -0x16c087e80f1e27.0p-62,
                 C3 = 0x199342e0ee5069.0p-68;
    const double z = x * x, w = z * z, r = C2 + z * C3;
    return ((1.0 + z * C0) + w * C1) + (w * z) * r;
}
/// x = k * pi/2 + r, |r| <= ~pi/4 (Cody-Waite in double: exact for k well below 2^20).
inline int Reduce(double x, double& r)
{
    const double invPio2 = 6.36619772367581382433e-01, pio2Hi = 1.57079632673412561417e+00,
                 pio2Lo = 6.07710050650619224932e-11;
    const double fk = x * invPio2;
    const double kd = fk < 0.0 ? static_cast<double>(static_cast<long long>(fk - 0.5))
                               : static_cast<double>(static_cast<long long>(fk + 0.5));
    r = (x - kd * pio2Hi) - kd * pio2Lo;
    return static_cast<int>(static_cast<long long>(kd) & 3);
}
} // namespace Detail

inline float Sin(float xf)
{
    double r;
    switch (Detail::Reduce(static_cast<double>(xf), r))
    {
    case 0: return static_cast<float>(Detail::SinKernel(r));
    case 1: return static_cast<float>(Detail::CosKernel(r));
    case 2: return static_cast<float>(-Detail::SinKernel(r));
    default: return static_cast<float>(-Detail::CosKernel(r));
    }
}

inline float Cos(float xf)
{
    double r;
    switch (Detail::Reduce(static_cast<double>(xf), r))
    {
    case 0: return static_cast<float>(Detail::CosKernel(r));
    case 1: return static_cast<float>(-Detail::SinKernel(r));
    case 2: return static_cast<float>(-Detail::CosKernel(r));
    default: return static_cast<float>(Detail::SinKernel(r));
    }
}
} // namespace Poseidon::Asset::Formats::Procedural::DetTrig
