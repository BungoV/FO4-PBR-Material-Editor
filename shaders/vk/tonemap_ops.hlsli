// Tone mapping shared by the mesh, background, grid and glare shaders.
//
// op 0..4 = ACES, AgX, Reinhard, Linear, GT7: tonemap() returns the display value.
// op >= 8 = HDR target for physical glare: tonemap() returns the exposed linear
//           value, and the glare pass applies curve (op - 8) after the glare.
//           Things drawn in display units (flat/checker/gradient backgrounds,
//           grid, wireframe) go through displayToTarget(), which inverts that
//           curve so the glare pass gives back the same display value.
#ifndef TONEMAP_OPS_HLSLI
#define TONEMAP_OPS_HLSLI

#include "gt7_tonemap.hlsli"

static const int TONEMAP_HDR_OFFSET = 8;

// AgX minimal: inset matrix, then a per-channel curve on log2 of the inset colour.
static const float3x3 AGX_INSET = float3x3(
    0.84247906, 0.07843360, 0.07922375,
    0.04232824, 0.87846864, 0.07916613,
    0.04237565, 0.07843360, 0.87914297);
static const float3x3 AGX_INSET_INV = float3x3(
     1.19687901, -0.09802088, -0.09902975,
    -0.05289685,  1.15190313, -0.09896118,
    -0.05297163, -0.09804345,  1.15107368);

// Per-channel AgX curve on an inset-space colour (each channel independent of the others).
float3 agxCurveInset(float3 y) {
    float3 c = clamp((log2(max(y, 1e-6)) + 12.47393) / 16.5, 0.0, 1.0);
    float3 x2 = c * c;
    float3 x4 = x2 * x2;
    c = 15.5 * x4 * x2 - 40.14 * x4 * c + 31.96 * x4 - 6.868 * x2 * c + 0.4298 * x2 + 0.1191 * c - 0.00232;
    return clamp(c, 0.0, 1.0);
}

// Display curve on already-exposed linear colour.
float3 tmCurve(float3 c, int op) {
    if (op == 0) {
        // ACES fitted
        c = (c * (2.51 * c + 0.03)) / (c * (2.43 * c + 0.59) + 0.14);
    } else if (op == 1) {
        // Shaded light is never negative: that branch is the original AgX. Negative input only
        // comes from tmInverseCurve (saturated display colours outside what light can reach).
        const bool nonNegative = min(c.r, min(c.g, c.b)) >= 0.0;
        return agxCurveInset(nonNegative ? mul(AGX_INSET, max(c, 1e-6)) : mul(AGX_INSET, c));
    } else if (op == 2) {
        c = c / (c + 1.0);
    } else if (op == 4) {
        c = gt7ToneMapSdrLinear(c);
    } else {
        c = clamp(c, 0.0, 1.0);
    }
    return pow(max(c, 0.0), 1.0 / 2.2);
}

float3 tonemap(float3 c, float exposure, int op) {
    c *= exp2(exposure);
    if (op >= TONEMAP_HDR_OFFSET) return max(c, 0.0);
    return tmCurve(c, op);
}

// Exposed linear colour that tmCurve(., op) maps to display value v.
// ACES, Reinhard, Linear: per-channel curves, so a per-channel bisection in log2 space is exact.
// AgX: exact too, by bisecting the per-channel curve in inset space and undoing the inset;
//      saturated colours come back with negative components, which the RGBA16F target keeps.
// GT7: mixes channels through its chroma path; the joint bisection is within 1.5/255 for the
//      grid, wireframe and background colours, but saturated primaries beyond GT7's output gamut
//      (e.g. 0.9, 0.1, 0.1) cannot be reached and come back desaturated.
float3 tmInverseCurve(float3 v, int op) {
    if (op == 1) {
        float3 lo = float3(-12.5, -12.5, -12.5);
        float3 hi = float3(4.1, 4.1, 4.1);
        [loop] for (int i = 0; i < 24; ++i) {
            float3 mid = 0.5 * (lo + hi);
            float3 below = float3(agxCurveInset(exp2(mid)) < v);
            lo = lerp(lo, mid, below);
            hi = lerp(mid, hi, below);
        }
        return mul(AGX_INSET_INV, exp2(0.5 * (lo + hi)));
    }
    float3 lo = float3(-20.0, -20.0, -20.0);
    float3 hi = float3(12.0, 12.0, 12.0);
    [loop] for (int i = 0; i < 26; ++i) {
        float3 mid = 0.5 * (lo + hi);
        float3 below = float3(tmCurve(exp2(mid), op) < v);
        lo = lerp(lo, mid, below);
        hi = lerp(mid, hi, below);
    }
    return exp2(0.5 * (lo + hi)) * float3(v > 0.0);
}

float3 displayToTarget(float3 v, int op) {
    return op >= TONEMAP_HDR_OFFSET ? tmInverseCurve(v, op - TONEMAP_HDR_OFFSET) : v;
}

#endif
