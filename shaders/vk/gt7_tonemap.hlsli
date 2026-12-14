// GT7 Tone Mapping (Polyphony Digital, SIGGRAPH 2025 Physically Based Shading course)
// HLSL port of the sample implementation "gt7_tone_mapping.cpp" v1.0 (2025-08-10), ICtCp UCS variant,
// SDR output. Shared by pbr_mesh / background / pathtrace_rq so every preview path maps identically.
//
// Units follow the paper: scene-linear 1.0 == 100 cd/m^2 (REFERENCE_LUMINANCE). SDR is mapped to a
// 250-nit paper white, then scaled by 100/250 back into sRGB's 1.0 == 100 nits. A scene value of 1.0
// therefore lands at 0.4 display-linear: darker than ACES/Reinhard at the same EV, by design.
//
// -----
// MIT License
//
// Copyright (c) 2025 Polyphony Digital Inc.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.
// -----

#ifndef GT7_TONEMAP_HLSLI
#define GT7_TONEMAP_HLSLI

static const float GT7_REFERENCE_LUMINANCE = 100.0;   // cd/m^2 <-> 1.0
static const float GT7_SDR_PAPER_WHITE     = 250.0;   // cd/m^2
static const float GT7_SDR_PEAK            = GT7_SDR_PAPER_WHITE / GT7_REFERENCE_LUMINANCE; // 2.5 (frame-buffer units)
static const float GT7_SDR_CORRECTION      = 1.0 / GT7_SDR_PEAK;                            // 0.4

// Curve parameters from initializeParameters(): alpha, grayPoint (mid), linearSection, toeStrength.
static const float GT7_ALPHA          = 0.25;
static const float GT7_MID_POINT      = 0.538;
static const float GT7_LINEAR_SECTION = 0.444;
static const float GT7_TOE_STRENGTH   = 1.280;
// UCS blend / chroma fade defaults.
static const float GT7_BLEND_RATIO = 0.6;
static const float GT7_FADE_START  = 0.98;
static const float GT7_FADE_END    = 1.16;

// NOTE: argument order is (x, edge0, edge1) as in the sample, NOT HLSL's smoothstep(edge0, edge1, x).
float gt7SmoothStep(float x, float edge0, float edge1)
{
    if (x < edge0) return 0.0;
    if (x > edge1) return 1.0;
    float t = (x - edge0) / (edge1 - edge0);
    return t * t * (3.0 - 2.0 * t);
}

// "GT Tone Mapping" V2 curve with convergent shoulder (GTToneMappingCurveV2).
float gt7Curve(float x, float peak)
{
    if (x < 0.0) return 0.0;
    float k  = (GT7_LINEAR_SECTION - 1.0) / (GT7_ALPHA - 1.0);
    float kA = peak * GT7_LINEAR_SECTION + peak * k;
    float kB = -peak * k * exp(GT7_LINEAR_SECTION / k);
    float kC = -1.0 / (k * peak);
    float weightLinear = gt7SmoothStep(x, 0.0, GT7_MID_POINT);
    float weightToe    = 1.0 - weightLinear;
    if (x < GT7_LINEAR_SECTION * peak) {
        float toeMapped = GT7_MID_POINT * pow(x / GT7_MID_POINT, GT7_TOE_STRENGTH);
        return weightToe * toeMapped + weightLinear * x;
    }
    return kA + kB * exp(x * kC);
}

// SMPTE ST 2084 (PQ), in frame-buffer units (1.0 == 100 nits).
static const float GT7_PQ_M1 = 0.1593017578125;
static const float GT7_PQ_M2 = 78.84375;
static const float GT7_PQ_C1 = 0.8359375;
static const float GT7_PQ_C2 = 18.8515625;
static const float GT7_PQ_C3 = 18.6875;
static const float GT7_PQ_MAX = 10000.0;

float3 gt7EotfSt2084(float3 n)
{
    n = saturate(n);
    float3 np = pow(n, 1.0 / GT7_PQ_M2);
    float3 l  = max(np - GT7_PQ_C1, 0.0) / (GT7_PQ_C2 - GT7_PQ_C3 * np);
    l = pow(l, 1.0 / GT7_PQ_M1);
    return l * (GT7_PQ_MAX / GT7_REFERENCE_LUMINANCE);
}

float3 gt7InverseEotfSt2084(float3 v)
{
    float3 y  = max(v * (GT7_REFERENCE_LUMINANCE / GT7_PQ_MAX), 0.0);
    float3 ym = pow(y, GT7_PQ_M1);
    return exp2(GT7_PQ_M2 * (log2(GT7_PQ_C1 + GT7_PQ_C2 * ym) - log2(1.0 + GT7_PQ_C3 * ym)));
}

// ICtCp (ITU-T T.302), input/output linear Rec.2020.
float3 gt7RgbToICtCp(float3 rgb)
{
    float3 lms = float3(
        dot(rgb, float3(1688.0, 2146.0,  262.0)),
        dot(rgb, float3( 683.0, 2951.0,  462.0)),
        dot(rgb, float3(  99.0,  309.0, 3688.0))) / 4096.0;
    float3 pq = gt7InverseEotfSt2084(lms);
    return float3(
        dot(pq, float3( 2048.0,   2048.0,     0.0)),
        dot(pq, float3( 6610.0, -13613.0,  7003.0)),
        dot(pq, float3(17933.0, -17390.0,  -543.0))) / 4096.0;
}

float3 gt7ICtCpToRgb(float3 ictcp)
{
    float3 pq = float3(
        ictcp.x + 0.00860904 * ictcp.y + 0.11103  * ictcp.z,
        ictcp.x - 0.00860904 * ictcp.y - 0.11103  * ictcp.z,
        ictcp.x + 0.560031   * ictcp.y - 0.320627 * ictcp.z);
    float3 lms = gt7EotfSt2084(pq);
    return max(float3(
        dot(lms, float3( 3.43661,   -2.50645,    0.0698454)),
        dot(lms, float3(-0.79133,    1.9836,    -0.192271)),
        dot(lms, float3(-0.0259499, -0.0989137,  1.12486))), 0.0);
}

// The preview shades in linear Rec.709 / sRGB primaries; GT7 works in linear Rec.2020.
static const float3x3 GT7_REC709_TO_REC2020 = float3x3(
    0.6274040, 0.3292820, 0.0433136,
    0.0690970, 0.9195400, 0.0113612,
    0.0163916, 0.0880132, 0.8955950);
static const float3x3 GT7_REC2020_TO_REC709 = float3x3(
     1.6604910, -0.5876411, -0.0728499,
    -0.1245505,  1.1328999, -0.0083494,
    -0.0181508, -0.1005789,  1.1187297);

// GT7ToneMapping::applyToneMapping, initialized as SDR. Input: exposed scene-linear Rec.709.
// Output: display-linear Rec.709 in [0, 1] (encode afterwards).
float3 gt7ToneMapSdrLinear(float3 rec709)
{
    const float peak = GT7_SDR_PEAK;
    float3 rgb = mul(GT7_REC709_TO_REC2020, max(rec709, 0.0));

    float3 ucs = gt7RgbToICtCp(rgb);
    float3 skewedRgb = float3(gt7Curve(rgb.r, peak), gt7Curve(rgb.g, peak), gt7Curve(rgb.b, peak));
    float3 skewedUcs = gt7RgbToICtCp(skewedRgb);

    float targetUcs = gt7RgbToICtCp(float3(peak, peak, peak)).x;
    float chromaScale = 1.0 - gt7SmoothStep(ucs.x / targetUcs, GT7_FADE_START, GT7_FADE_END);
    float3 scaledRgb = gt7ICtCpToRgb(float3(skewedUcs.x, ucs.y * chromaScale, ucs.z * chromaScale));

    float3 blended = lerp(skewedRgb, scaledRgb, GT7_BLEND_RATIO);
    float3 out2020 = GT7_SDR_CORRECTION * min(blended, peak);
    return saturate(mul(GT7_REC2020_TO_REC709, out2020));
}

#endif // GT7_TONEMAP_HLSLI
