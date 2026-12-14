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

// Display curve on already-exposed linear colour.
float3 tmCurve(float3 c, int op) {
    if (op == 0) {
        // ACES fitted
        c = (c * (2.51 * c + 0.03)) / (c * (2.43 * c + 0.59) + 0.14);
    } else if (op == 1) {
        // AgX minimal
        float3x3 m = float3x3(
            0.84247906, 0.07843360, 0.07922375,
            0.04232824, 0.87846864, 0.07916613,
            0.04237565, 0.07843360, 0.87914297);
        c = mul(m, max(c, 1e-6));
        c = clamp((log2(c) + 12.47393) / 16.5, 0.0, 1.0);
        float3 x2 = c * c;
        float3 x4 = x2 * x2;
        c = 15.5 * x4 * x2 - 40.14 * x4 * c + 31.96 * x4 - 6.868 * x2 * c + 0.4298 * x2 + 0.1191 * c - 0.00232;
        return clamp(c, 0.0, 1.0);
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

// Exposed linear colour that tmCurve(., op) maps to display value v. Bisection in
// log2 space, all three channels at once; exact for greys, and the display-unit
// colours this is used on are near-grey.
float3 tmInverseCurve(float3 v, int op) {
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
