#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "fp_shader.hpp"
#include "fp_assets.hpp"
#include <api/sense_api.hpp>
#include <d3d9.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <algorithm>
#include <cstring>

namespace sense::fp {

struct SdlRendererInfoRaw {
    const char* name;
    uint32_t flags;
    uint32_t num_texture_formats;
    uint32_t texture_formats[16];
    int max_texture_width;
    int max_texture_height;
};

namespace {

using PFN_D3DCompile = HRESULT(WINAPI*)(
    LPCVOID pSrcData, SIZE_T SrcDataSize, LPCSTR pSourceName,
    const D3D_SHADER_MACRO* pDefines, ID3DInclude* pInclude,
    LPCSTR pEntrypoint, LPCSTR pTarget,
    UINT Flags1, UINT Flags2,
    ID3DBlob** ppCode, ID3DBlob** ppErrorMsgs);

PFN_D3DCompile getD3DCompile() {
    static bool loaded = false;
    static PFN_D3DCompile fn = nullptr;
    if (!loaded) {
        loaded = true;
        HMODULE mod = LoadLibraryA("d3dcompiler_47.dll");
        if (mod) {
            fn = reinterpret_cast<PFN_D3DCompile>(GetProcAddress(mod, "D3DCompile"));
        }
    }
    return fn;
}

template <typename T>
inline void safeRelease(T*& ptr) {
    if (ptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

// Disney-inspired painterly animated-film shader (Tangled / Moana / Luca aesthetic):
//  - Zero noisy Sobel ink outlines, zero muddy posterization, zero caustic noise webs
//  - Vivid sapphire-to-cerulean storybook sky blushing softly apricot-gold near the sun
//    and delicate pastel lavender opposite the sun (Belt of Venus)
//  - Hand-crafted multi-puff cumulus cloud banks (flat airy bases, ruffled sunlit buttercream tops,
//    cool sky-blue/periwinkle undersides) mapped on distortion-free (azimuth, elevation)
//  - Compact glowing golden sun with delicate translucent rays (never clipped white slab)
//  - Jewel-toned Moana aquamarine-to-sapphire ocean melting seamlessly into the horizon
//  - Cheerful warm-sun / cool-shadow meadow dapple & silky Disney filmic color grading
#define FP_COMMON_HLSL R"(
float luma(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }

float hash21(float2 p) {
    p = frac(p * float2(127.1, 311.7));
    p += dot(p, p + 34.23);
    return frac(p.x * p.y);
}

float vnoise(float2 p) {
    float2 i = floor(p);
    float2 f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = hash21(i);
    float b = hash21(i + float2(1.0, 0.0));
    float c = hash21(i + float2(0.0, 1.0));
    float d = hash21(i + float2(1.0, 1.0));
    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}

float fbm2(float2 p) {
    float v = 0.58 * vnoise(p);
    v += 0.30 * vnoise(p * 2.17 + float2(7.3, 11.1));
    return v / 0.88;
}

float wrapPi(float a) {
    return a - 6.2831853 * floor((a + 3.14159265) / 6.2831853);
}

// Smooth SDF union (blends round cumulus puffs into lush cohesive Disney cloud crowns)
float smin(float a, float b, float k) {
    float h = saturate(0.5 + 0.5 * (b - a) / max(0.0001, k));
    return lerp(b, a, h) - k * h * (1.0 - h);
}

// One heroic flat-based cumulus bank built from 7 asymmetrical overlapping puffs with crisp painterly edge
float4 evalCloudBank(float az, float elev, float bankAz, float bankY, float scale, float mu, float t, float sunAz) {
    float daz = wrapPi(az - bankAz + t * 0.009);
    if (abs(daz) > 0.72 * scale || elev < bankY - 0.05 || elev > bankY + 0.42 * scale) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    float2 p = float2(daz / scale, (elev - bankY) / scale);
    // Crisp organic painterly cauliflower ruffle (zero caustic webs!)
    float ruffle = (fbm2(p * 6.8 + float2(bankAz * 2.3, 1.7)) - 0.5) * 0.068;

    float d = length((p - float2(-0.30, 0.045)) * float2(1.05, 1.40)) - 0.095;
    d = smin(d, length((p - float2(-0.18, 0.095)) * float2(0.95, 1.15)) - 0.115, 0.055);
    d = smin(d, length((p - float2(-0.04, 0.165)) * float2(0.92, 1.05)) - 0.138, 0.055);
    d = smin(d, length((p - float2( 0.09, 0.118)) * float2(0.94, 1.12)) - 0.122, 0.055);
    d = smin(d, length((p - float2( 0.21, 0.145)) * float2(0.96, 1.08)) - 0.110, 0.050);
    d = smin(d, length((p - float2( 0.32, 0.075)) * float2(1.05, 1.25)) - 0.092, 0.050);
    d = smin(d, length((p - float2( 0.40, 0.038)) * float2(1.18, 1.48)) - 0.072, 0.045);
    d += ruffle;

    // Iconic calm flat-bottom Disney/Ghibli cloud base softly dissolved into warm horizon air
    float baseCut = smoothstep(-0.014, 0.036, p.y + ruffle * 0.28);
    float mask = smoothstep(0.012, -0.010, d) * baseCut;
    if (mask < 0.004) return float4(0.0, 0.0, 0.0, 0.0);

    // Direction toward sun along sky dome for sculpted warm-crown / cool-periwinkle-belly shading
    float sunSide = sign(wrapPi(sunAz - bankAz));
    if (sunSide == 0.0) sunSide = -1.0;
    float sideLit = saturate(0.5 + (p.x * sunSide) * 1.48);
    float topLit  = smoothstep(-0.004, 0.185, p.y);
    float shade = saturate(topLit * 0.72 + sideLit * 0.36 - (0.13 - p.y) * 1.05);
    float rimEdge = smoothstep(-0.052, 0.004, d) * (0.28 + 0.72 * topLit) * (0.30 + 0.70 * pow(mu, 1.5));

    float3 shadowCool = float3(0.58, 0.73, 0.95);
    float3 shadowWarm = float3(0.90, 0.77, 0.85);
    float3 cShadow = lerp(shadowCool, shadowWarm, pow(mu, 1.6) * 0.62);

    float3 lightIvory = float3(1.00, 0.98, 0.95);
    float3 lightGold  = float3(1.00, 0.89, 0.70);
    float3 cLight = lerp(lightIvory, lightGold, pow(mu, 1.9) * 0.58);

    float3 cCol = lerp(cShadow, cLight, smoothstep(0.16, 0.74, shade));
    cCol += float3(1.00, 0.91, 0.72) * rimEdge * 0.30;
    // Soft luminous peach belly kiss when cloud hangs near the golden sun
    float baseKiss = (1.0 - topLit) * pow(mu, 2.2) * 0.24;
    cCol = lerp(cCol, float3(1.00, 0.84, 0.66), baseKiss);

    return float4(cCol, mask * 0.94);
}

float3 evalSkyGradient(float3 rd, float3 sunDir) {
    float elev = saturate(rd.y);
    float mu = max(0.0001, dot(rd, sunDir));
    float anti = max(0.0001, -dot(rd.xz, sunDir.xz) / max(0.001, length(rd.xz) * length(sunDir.xz)));

    // Luminous Disney daylight sapphire zenith -> bright turquoise-cerulean mid-sky
    float3 zenith  = float3(0.10, 0.40, 0.84);
    float3 midSky  = float3(0.26, 0.64, 0.94);
    float3 horCool = float3(0.68, 0.87, 0.97);
    // Warm apricot-peach horizon strictly near sun + soft rose-lavender opposite sun
    float3 horPeach = float3(1.00, 0.83, 0.66);
    float3 horRose  = float3(0.92, 0.80, 0.91);

    float3 horCol = lerp(horCool, horRose, pow(anti, 2.2) * 0.46);
    horCol = lerp(horCol, horPeach, pow(mu, 2.8) * 0.66);

    float3 sky = lerp(midSky, zenith, smoothstep(0.10, 0.52, elev));
    sky = lerp(horCol, sky, smoothstep(0.0, 0.23, elev));
    // Soft warm glow hugging the sunlit horizon (controlled so it NEVER clips to white slab)
    sky = lerp(sky, float3(1.00, 0.89, 0.70), pow(mu, 5.0) * smoothstep(0.30, 0.0, elev) * 0.42);
    return sky;
}

float3 evalDisneySky(float3 rd, float3 sunDir, float t) {
    float mu = max(0.0001, dot(rd, sunDir));
    float3 sky = evalSkyGradient(rd, sunDir);

    // Compact radiant golden sun disc + soft warm halo (zero giant white blowout!)
    float halo = pow(mu, 20.0) * 0.16 + pow(mu, 88.0) * 0.28 + pow(mu, 280.0) * 0.42;
    float disc = smoothstep(0.9985, 0.9992, dot(rd, sunDir));
    sky += float3(1.00, 0.87, 0.62) * halo;
    sky += float3(1.12, 1.04, 0.82) * disc;

    // 1. Delicate airy high-altitude cirrus ribbons
    float az = atan2(rd.x, rd.z);
    float sunAz = atan2(sunDir.x, sunDir.z);
    if (rd.y > 0.08 && rd.y < 0.65) {
        float cW = fbm2(float2(az * 2.2 + t * 0.014, rd.y * 10.5));
        float wisp = smoothstep(0.62, 0.84, cW) * smoothstep(0.08, 0.22, rd.y) * smoothstep(0.62, 0.30, rd.y);
        float3 wCol = lerp(float3(0.96, 0.97, 1.00), float3(1.00, 0.92, 0.78), pow(mu, 2.5) * 0.60);
        sky = lerp(sky, wCol, wisp * 0.26);
    }

    // 2. Heroic flat-based Disney cumulus cloud banks around the 360-degree horizon (8 varied layered banks)
    float3 hMist = evalSkyGradient(normalize(float3(rd.x, 0.04, rd.z)), sunDir);
    float4 cb;
    cb = evalCloudBank(az, rd.y,  0.34, 0.095, 0.90, mu, t, sunAz); sky = lerp(sky, lerp(hMist, cb.rgb, 0.88), cb.a);
    cb = evalCloudBank(az, rd.y, -0.94, 0.115, 0.86, mu, t, sunAz); sky = lerp(sky, lerp(hMist, cb.rgb, 0.86), cb.a);
    cb = evalCloudBank(az, rd.y,  1.42, 0.090, 0.96, mu, t, sunAz); sky = lerp(sky, lerp(hMist, cb.rgb, 0.88), cb.a);
    cb = evalCloudBank(az, rd.y,  2.38, 0.120, 0.92, mu, t, sunAz); sky = lerp(sky, lerp(hMist, cb.rgb, 0.86), cb.a);
    cb = evalCloudBank(az, rd.y, -2.18, 0.105, 0.98, mu, t, sunAz); sky = lerp(sky, lerp(hMist, cb.rgb, 0.86), cb.a);
    cb = evalCloudBank(az, rd.y, -0.26, 0.215, 0.66, mu, t, sunAz); sky = lerp(sky, lerp(hMist, cb.rgb, 0.92), cb.a);
    cb = evalCloudBank(az, rd.y,  0.92, 0.205, 0.72, mu, t, sunAz); sky = lerp(sky, lerp(hMist, cb.rgb, 0.92), cb.a);
    cb = evalCloudBank(az, rd.y,  2.95, 0.185, 0.76, mu, t, sunAz); sky = lerp(sky, lerp(hMist, cb.rgb, 0.90), cb.a);

    // 3. Soft delicate golden god rays fanning from the sun
    float3 sideAxis = normalize(cross(float3(0.0, 1.0, 0.0), sunDir));
    float3 upAxis   = cross(sunDir, sideAxis);
    float2 sunDelta = float2(dot(rd, sideAxis), dot(rd, upAxis));
    float ang = atan2(sunDelta.y, sunDelta.x);
    float rayPat = pow(max(0.0001, 0.5 + 0.5 * sin(ang * 7.0 + t * 0.14)), 3.2) * 0.58
                 + pow(max(0.0001, 0.5 + 0.5 * sin(ang * 13.0 - t * 0.09 + 1.4)), 4.0) * 0.42;
    float rayFalloff = pow(mu, 6.0) * smoothstep(0.996, 0.86, mu) * smoothstep(0.0, 0.14, rd.y + 0.04);
    sky += float3(1.00, 0.90, 0.68) * (rayPat * rayFalloff * 0.14);

    return sky;
}

float3 evalDisneyOcean(float3 origSea, float2 wxz, float3 viewDir, float3 sunDir, float dist, float t) {
    // Jewel-toned Moana / Luca ocean palette
    float midT = smoothstep(8.0, 64.0, dist);
    float deepT = smoothstep(38.0, 180.0, dist);
    float3 shallow = float3(0.05, 0.72, 0.76);
    float3 midSea  = float3(0.06, 0.53, 0.82);
    float3 deep    = float3(0.09, 0.33, 0.72);

    float3 sea = lerp(lerp(shallow, origSea, 0.24), midSea, midT);
    sea = lerp(sea, deep, deepT);

    // Sculpted layered painterly swells + translucent aquamarine subsurface crest glow
    float fFade = smoothstep(168.0, 10.0, dist);
    float w1 = sin(wxz.y * 1.45 + sin(wxz.x * 0.22 + t * 0.62) * 2.1 + t * 1.25);
    float w2 = sin(wxz.y * 3.10 - sin(wxz.x * 0.44 - t * 0.88) * 1.6 - t * 1.72);
    float w3 = sin(wxz.x * 0.78 + wxz.y * 2.35 + t * 0.92);
    float ripple = w1 * 0.48 + w2 * 0.34 + w3 * 0.18;

    float mu = max(0.0001, dot(viewDir, sunDir));
    float sss = pow(max(0.0001, saturate(ripple * 0.5 + 0.5)), 2.6) * (0.28 + 0.72 * mu) * fFade;
    sea += float3(0.05, 0.20, 0.19) * sss;
    float trough = pow(max(0.0001, saturate(-ripple * 0.5 + 0.5)), 2.2) * fFade;
    sea = lerp(sea, sea * float3(0.78, 0.85, 1.04), trough * 0.24);

    // Dancing golden diamond sun-path sparkles across wave crests + shimmering sun column
    float spNoise = vnoise(wxz * 1.85 + float2(t * 0.45, -t * 0.32));
    float spFine  = vnoise(wxz * 4.40 - float2(t * 0.70,  t * 0.52));
    float specCrest = smoothstep(0.64, 0.94, ripple * 0.62 + spNoise * 0.58);
    float glint = specCrest * (0.05 + 0.76 * pow(mu, 7.0)) * fFade;
    float spark = pow(max(0.0001, saturate(ripple * 0.5 + 0.5)), 11.0)
                * smoothstep(0.62, 0.88, spFine)
                * (0.10 + 1.05 * pow(mu, 5.0)) * fFade;
    // Soft golden mirror path straight beneath the solar azimuth
    float2 vFlat = normalize(viewDir.xz + 0.0001);
    float2 sFlat = normalize(sunDir.xz + 0.0001);
    float sunCol = pow(max(0.0001, dot(vFlat, sFlat)), 26.0) * (0.40 + 0.60 * saturate(ripple * 0.5 + 0.5)) * fFade;
    sea += float3(1.00, 0.92, 0.70) * (glint + sunCol * 0.26);
    sea += float3(1.18, 1.06, 0.84) * spark * 0.58;

    // Seamless blend into exact sky horizon color (eliminates hard white seam line!)
    float ndv = saturate(-viewDir.y);
    float fresnel = pow(max(0.0001, 1.0 - ndv), 3.1);
    float3 reflSky = evalSkyGradient(normalize(float3(viewDir.x, 0.025, viewDir.z)), sunDir);
    sea = lerp(sea, reflSky, saturate(fresnel * 0.46 + smoothstep(68.0, 210.0, dist) * 0.82));
    return sea;
}

// Vibrant silky Disney filmic shoulder (preserves rich blues & warm gold without blowing out highlights)
float3 disneyFilmic(float3 c) {
    c = max(c, 0.0);
    return c / (1.0 + c * 0.22) * 1.06;
}

float3 shadeClean(float3 baseCol, float3 blm, float2 uv,
                  float4 uParams, float4 uCam, float4 uPos, float4 uSun, float4 uInvF) {
    float t   = uParams.z;
    float hor = uParams.w;
    float yaw = uCam.x;
    float sy = sin(yaw), cy = cos(yaw);
    float3 sunDir = normalize(uSun.xyz);

    float rSide = (uv.x - 0.5) * uInvF.x;
    float rUp   = (hor - uv.y) * uInvF.y;
    float3 rd = normalize(float3(sy + cy * rSide, rUp, cy - sy * rSide));

    float3 col = baseCol;

    // 1. Storybook Disney sky dome (strict chroma mask keeps boulder, seagulls, rabbits & birds crisp)
    float isSky = smoothstep(hor + 0.010, hor - 0.008, uv.y)
                * smoothstep(0.065, 0.13, baseCol.b - baseCol.r)
                * smoothstep(0.48, 0.68, baseCol.b);
    if (isSky > 0.005) {
        col = lerp(col, evalDisneySky(rd, sunDir, t), isSky);
    }

    // 2. Jewel-toned Moana ocean below the coastal mountain cliff
    float seaMask = smoothstep(hor - 0.006, hor + 0.018, uv.y)
                  * smoothstep(0.11, 0.24, baseCol.b - baseCol.r)
                  * smoothstep(0.05, 0.16, baseCol.g - baseCol.r)
                  * smoothstep(0.28, 0.44, baseCol.b);
    if (seaMask > 0.005) {
        float dy = max(0.004, (uv.y - hor));
        float relSeaEye = max(0.4, uPos.y + uSun.w);
        float fwd = min(255.0, relSeaEye / (dy * uInvF.y));
        float side = (uv.x - 0.5) * fwd * uInvF.x;
        float wx = uPos.x + sy * fwd + cy * side;
        float wz = uPos.z + cy * fwd - sy * side;
        float dist = sqrt(fwd * fwd + side * side);

        float isFoam = smoothstep(0.68, 0.88, baseCol.r);
        float3 oCol = evalDisneyOcean(baseCol, float2(wx, wz), rd, sunDir, dist, t);
        oCol = lerp(oCol, baseCol * float3(1.06, 1.04, 0.98) + float3(0.03, 0.03, 0.02), isFoam * 0.72);
        col = lerp(col, oCol, seaMask);
    }

    // 3. Cheerful Disney sunlit honey / cool periwinkle cloud-dapple across meadow & road
    float isEarth = smoothstep(hor - 0.18, hor + 0.025, uv.y)
                  * smoothstep(0.01, 0.09, baseCol.r - baseCol.b)
                  * (1.0 - smoothstep(0.32, 0.55, max(max(baseCol.r, baseCol.g), baseCol.b) - min(min(baseCol.r, baseCol.g), baseCol.b)));
    if (isEarth > 0.01) {
        float dyG = max(0.008, abs(uv.y - hor) + 0.012);
        float relEye = max(0.6, uPos.y - uPos.w);
        float fwdG = min(185.0, relEye / (dyG * uInvF.y));
        float sideG = (uv.x - 0.5) * fwdG * uInvF.x;
        float wxG = uPos.x + sy * fwdG + cy * sideG;
        float wzG = uPos.z + cy * fwdG - sy * sideG;
        float distG = sqrt(fwdG * fwdG + sideG * sideG);

        float dappleN = fbm2(float2(wxG, wzG) * 0.036 + float2(t * 0.028, t * 0.012));
        float dapple = smoothstep(0.32, 0.68, dappleN);
        float3 dappleTint = lerp(float3(0.95, 0.96, 1.07), float3(1.24, 1.15, 0.94), dapple);

        // Lush painterly sunlit golden-sage & warm-clover meadow wash breaking up flat brown soil
        float mossPatch = smoothstep(0.42, 0.76, fbm2(float2(wxG, wzG) * 0.13 + float2(3.7, -1.9)));
        float warmPatch = smoothstep(0.55, 0.82, fbm2(float2(wxG, wzG) * 0.22 + float2(-2.4, 5.1)));
        float bladeNear = smoothstep(52.0, 4.0, distG);
        float grain = 1.0 + (fbm2(float2(wxG, wzG) * 4.8) - 0.5) * 0.13 * bladeNear;
        float3 grassTint = lerp(float3(1.02, 1.01, 0.97), float3(0.86, 1.18, 0.78), mossPatch * 0.52);
        grassTint = lerp(grassTint, float3(1.10, 1.05, 0.86), warmPatch * 0.25);

        float muHor = max(0.0001, dot(normalize(float3(rd.x, 0.05, rd.z)), sunDir));
        float3 mistCol = lerp(float3(0.76, 0.88, 0.98), float3(1.00, 0.88, 0.72), pow(muHor, 2.2) * 0.66);
        float gFog = smoothstep(74.0, 225.0, distG);

        float3 eCol = col * dappleTint * grassTint * grain;
        eCol = lerp(eCol, mistCol, gFog * 0.36);
        col = lerp(col, eCol, isEarth * 0.92);
    }

    // 4. Silky golden-hour bloom + subtle Disney warm/cool split-toning
    col += blm * float3(1.00, 0.93, 0.79) * 0.17;

    float lm = luma(col);
    float shadowMask = pow(max(0.0001, 1.0 - saturate(lm)), 2.2);
    float hiMask = smoothstep(0.48, 1.0, lm);
    col += float3(0.014, 0.022, 0.048) * shadowMask;
    col = lerp(col, col * float3(1.04, 1.00, 0.94), hiMask * 0.30);

    float sat = max(max(col.r, col.g), col.b) - min(min(col.r, col.g), col.b);
    col = lerp(float3(lm, lm, lm), col, 1.0 + (1.0 - sat * 0.38) * 0.21);
    col = disneyFilmic(col);

    // Subtle soft atmospheric lens veil + tiny delicate opposite-sun bokeh ring when glancing at sun
    float sunVeil = pow(max(0.0001, dot(rd, sunDir)), 10.0) * smoothstep(-0.14, 0.30, rd.y);
    col += float3(1.00, 0.85, 0.58) * (sunVeil * 0.068);
    float3 refDir = normalize(float3(-sunDir.x, -sunDir.y * 0.45, sunDir.z));
    float bokeh = smoothstep(0.991, 0.995, dot(rd, refDir)) * smoothstep(0.999, 0.996, dot(rd, refDir));
    float sunInView = saturate(dot(normalize(float3(sy, 0.18, cy)), sunDir) * 1.4);
    col += float3(1.00, 0.88, 0.72) * (bokeh * sunInView * 0.055);

    float2 vc = (uv - 0.5) * float2(1.10, 1.00);
    col *= 1.0 - smoothstep(0.58, 1.14, length(vc)) * 0.08;
    return saturate(col);
}
)"

constexpr const char* kD3D9VS = R"(
struct VSIn  { float3 pos : POSITION0; float2 uv : TEXCOORD0; };
struct VSOut { float4 pos : POSITION;  float2 uv : TEXCOORD0; };
VSOut main(VSIn i) {
    VSOut o;
    o.pos = float4(i.pos, 1.0);
    o.uv  = i.uv;
    return o;
}
)";

constexpr const char* kD3D9PS =
    "sampler2D uTex : register(s0);\n"
    "float4 uParams : register(c0);\n"
    "float4 uCam    : register(c1);\n"
    "float4 uPos    : register(c2);\n"
    "float4 uSun    : register(c3);\n"
    "float4 uInvF   : register(c4);\n"
    FP_COMMON_HLSL
    R"(
float3 bloom8(float2 uv, float2 texel) {
    float2 o1 = texel * 3.0;
    float2 o2 = texel * 6.0;
    float3 sum = 0.0;
    float3 s0 = tex2D(uTex, uv + float2( o1.x,  0.0)).rgb;
    float3 s1 = tex2D(uTex, uv + float2(-o1.x,  0.0)).rgb;
    float3 s2 = tex2D(uTex, uv + float2( 0.0,  o1.y)).rgb;
    float3 s3 = tex2D(uTex, uv + float2( 0.0, -o1.y)).rgb;
    float3 s4 = tex2D(uTex, uv + float2( o2.x,  o2.y)).rgb;
    float3 s5 = tex2D(uTex, uv + float2(-o2.x,  o2.y)).rgb;
    float3 s6 = tex2D(uTex, uv + float2( o2.x, -o2.y)).rgb;
    float3 s7 = tex2D(uTex, uv + float2(-o2.x, -o2.y)).rgb;
    sum += s0 * smoothstep(0.72, 1.0, luma(s0));
    sum += s1 * smoothstep(0.72, 1.0, luma(s1));
    sum += s2 * smoothstep(0.72, 1.0, luma(s2));
    sum += s3 * smoothstep(0.72, 1.0, luma(s3));
    sum += s4 * smoothstep(0.76, 1.0, luma(s4)) * 0.65;
    sum += s5 * smoothstep(0.76, 1.0, luma(s5)) * 0.65;
    sum += s6 * smoothstep(0.76, 1.0, luma(s6)) * 0.65;
    sum += s7 * smoothstep(0.76, 1.0, luma(s7)) * 0.65;
    return sum * 0.145;
}
float4 main(float2 uv : TEXCOORD0) : COLOR0 {
    float3 base = tex2D(uTex, uv).rgb;
    float3 blm  = bloom8(uv, uParams.xy);
    return float4(shadeClean(base, blm, uv, uParams, uCam, uPos, uSun, uInvF), 1.0);
}
)";

constexpr const char* kD3D11VS = R"(
struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
VSOut main(uint vid : SV_VertexID) {
    VSOut o;
    float2 p = float2((vid == 2) ? 3.0 : -1.0, (vid == 1) ? -3.0 : 1.0);
    o.pos = float4(p, 0.0, 1.0);
    o.uv  = float2(p.x * 0.5 + 0.5, 0.5 - p.y * 0.5);
    return o;
}
)";

constexpr const char* kD3D11PS =
    "Texture2D uTex : register(t0);\n"
    "SamplerState uSamp : register(s0);\n"
    "cbuffer Params : register(b0) {\n"
    "    float4 uParams;\n"
    "    float4 uCam;\n"
    "    float4 uPos;\n"
    "    float4 uSun;\n"
    "    float4 uInvF;\n"
    "};\n"
    FP_COMMON_HLSL
    R"(
float3 bloom8(float2 uv, float2 texel) {
    float2 o1 = texel * 3.0;
    float2 o2 = texel * 6.0;
    float3 sum = 0.0;
    float3 s0 = uTex.Sample(uSamp, uv + float2( o1.x,  0.0)).rgb;
    float3 s1 = uTex.Sample(uSamp, uv + float2(-o1.x,  0.0)).rgb;
    float3 s2 = uTex.Sample(uSamp, uv + float2( 0.0,  o1.y)).rgb;
    float3 s3 = uTex.Sample(uSamp, uv + float2( 0.0, -o1.y)).rgb;
    float3 s4 = uTex.Sample(uSamp, uv + float2( o2.x,  o2.y)).rgb;
    float3 s5 = uTex.Sample(uSamp, uv + float2(-o2.x,  o2.y)).rgb;
    float3 s6 = uTex.Sample(uSamp, uv + float2( o2.x, -o2.y)).rgb;
    float3 s7 = uTex.Sample(uSamp, uv + float2(-o2.x, -o2.y)).rgb;
    sum += s0 * smoothstep(0.72, 1.0, luma(s0));
    sum += s1 * smoothstep(0.72, 1.0, luma(s1));
    sum += s2 * smoothstep(0.72, 1.0, luma(s2));
    sum += s3 * smoothstep(0.72, 1.0, luma(s3));
    sum += s4 * smoothstep(0.76, 1.0, luma(s4)) * 0.65;
    sum += s5 * smoothstep(0.76, 1.0, luma(s5)) * 0.65;
    sum += s6 * smoothstep(0.76, 1.0, luma(s6)) * 0.65;
    sum += s7 * smoothstep(0.76, 1.0, luma(s7)) * 0.65;
    return sum * 0.145;
}
float4 main(float4 pos : SV_POSITION, float2 uv : TEXCOORD0) : SV_TARGET {
    float3 base = uTex.Sample(uSamp, uv).rgb;
    float3 blm  = bloom8(uv, uParams.xy);
    return float4(shadeClean(base, blm, uv, uParams, uCam, uPos, uSun, uInvF), 1.0);
}
)";

struct D3D9QuadVert {
    float x, y, z;
    float u, v;
};

struct alignas(16) ShaderCBData {
    float params[4];
    float cam[4];
    float pos[4];
    float sun[4];
    float invF[4];
};

} // namespace

FPShader::~FPShader() {
    release();
}

void FPShader::onDeviceReset() {
    safeRelease(m_d3d9Tex);
    safeRelease(m_d3d11SRV);
    safeRelease(m_d3d11Tex);
    m_texW = 0;
    m_texH = 0;
    m_texFmt = 0;
}

void FPShader::release() {
    onDeviceReset();
    safeRelease(m_d3d9VS);
    safeRelease(m_d3d9PS);
    safeRelease(m_d3d9Decl);

    safeRelease(m_d3d11VS);
    safeRelease(m_d3d11PS);
    safeRelease(m_d3d11Sampler);
    safeRelease(m_d3d11CB);
    safeRelease(m_d3d11Blend);
    safeRelease(m_d3d11Rast);
    safeRelease(m_d3d11DS);

    m_d3d9IsEx = false;
    m_backend = Backend::None;
    m_initAttempted = false;
    m_failed = false;
    m_renderer = nullptr;
}

bool FPShader::init(SDL_Renderer* renderer) {
    if (!renderer) return false;
    auto& f = sdl();
    if (!f.getRendererInfo) return false;

    SdlRendererInfoRaw info{};
    if (f.getRendererInfo(renderer, reinterpret_cast<SDL_RendererInfo*>(&info)) != 0 || !info.name) {
        return false;
    }

    m_renderer = renderer;
    if (std::strcmp(info.name, "direct3d") == 0 && f.renderGetD3D9Device) {
        if (initD3D9(renderer)) {
            m_backend = Backend::D3D9;
            sense::log("FirstPersonMod shader active: Direct3D 9 (HLSL ps_3_0).");
            return true;
        }
    } else if (std::strcmp(info.name, "direct3d11") == 0 && f.renderGetD3D11Device) {
        if (initD3D11(renderer)) {
            m_backend = Backend::D3D11;
            sense::log("FirstPersonMod shader active: Direct3D 11 (HLSL ps_4_0).");
            return true;
        }
    }
    sense::log("FirstPersonMod shader fallback (renderer: %s).", info.name);
    return false;
}

bool FPShader::initD3D9(SDL_Renderer* renderer) {
    auto compile = getD3DCompile();
    if (!compile) return false;

    IDirect3DDevice9* dev = sdl().renderGetD3D9Device(renderer);
    if (!dev) return false;

    // Detect D3D9Ex: legacy non-Ex D3D9 fails Reset() if any D3DPOOL_DEFAULT texture survives across Present().
    m_d3d9IsEx = false;
    IDirect3DDevice9Ex* devEx = nullptr;
    if (SUCCEEDED(dev->QueryInterface(__uuidof(IDirect3DDevice9Ex), reinterpret_cast<void**>(&devEx))) && devEx) {
        m_d3d9IsEx = true;
        devEx->Release();
    }

    ID3DBlob* vsBlob = nullptr;
    ID3DBlob* psBlob = nullptr;
    ID3DBlob* errBlob = nullptr;

    HRESULT hr = compile(kD3D9VS, std::strlen(kD3D9VS), "fp_vs9", nullptr, nullptr, "main", "vs_3_0", 0, 0, &vsBlob, &errBlob);
    if (errBlob) {
        sense::log("FPShader D3D9 VS: %.*s", static_cast<int>(errBlob->GetBufferSize()), static_cast<const char*>(errBlob->GetBufferPointer()));
        safeRelease(errBlob);
    }
    if (FAILED(hr) || !vsBlob) { dev->Release(); return false; }

    hr = compile(kD3D9PS, std::strlen(kD3D9PS), "fp_ps9", nullptr, nullptr, "main", "ps_3_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &psBlob, &errBlob);
    if (errBlob) {
        sense::log("FPShader D3D9 PS: %.*s", static_cast<int>(errBlob->GetBufferSize()), static_cast<const char*>(errBlob->GetBufferPointer()));
        safeRelease(errBlob);
    }
    if (FAILED(hr) || !psBlob) { safeRelease(vsBlob); dev->Release(); return false; }

    const D3DVERTEXELEMENT9 declElems[] = {
        { 0, 0,  D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
        { 0, 12, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
        D3DDECL_END()
    };

    bool ok = SUCCEEDED(dev->CreateVertexShader(reinterpret_cast<const DWORD*>(vsBlob->GetBufferPointer()), &m_d3d9VS))
           && SUCCEEDED(dev->CreatePixelShader(reinterpret_cast<const DWORD*>(psBlob->GetBufferPointer()), &m_d3d9PS))
           && SUCCEEDED(dev->CreateVertexDeclaration(declElems, &m_d3d9Decl));

    safeRelease(vsBlob);
    safeRelease(psBlob);
    dev->Release();

    if (!ok) release();
    return ok;
}

bool FPShader::initD3D11(SDL_Renderer* renderer) {
    auto compile = getD3DCompile();
    if (!compile) return false;

    ID3D11Device* dev = sdl().renderGetD3D11Device(renderer);
    if (!dev) return false;

    ID3DBlob* vsBlob = nullptr;
    ID3DBlob* psBlob = nullptr;
    ID3DBlob* errBlob = nullptr;

    HRESULT hr = compile(kD3D11VS, std::strlen(kD3D11VS), "fp_vs11", nullptr, nullptr, "main", "vs_4_0", 0, 0, &vsBlob, &errBlob);
    if (errBlob) {
        sense::log("FPShader D3D11 VS: %.*s", static_cast<int>(errBlob->GetBufferSize()), static_cast<const char*>(errBlob->GetBufferPointer()));
        safeRelease(errBlob);
    }
    if (FAILED(hr) || !vsBlob) { dev->Release(); return false; }

    hr = compile(kD3D11PS, std::strlen(kD3D11PS), "fp_ps11", nullptr, nullptr, "main", "ps_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &psBlob, &errBlob);
    if (errBlob) {
        sense::log("FPShader D3D11 PS: %.*s", static_cast<int>(errBlob->GetBufferSize()), static_cast<const char*>(errBlob->GetBufferPointer()));
        safeRelease(errBlob);
    }
    if (FAILED(hr) || !psBlob) { safeRelease(vsBlob); dev->Release(); return false; }

    D3D11_SAMPLER_DESC samp{};
    samp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    samp.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp.MaxLOD = D3D11_FLOAT32_MAX;

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = sizeof(ShaderCBData);
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].BlendEnable = FALSE;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;

    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;

    D3D11_DEPTH_STENCIL_DESC dsd{};
    dsd.DepthEnable = FALSE;
    dsd.StencilEnable = FALSE;

    bool ok = SUCCEEDED(dev->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &m_d3d11VS))
           && SUCCEEDED(dev->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &m_d3d11PS))
           && SUCCEEDED(dev->CreateSamplerState(&samp, &m_d3d11Sampler))
           && SUCCEEDED(dev->CreateBuffer(&cbd, nullptr, &m_d3d11CB))
           && SUCCEEDED(dev->CreateBlendState(&bd, &m_d3d11Blend))
           && SUCCEEDED(dev->CreateRasterizerState(&rd, &m_d3d11Rast))
           && SUCCEEDED(dev->CreateDepthStencilState(&dsd, &m_d3d11DS));

    safeRelease(vsBlob);
    safeRelease(psBlob);
    dev->Release();

    if (!ok) release();
    return ok;
}

void FPShader::apply(SDL_Renderer* renderer, int screenW, int screenH, const ShaderParams& params) {
    if (!renderer || screenW <= 0 || screenH <= 0) return;
    if (m_renderer != renderer && m_renderer != nullptr) {
        release();
        m_initAttempted = false;
        m_failed = false;
    }
    if (!m_initAttempted) {
        m_initAttempted = true;
        if (!init(renderer)) {
            m_failed = true;
            return;
        }
    }
    if (m_failed) return;

    if (sdl().renderFlush) sdl().renderFlush(renderer);

    if (m_backend == Backend::D3D9) {
        applyD3D9(renderer, screenW, screenH, params);
    } else if (m_backend == Backend::D3D11) {
        applyD3D11(renderer, screenW, screenH, params);
    }
}

void FPShader::applyD3D9(SDL_Renderer* renderer, int /*screenW*/, int /*screenH*/, const ShaderParams& params) {
    IDirect3DDevice9* dev = sdl().renderGetD3D9Device(renderer);
    if (!dev) return;

    // Never touch or allocate D3DPOOL_DEFAULT resources while the D3D9 device is lost/unreset.
    if (dev->TestCooperativeLevel() != D3D_OK) {
        safeRelease(m_d3d9Tex);
        m_texW = 0;
        m_texH = 0;
        m_texFmt = 0;
        dev->Release();
        return;
    }

    IDirect3DSurface9* backBuf = nullptr;
    if (FAILED(dev->GetRenderTarget(0, &backBuf)) || !backBuf) {
        dev->Release();
        return;
    }

    D3DSURFACE_DESC desc{};
    if (FAILED(backBuf->GetDesc(&desc)) || desc.Width == 0 || desc.Height == 0) {
        backBuf->Release();
        dev->Release();
        return;
    }

    if (!m_d3d9Tex || m_texW != static_cast<int>(desc.Width) || m_texH != static_cast<int>(desc.Height) ||
        m_texFmt != static_cast<uint32_t>(desc.Format)) {
        safeRelease(m_d3d9Tex);
        if (FAILED(dev->CreateTexture(desc.Width, desc.Height, 1, D3DUSAGE_RENDERTARGET, desc.Format,
                                      D3DPOOL_DEFAULT, &m_d3d9Tex, nullptr)) || !m_d3d9Tex) {
            m_texW = 0;
            m_texH = 0;
            m_texFmt = 0;
            backBuf->Release();
            dev->Release();
            return;
        }
        m_texW = static_cast<int>(desc.Width);
        m_texH = static_cast<int>(desc.Height);
        m_texFmt = static_cast<uint32_t>(desc.Format);
    }

    IDirect3DSurface9* sceneSurf = nullptr;
    if (FAILED(m_d3d9Tex->GetSurfaceLevel(0, &sceneSurf)) || !sceneSurf) {
        if (!m_d3d9IsEx) { safeRelease(m_d3d9Tex); m_texW = 0; m_texH = 0; m_texFmt = 0; }
        backBuf->Release();
        dev->Release();
        return;
    }

    if (FAILED(dev->StretchRect(backBuf, nullptr, sceneSurf, nullptr, D3DTEXF_NONE))) {
        sceneSurf->Release();
        if (!m_d3d9IsEx) { safeRelease(m_d3d9Tex); m_texW = 0; m_texH = 0; m_texFmt = 0; }
        backBuf->Release();
        dev->Release();
        return;
    }

    IDirect3DStateBlock9* sb = nullptr;
    if (SUCCEEDED(dev->CreateStateBlock(D3DSBT_ALL, &sb)) && sb) {
        sb->Capture();

        float invW = 1.0f / static_cast<float>(desc.Width);
        float invH = 1.0f / static_cast<float>(desc.Height);
        float consts[5][4] = {
            { invW, invH, params.timeSec, params.horizonNorm },
            { params.camYaw, params.camPitch, 0.0f, 0.0f },
            { params.camX, params.camY, params.camZ, params.groundY },
            { params.sunDirX, params.sunDirY, params.sunDirZ, params.seaDropM },
            { params.invFocalW, params.invFocalH, 0.0f, 0.0f }
        };

        dev->SetRenderState(D3DRS_ZENABLE, FALSE);
        dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
        dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
        dev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
        dev->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);

        dev->SetVertexDeclaration(m_d3d9Decl);
        dev->SetVertexShader(m_d3d9VS);
        dev->SetPixelShader(m_d3d9PS);
        dev->SetPixelShaderConstantF(0, &consts[0][0], 5);

        dev->SetTexture(0, m_d3d9Tex);
        dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
        dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
        dev->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
        dev->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        dev->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
        dev->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, FALSE);

        float hu = 0.5f * invW;
        float hv = 0.5f * invH;
        const D3D9QuadVert verts[4] = {
            { -1.0f,  1.0f, 0.0f, hu,        hv },
            {  1.0f,  1.0f, 0.0f, 1.0f + hu, hv },
            { -1.0f, -1.0f, 0.0f, hu,        1.0f + hv },
            {  1.0f, -1.0f, 0.0f, 1.0f + hu, 1.0f + hv },
        };
        dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, verts, sizeof(D3D9QuadVert));

        dev->SetTexture(0, nullptr);
        sb->Apply();
        sb->Release();
    }

    sceneSurf->Release();
    backBuf->Release();
    // Legacy non-Ex D3D9 fails IDirect3DDevice9::Reset() if any D3DPOOL_DEFAULT texture survives across Present().
    if (!m_d3d9IsEx) {
        safeRelease(m_d3d9Tex);
        m_texW = 0;
        m_texH = 0;
        m_texFmt = 0;
    }
    dev->Release();
}

void FPShader::applyD3D11(SDL_Renderer* renderer, int /*screenW*/, int /*screenH*/, const ShaderParams& params) {
    ID3D11Device* dev = sdl().renderGetD3D11Device(renderer);
    if (!dev) return;

    ID3D11DeviceContext* ctx = nullptr;
    dev->GetImmediateContext(&ctx);
    if (!ctx) { dev->Release(); return; }

    ID3D11RenderTargetView* rtv = nullptr;
    ID3D11DepthStencilView* dsv = nullptr;
    ctx->OMGetRenderTargets(1, &rtv, &dsv);
    if (!rtv) {
        safeRelease(dsv);
        ctx->Release();
        dev->Release();
        return;
    }

    ID3D11Resource* bbRes = nullptr;
    rtv->GetResource(&bbRes);
    ID3D11Texture2D* bbTex = nullptr;
    if (!bbRes || FAILED(bbRes->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&bbTex))) || !bbTex) {
        safeRelease(bbRes);
        rtv->Release();
        safeRelease(dsv);
        ctx->Release();
        dev->Release();
        return;
    }

    D3D11_TEXTURE2D_DESC desc{};
    bbTex->GetDesc(&desc);
    if (!m_d3d11Tex || m_texW != static_cast<int>(desc.Width) || m_texH != static_cast<int>(desc.Height) ||
        m_texFmt != static_cast<uint32_t>(desc.Format)) {
        safeRelease(m_d3d11SRV);
        safeRelease(m_d3d11Tex);

        D3D11_TEXTURE2D_DESC cpy = desc;
        cpy.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        cpy.Usage = D3D11_USAGE_DEFAULT;
        cpy.CPUAccessFlags = 0;
        cpy.MiscFlags = 0;
        cpy.SampleDesc.Count = 1;
        cpy.SampleDesc.Quality = 0;

        if (SUCCEEDED(dev->CreateTexture2D(&cpy, nullptr, &m_d3d11Tex)) && m_d3d11Tex &&
            SUCCEEDED(dev->CreateShaderResourceView(m_d3d11Tex, nullptr, &m_d3d11SRV)) && m_d3d11SRV) {
            m_texW = static_cast<int>(desc.Width);
            m_texH = static_cast<int>(desc.Height);
            m_texFmt = static_cast<uint32_t>(desc.Format);
        } else {
            safeRelease(m_d3d11SRV);
            safeRelease(m_d3d11Tex);
            bbTex->Release();
            bbRes->Release();
            rtv->Release();
            safeRelease(dsv);
            ctx->Release();
            dev->Release();
            return;
        }
    }

    ctx->CopyResource(m_d3d11Tex, bbTex);

    ID3D11VertexShader* prevVS = nullptr;
    ID3D11PixelShader* prevPS = nullptr;
    ID3D11InputLayout* prevIL = nullptr;
    ID3D11ShaderResourceView* prevSRV = nullptr;
    ID3D11SamplerState* prevSamp = nullptr;
    ID3D11Buffer* prevCB = nullptr;
    ID3D11BlendState* prevBlend = nullptr;
    ID3D11RasterizerState* prevRast = nullptr;
    ID3D11DepthStencilState* prevDS = nullptr;
    D3D11_PRIMITIVE_TOPOLOGY prevTopo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    FLOAT prevBlendFactor[4] = {};
    UINT prevSampleMask = 0xFFFFFFFFu, prevStencilRef = 0;
    D3D11_VIEWPORT prevVP{};
    UINT numVP = 1;

    ctx->VSGetShader(&prevVS, nullptr, nullptr);
    ctx->PSGetShader(&prevPS, nullptr, nullptr);
    ctx->IAGetInputLayout(&prevIL);
    ctx->IAGetPrimitiveTopology(&prevTopo);
    ctx->PSGetShaderResources(0, 1, &prevSRV);
    ctx->PSGetSamplers(0, 1, &prevSamp);
    ctx->PSGetConstantBuffers(0, 1, &prevCB);
    ctx->OMGetBlendState(&prevBlend, prevBlendFactor, &prevSampleMask);
    ctx->RSGetState(&prevRast);
    ctx->OMGetDepthStencilState(&prevDS, &prevStencilRef);
    ctx->RSGetViewports(&numVP, &prevVP);

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (SUCCEEDED(ctx->Map(m_d3d11CB, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        auto* cb = reinterpret_cast<ShaderCBData*>(mapped.pData);
        cb->params[0] = 1.0f / static_cast<float>(desc.Width);
        cb->params[1] = 1.0f / static_cast<float>(desc.Height);
        cb->params[2] = params.timeSec;
        cb->params[3] = params.horizonNorm;
        cb->cam[0] = params.camYaw;
        cb->cam[1] = params.camPitch;
        cb->cam[2] = 0.0f;
        cb->cam[3] = 0.0f;
        cb->pos[0] = params.camX;
        cb->pos[1] = params.camY;
        cb->pos[2] = params.camZ;
        cb->pos[3] = params.groundY;
        cb->sun[0] = params.sunDirX;
        cb->sun[1] = params.sunDirY;
        cb->sun[2] = params.sunDirZ;
        cb->sun[3] = params.seaDropM;
        cb->invF[0] = params.invFocalW;
        cb->invF[1] = params.invFocalH;
        cb->invF[2] = 0.0f;
        cb->invF[3] = 0.0f;
        ctx->Unmap(m_d3d11CB, 0);
    }

    D3D11_VIEWPORT vp{ 0.0f, 0.0f, static_cast<float>(desc.Width), static_cast<float>(desc.Height), 0.0f, 1.0f };
    ctx->RSSetViewports(1, &vp);
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    ctx->OMSetBlendState(m_d3d11Blend, nullptr, 0xFFFFFFFFu);
    ctx->OMSetDepthStencilState(m_d3d11DS, 0);
    ctx->RSSetState(m_d3d11Rast);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(m_d3d11VS, nullptr, 0);
    ctx->PSSetShader(m_d3d11PS, nullptr, 0);
    ctx->PSSetConstantBuffers(0, 1, &m_d3d11CB);
    ctx->PSSetShaderResources(0, 1, &m_d3d11SRV);
    ctx->PSSetSamplers(0, 1, &m_d3d11Sampler);

    ctx->Draw(3, 0);

    ID3D11ShaderResourceView* nullSRV = nullptr;
    ctx->PSSetShaderResources(0, 1, &nullSRV);
    ctx->OMSetRenderTargets(1, &rtv, dsv);
    if (numVP > 0) ctx->RSSetViewports(numVP, &prevVP);
    ctx->OMSetBlendState(prevBlend, prevBlendFactor, prevSampleMask);
    ctx->OMSetDepthStencilState(prevDS, prevStencilRef);
    ctx->RSSetState(prevRast);
    ctx->IASetInputLayout(prevIL);
    ctx->IASetPrimitiveTopology(prevTopo);
    ctx->VSSetShader(prevVS, nullptr, 0);
    ctx->PSSetShader(prevPS, nullptr, 0);
    ctx->PSSetConstantBuffers(0, 1, &prevCB);
    ctx->PSSetShaderResources(0, 1, &prevSRV);
    ctx->PSSetSamplers(0, 1, &prevSamp);

    safeRelease(prevVS);
    safeRelease(prevPS);
    safeRelease(prevIL);
    safeRelease(prevSRV);
    safeRelease(prevSamp);
    safeRelease(prevCB);
    safeRelease(prevBlend);
    safeRelease(prevRast);
    safeRelease(prevDS);
    bbTex->Release();
    bbRes->Release();
    rtv->Release();
    safeRelease(dsv);
    ctx->Release();
    dev->Release();
}

} // namespace sense::fp
