#pragma once
// Physical glare: per-band weights for a sum-of-Gaussians approximation of the
// Fraunhofer (Airy) diffraction PSF of a circular aperture.
//
// Model: each preview pixel is one sensor pixel of pitch kGlarePixelPitchUm.
// The Airy pattern of an f/N lens at wavelength lambda puts a fraction
//     Eout(r) = J0(v)^2 + J1(v)^2,   v = pi * r / (lambda * N)
// of its energy outside radius r (Rayleigh's encircled-energy result).
// Band k stands for the annulus [R_k, 2 R_k], R_k = kGlareR0Px * 2^k, and gets
// exactly the energy the Airy pattern puts there; the last band also takes the
// tail beyond it, and the core inside R_0 stays sharp. So the weights plus the
// kept fraction sum to 1 per channel: glare moves light, it never adds any.
// Per channel the energy is averaged over a wavelength band, so red spreads
// further than blue (dispersion).
//
// GT7 (SIGGRAPH 2025) also fits Gaussians to a Fraunhofer PSF, but its
// hand-calibrated weights are not published; these are derived, not copied.

#include <algorithm>
#include <cmath>

namespace Glare {

constexpr int kBands = 6;
constexpr float kGlarePixelPitchUm = 6.0f; // full-frame 24 MP class sensor
constexpr float kGlareR0Px = 1.5f;
// A 2D Gaussian with mean radius 1.386 R (the energy-weighted mean radius of a
// 1/r^3 intensity tail over [R, 2R]) has sigma = 1.386 R / sqrt(pi/2).
constexpr float kSigmaPerR = 1.1060f;

struct Bands {
    float sigmaPx[kBands] = {};    // target Gaussian sigma, full-res pixels
    float levelSigma[kBands] = {}; // blur sigma to run at pyramid level k+1, in that level's pixels
    float weight[kBands][3] = {};  // energy fraction per band, RGB
    float keep[3] = {1.0f, 1.0f, 1.0f}; // energy left in the sharp core, RGB
};

// Fraction of an Airy pattern's energy outside radius rUm.
inline double airyEnergyOutside(double rUm, double lambdaUm, double fNumber)
{
    if (rUm <= 0.0) return 1.0;
    const double v = 3.14159265358979323846 * rUm / (lambdaUm * fNumber);
    const double j0 = std::cyl_bessel_j(0.0, v);
    const double j1 = std::cyl_bessel_j(1.0, v);
    return std::clamp(j0 * j0 + j1 * j1, 0.0, 1.0);
}

// Wavelength band (nm) each channel averages over.
inline void channelBand(int c, double& lo, double& hi)
{
    static const double kLo[3] = {580.0, 495.0, 420.0};
    static const double kHi[3] = {680.0, 590.0, 495.0};
    lo = kLo[c]; hi = kHi[c];
}

inline double channelEnergyOutside(double rPx, int c, double fNumber, double pitchUm)
{
    double lo, hi;
    channelBand(c, lo, hi);
    constexpr int kSamples = 9;
    double sum = 0.0;
    for (int i = 0; i < kSamples; ++i) {
        const double lambdaNm = lo + (hi - lo) * (i + 0.5) / kSamples;
        sum += airyEnergyOutside(rPx * pitchUm, lambdaNm * 1e-3, fNumber);
    }
    return sum / kSamples;
}

// Variance (full-res px^2, per axis) the pyramid adds to a band blurred at
// level L: 2x2 box downsamples on the way down, bilinear upsamples on the way
// back up to full resolution.
inline double pyramidVariance(int level)
{
    const double p4 = std::pow(4.0, level);
    return (p4 - 1.0) / 12.0 + (4.0 * p4 - 4.0) / 18.0;
}

inline Bands computeBands(float fNumber, float pitchUm = kGlarePixelPitchUm)
{
    Bands b;
    const double N = std::clamp(double(fNumber), 1.0, 64.0);
    for (int c = 0; c < 3; ++c) {
        double used = 0.0;
        for (int k = 0; k < kBands; ++k) {
            const double r0 = kGlareR0Px * std::ldexp(1.0, k);
            const double eIn = channelEnergyOutside(r0, c, N, pitchUm);
            const double eOut = (k == kBands - 1) ? 0.0 : channelEnergyOutside(2.0 * r0, c, N, pitchUm);
            const double w = std::max(0.0, eIn - eOut);
            b.weight[k][c] = float(w);
            used += w;
        }
        b.keep[c] = float(1.0 - used);
    }
    for (int k = 0; k < kBands; ++k) {
        const double sigma = kSigmaPerR * kGlareR0Px * std::ldexp(1.0, k);
        b.sigmaPx[k] = float(sigma);
        const int level = k + 1;
        const double rest = std::max(sigma * sigma - pyramidVariance(level), 0.09 * std::pow(4.0, level));
        b.levelSigma[k] = float(std::sqrt(rest) / std::ldexp(1.0, level));
    }
    return b;
}

} // namespace Glare
