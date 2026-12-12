// Ellen native ZZZ-style toon shader (D3D12 / Slang)
// References HoyoToon ZZZ (GPL-3.0) and festivities/ZenlessLUT
// (GPL-3.0, InternalLut_Char_1024x32 ACEScc/Log 2D strip LUT).
struct Vertex {
    float3 position : POSITION;
    float3 normal : NORMAL0;
    float3 smoothNormal : NORMAL1;
    float2 uv : TEXCOORD0;
};

struct Varyings {
    float4 position : SV_Position;
    float3 world : TEXCOORD0;
    float3 normal : TEXCOORD1;
    float2 uv : TEXCOORD2;
};

struct OutlineVaryings {
    float4 position : SV_Position;
    float3 world : TEXCOORD0;
    float2 uv : TEXCOORD1;
};

struct FullscreenVaryings {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

struct ZzzGbufferOut {
    float4 hdr : SV_Target0;    // Premultiplied linear HDR color + alpha (RGBA16F)
    float4 rim : SV_Target1;    // Encoded rim color (sqrt(rim)*0.2) + LUT bypass weight (RGBA8)
    float4 normal : SV_Target2; // World normal * 0.5 + 0.5 + rim-depth strength mask (RGBA8)
};

uniform float4 cameraRight;
uniform float4 cameraUp;
uniform float4 cameraTowardEye;
uniform float4 cameraClipW;
uniform float4 cameraPosition;
uniform float4 shadowRight;
uniform float4 shadowUp;
uniform float4 shadowDepth;
uniform float4 baseColor;
uniform float4 material;      // alpha mode, cutoff, stocking pass, maid profile
uniform float4 zzzParams;     // zzzKind, zzzAtlas, outlineScale, hasZzzMaps
uniform float4 headForward;
uniform float4 headRight;
uniform float4 viewportSize;  // width, height, 1/width, 1/height
uniform float4 resolveParams; // width, height, perspectiveFlag, hasCharLut
Texture2D<float4> albedo;
Texture2D<float4> controlN;
Texture2D<float4> controlM;
Texture2D<float4> controlA;
Texture2D<float4> faceLightmap;
Texture2D<float4> stockingAlpha;
Texture2D<float4> stockingId;
Texture2D<float4> stockingNormal;
Texture2D<float4> matcap;
Texture2D<float4> matcapMetal;
Texture2D<float4> charLut;
Texture2D<float> shadowMap;
Texture2D<float4> zzzHdrColor;
Texture2D<float4> zzzRimTarget;
Texture2D<float4> zzzNormalTarget;
Texture2DMS<float> zzzDepthMs;
SamplerState surfaceSampler;

Texture2D<float4> hitSource;
RWStructuredBuffer<uint> hitWords;

[shader("compute")]
[numthreads(8, 8, 1)]
void packHitMask(uint3 id : SV_DispatchThreadID)
{
    uint width, height;
    hitSource.GetDimensions(width, height);
    uint wordsPerRow = (width + 31) / 32;
    if (id.x >= wordsPerRow || id.y >= height) return;

    uint first = id.x * 32;
    uint count = min(32u, width - first);
    uint packed = 0;
    for (uint bit = 0; bit < count; ++bit)
        if (hitSource.Load(int3(first + bit, id.y, 0)).a != 0) packed |= 1u << bit;
    hitWords[id.y * wordsPerRow + id.x] = packed;
}

[shader("vertex")]
float4 shadowVertexMain(Vertex vertex) : SV_Position
{
    float4 position = float4(vertex.position, 1);
    return float4(dot(position, shadowRight), dot(position, shadowUp), dot(position, shadowDepth), 1);
}

[shader("vertex")]
Varyings vertexMain(Vertex vertex)
{
    Varyings output;
    float4 position = float4(vertex.position, 1);
    bool perspective = dot(cameraClipW.xyz, cameraClipW.xyz) > 0;
    float z = perspective ? dot(position, cameraTowardEye) : (0.5 - 0.42 * dot(position, cameraTowardEye));
    output.position = float4(dot(position, cameraRight), dot(position, cameraUp), z,
        perspective ? dot(position, cameraClipW) : 1);
    output.world = vertex.position;
    output.normal = vertex.normal;
    output.uv = vertex.uv;
    return output;
}

float3 srgbToLinear(float3 c)
{
    return pow(max(c, 0.0), 2.2);
}

float3 linearToSrgb(float3 c)
{
    float3 x = saturate(c);
    float3 lo = x * 12.92;
    float3 hi = 1.055 * pow(max(x, 1e-6), 1.0 / 2.4) - 0.055;
    return lerp(hi, lo, step(x, 0.0031308));
}

struct ZzzSlot {
    float3 shallow;
    float3 shadow;
    float3 specColor;
    float3 outlineTint;
    float toonSpec;
    float smoothness;
    int matcapMode;   // 0: none, 1: metal MatCap, 2: stocking MatCap
    float matcapBurst;
    bool isSkin;
    bool isHair;
    bool isLeather;
};

int zzzSlotIndex(float id)
{
    if (id >= 0.8) return 0;
    if (id >= 0.6) return 1;
    if (id >= 0.4) return 2;
    if (id >= 0.2) return 3;
    return 4;
}

ZzzSlot zzzMaterialSlot(bool maid, int atlas, float id)
{
    int s = zzzSlotIndex(id);
    ZzzSlot r;
    r.shallow = float3(0.88, 0.88, 0.92);
    r.shadow = float3(0.74, 0.74, 0.82);
    r.specColor = float3(1.0, 1.0, 1.0);
    r.outlineTint = float3(0.36, 0.36, 0.42);
    r.toonSpec = 0.05;
    r.smoothness = 0.05;
    r.matcapMode = 0;
    r.matcapBurst = 0.0;
    r.isSkin = false;
    r.isHair = false;
    r.isLeather = false;

    if (!maid) {
        if (atlas == 0) {
            if (s == 0) {
                r.shallow = float3(0.922, 0.886, 0.886); r.shadow = float3(0.878, 0.800, 0.800);
                r.outlineTint = float3(0.68, 0.44, 0.42); r.toonSpec = 0.04; r.smoothness = 0.10; r.isSkin = true;
            } else if (s == 1) {
                r.shallow = float3(0.785, 0.804, 0.900); r.shadow = float3(0.681, 0.706, 0.851);
                r.specColor = float3(0.698, 0.855, 1.000); r.outlineTint = float3(0.30, 0.31, 0.38);
                r.toonSpec = 0.12; r.matcapMode = 1; r.matcapBurst = 0.32;
            } else if (s == 2) {
                r.shallow = float3(0.614, 0.637, 0.689); r.shadow = float3(0.486, 0.500, 0.557);
                r.specColor = float3(0.759, 0.841, 1.000); r.outlineTint = float3(0.28, 0.30, 0.36);
                r.toonSpec = 0.14; r.smoothness = 0.10; r.matcapMode = 1; r.matcapBurst = 0.68;
            } else if (s == 3) {
                r.shallow = float3(0.906, 0.647, 0.534); r.shadow = float3(0.651, 0.520, 0.482);
                r.outlineTint = float3(0.48, 0.28, 0.28); r.toonSpec = 0.10; r.smoothness = 0.10;
            } else {
                r.shallow = float3(0.857, 0.857, 0.952); r.shadow = float3(0.699, 0.685, 0.830);
                r.toonSpec = 0.01;
            }
        } else if (atlas == 1) {
            if (s == 0) {
                r.shallow = float3(0.953, 0.886, 0.863); r.shadow = float3(0.859, 0.757, 0.776);
                r.specColor = float3(0.945, 0.897, 0.824); r.outlineTint = float3(0.30, 0.28, 0.32);
                r.toonSpec = 0.10; r.matcapMode = 2;
            } else if (s == 1) {
                r.shallow = float3(0.915, 0.830, 0.781); r.shadow = float3(0.792, 0.644, 0.594);
                r.specColor = float3(0.745, 0.851, 0.910); r.outlineTint = float3(0.45, 0.20, 0.24);
                r.toonSpec = 0.22;
            } else if (s == 2) {
                r.shallow = float3(0.670, 0.688, 0.736); r.shadow = float3(0.517, 0.527, 0.557);
                r.outlineTint = float3(0.28, 0.30, 0.36); r.toonSpec = 0.12; r.matcapMode = 1; r.matcapBurst = 0.68;
            } else if (s == 3) {
                r.shallow = float3(0.898, 0.812, 0.902); r.shadow = float3(0.682, 0.561, 0.698);
                r.outlineTint = float3(0.24, 0.24, 0.30); r.toonSpec = 0.26; r.isLeather = true;
            } else {
                r.shallow = float3(0.872, 0.857, 0.902); r.shadow = float3(0.781, 0.704, 0.800);
                r.outlineTint = float3(0.18, 0.17, 0.22); r.toonSpec = 0.05; r.isHair = true;
            }
        } else {
            if (s == 0) {
                r.shallow = float3(0.922, 0.886, 0.886); r.shadow = float3(0.878, 0.800, 0.800);
                r.specColor = float3(0.774, 0.682, 0.602); r.outlineTint = float3(0.58, 0.42, 0.42); r.toonSpec = 0.01;
            } else if (s == 1) {
                r.shallow = float3(0.878, 0.886, 0.949); r.shadow = float3(0.808, 0.827, 0.902);
                r.outlineTint = float3(0.46, 0.48, 0.56); r.toonSpec = 0.015;
            } else if (s == 2) {
                r.shallow = float3(0.821, 0.820, 0.910); r.shadow = float3(0.702, 0.686, 0.800);
                r.specColor = float3(0.823, 0.943, 0.892); r.outlineTint = float3(0.24, 0.25, 0.34); r.toonSpec = 0.025;
            } else if (s == 3) {
                r.shallow = float3(0.863, 0.883, 0.929); r.shadow = float3(0.693, 0.686, 0.828);
                r.specColor = float3(0.78, 0.86, 0.92); r.outlineTint = float3(0.28, 0.30, 0.38);
                r.toonSpec = 0.16; r.matcapMode = 1; r.matcapBurst = 0.72;
            } else {
                r.shallow = float3(0.902, 0.742, 0.872); r.shadow = float3(0.734, 0.636, 0.808);
                r.specColor = float3(0.801, 0.602, 0.647); r.toonSpec = 0.02; r.smoothness = 0.10;
            }
        }
    } else {
        if (atlas == 0) {
            if (s == 0) {
                r.shallow = float3(0.922, 0.886, 0.886); r.shadow = float3(0.878, 0.800, 0.800);
                r.outlineTint = float3(0.68, 0.44, 0.42); r.toonSpec = 0.04; r.isSkin = true;
            } else if (s == 1) {
                r.shallow = float3(0.785, 0.804, 0.900); r.shadow = float3(0.740, 0.684, 0.730);
                r.specColor = float3(0.698, 0.855, 1.000); r.outlineTint = float3(0.25, 0.25, 0.30);
                r.toonSpec = 0.12; r.matcapMode = 1; r.matcapBurst = 0.32;
            } else if (s == 2) {
                r.shallow = float3(0.614, 0.637, 0.689); r.shadow = float3(0.486, 0.500, 0.557);
                r.specColor = float3(0.759, 0.841, 1.000); r.outlineTint = float3(0.26, 0.28, 0.34);
                r.toonSpec = 0.15; r.matcapMode = 1; r.matcapBurst = 0.72;
            } else if (s == 3) {
                r.shallow = float3(0.906, 0.647, 0.534); r.shadow = float3(0.651, 0.520, 0.482);
                r.outlineTint = float3(0.42, 0.18, 0.20); r.toonSpec = 0.10;
            } else {
                r.shallow = float3(0.857, 0.857, 0.952); r.shadow = float3(0.699, 0.685, 0.830);
                r.outlineTint = float3(0.46, 0.48, 0.55); r.toonSpec = 0.015;
            }
        } else {
            if (s == 0) {
                r.shallow = float3(0.855, 0.855, 0.953); r.shadow = float3(0.772, 0.765, 0.850);
                r.specColor = float3(0.945, 0.897, 0.824); r.outlineTint = float3(0.36, 0.36, 0.44);
                r.toonSpec = 0.10; r.matcapMode = 1; r.matcapBurst = 0.68;
            } else if (s == 1) {
                r.shallow = float3(0.915, 0.830, 0.781); r.shadow = float3(0.792, 0.644, 0.594);
                r.specColor = float3(0.745, 0.851, 0.910); r.outlineTint = float3(0.45, 0.20, 0.24);
                r.toonSpec = 0.22;
            } else if (s == 2) {
                r.shallow = float3(0.670, 0.688, 0.736); r.shadow = float3(0.517, 0.527, 0.557);
                r.outlineTint = float3(0.22, 0.22, 0.28); r.toonSpec = 0.24; r.isLeather = true;
            } else if (s == 3) {
                r.shallow = float3(0.960, 0.889, 0.865); r.shadow = float3(0.859, 0.757, 0.776);
                r.outlineTint = float3(0.28, 0.26, 0.32); r.toonSpec = 0.10; r.matcapMode = 2;
            } else {
                r.shallow = float3(0.900, 0.900, 0.900); r.shadow = float3(0.800, 0.800, 0.800);
                r.outlineTint = float3(0.18, 0.17, 0.22); r.toonSpec = 0.05; r.isHair = true;
            }
        }
    }
    r.shallow = srgbToLinear(r.shallow);
    r.shadow = srgbToLinear(r.shadow);
    r.specColor = srgbToLinear(r.specColor);
    r.outlineTint = srgbToLinear(r.outlineTint);
    return r;
}

[shader("vertex")]
OutlineVaryings outlineVertexMain(Vertex vertex)
{
    OutlineVaryings output;
    float4 position = float4(vertex.position, 1);
    bool perspective = dot(cameraClipW.xyz, cameraClipW.xyz) > 0;
    float z = perspective ? dot(position, cameraTowardEye) : (0.5 - 0.42 * dot(position, cameraTowardEye));
    float w = perspective ? dot(position, cameraClipW) : 1.0;
    float4 clipPos = float4(dot(position, cameraRight), dot(position, cameraUp), z, w);

    float3 sn = normalize(vertex.smoothNormal);
    float2 clipN = float2(dot(sn, cameraRight.xyz), dot(sn, cameraUp.xyz));
    float2 pxN = clipN * viewportSize.xy;
    float pxLen = length(pxN);
    float2 dir = pxLen > 1e-5 ? (pxN / pxLen) : float2(0.0, 0.0);

    float refDist = cameraPosition.w > 0.1 ? cameraPosition.w : 2.4;
    float distFactor = perspective ? clamp(refDist / max(distance(cameraPosition.xyz, vertex.position), 0.7), 0.65, 1.15) : 1.0;
    float widthPx = zzzParams.z * clamp(min(viewportSize.x, viewportSize.y) / 920.0, 0.55, 1.22) * distFactor;
    clipPos.xy += dir * (widthPx * 2.0 * viewportSize.zw) * clipPos.w;
    clipPos.z += (perspective ? 0.00028 : 0.00045) * clipPos.w;

    output.position = clipPos;
    output.world = vertex.position;
    output.uv = vertex.uv;
    return output;
}

float3 applyZzzLut(float3 linearColor)
{
    // ZZZ InternalLut_Char_1024x32 (32^3 strip, B=slice, R=tile U, G=V; D3D12 V=0 top).
    float3 enc = saturate(log2(max(linearColor.zxy, 0.0) * 5.55555582 + 0.0479959995) * 0.0734997839 + 0.386036009);
    float3 coord = enc * 31.0;
    float slice0 = floor(coord.x);
    float slice1 = min(slice0 + 1.0, 31.0);
    float frac = coord.x - slice0;
    float u0 = (slice0 * 32.0 + coord.y + 0.5) / 1024.0;
    float u1 = (slice1 * 32.0 + coord.y + 0.5) / 1024.0;
    float v = (coord.z + 0.5) / 32.0;
    float3 c0 = charLut.SampleLevel(surfaceSampler, float2(u0, v), 0).rgb;
    float3 c1 = charLut.SampleLevel(surfaceSampler, float2(u1, v), 0).rgb;
    return saturate(lerp(c0, c1, frac));
}

float3 safeNormalize(float3 v, float3 fallback)
{
    float lenSq = dot(v, v);
    return (lenSq > 1e-8) ? (v * rsqrt(lenSq)) : fallback;
}

float3 showcaseCameraDirection(float3 camDir)
{
    // Reconstruct orthonormal camera basis (R = screen-right, U = screen-up, toEye = toward-camera)
    // from already-bound camera uniforms across both ortho and perspective, unified and non-unified cameras.
    float3 R = safeNormalize(cameraRight.xyz, float3(1.0, 0.0, 0.0));
    float3 U = safeNormalize(cameraUp.xyz, float3(0.0, 1.0, 0.0));
    bool perspective = dot(cameraClipW.xyz, cameraClipW.xyz) > 1e-8;
    float3 fallbackToEye = safeNormalize(cross(R, U), float3(0.0, 0.0, 1.0));
    float3 toEye = safeNormalize(perspective ? -cameraClipW.xyz : cameraTowardEye.xyz, fallbackToEye);
    return safeNormalize(R * camDir.x + U * camDir.y + toEye * camDir.z, toEye);
}

// Measured ZZZ UI showcase lights in camera space (right, up, toEye):
// - Body/clothes/skin (NapAvatarUI cb3[81], Face non-SDF PS cb3[50]): +88.33 deg right, +8.59 deg elevation.
// - Face SDF (NapAvatarUIFace VS EntityGpuDataBuffer[0]) & hair-on-face stencil (cb0[167]): +67.00 deg right, 0.00 deg elevation.
// - Hair specular (NapAvatarUI cb3[82]): +48.79 deg right, -11.46 deg elevation.
float3 avatarBodyLightDirection()
{
    return showcaseCameraDirection(float3(0.988349, 0.149438, 0.028872));
}

float3 avatarFaceLightDirection()
{
    return showcaseCameraDirection(float3(0.920505, 0.0, 0.390731));
}

float3 avatarHairLightDirection()
{
    return showcaseCameraDirection(float3(0.737334, -0.198669, 0.645654));
}

float3 avatarPropLightDirection()
{
    // Camera-aligned showcase fill for seated props (chair, lollipop) and non-ZZZ fallback.
    return showcaseCameraDirection(float3(0.78, 0.52, 0.35));
}

float sampleAvatarSelfShadow(float3 worldPos, float3 normal, float3 lightDir)
{
    float ndotl = dot(normal, lightDir);
    if (ndotl <= -0.05) return 0.0;
    float slope = saturate(1.0 - max(ndotl, 0.0));
    float3 biased = worldPos + normal * (0.0045 + 0.0045 * slope) + lightDir * 0.0025;
    float4 p = float4(biased, 1.0);
    float2 uv = float2(dot(p, shadowRight) * 0.5 + 0.5, 0.5 - dot(p, shadowUp) * 0.5);
    float receiverZ = dot(p, shadowDepth) - (0.0018 + 0.0022 * slope);
    if (any(uv < 0.002) || any(uv > 0.998) || receiverZ <= 0.0 || receiverZ >= 1.0) return 1.0;

    static const float2 disk[9] = {
        float2( 0.000,  0.000),
        float2( 0.850,  0.000), float2(-0.850,  0.000),
        float2( 0.000,  0.850), float2( 0.000, -0.850),
        float2( 0.600,  0.600), float2(-0.600,  0.600),
        float2( 0.600, -0.600), float2(-0.600, -0.600)
    };
    float radius = 3.2 / 2048.0;
    float vis = 0.0;
    for (int i = 0; i < 9; ++i) {
        int2 texel = clamp(int2((uv + disk[i] * radius) * 2048.0), int2(0, 0), int2(2047, 2047));
        float d = shadowMap.Load(int3(texel, 0));
        vis += (receiverZ <= d) ? 1.0 : 0.0;
    }
    return vis / 9.0;
}

[shader("fragment")]
float4 outlineFragmentMain(OutlineVaryings input) : SV_Target
{
    float4 sampled = albedo.Sample(surfaceSampler, input.uv) * baseColor;
    if (material.x == 1) clip(sampled.a - material.y);

    int kind = int(zzzParams.x + 0.5);
    int atlas = int(zzzParams.y + 0.5);
    bool maid = material.w > 0.5;
    float3 tint = srgbToLinear(float3(0.68, 0.48, 0.46));
    if (kind == 4) {
        float id = controlM.Sample(surfaceSampler, input.uv).r;
        tint = zzzMaterialSlot(maid, atlas, id).outlineTint;
    } else if (kind == 5) {
        tint = srgbToLinear(float3(0.16, 0.22, 0.16));
    }
    float3 color = sampled.rgb * lerp(tint, float3(1.0, 1.0, 1.0), 0.10);
    color = linearToSrgb(color);
    return float4(color, 1.0);
}

void computeTBN(Varyings input, float3 normal, out float3 tangent, out float3 bitangent, out float scale)
{
    float3 p1 = ddx(input.world);
    float3 p2 = ddy(input.world);
    float2 u1 = ddx(input.uv);
    float2 u2 = ddy(input.uv);
    float3 q1 = cross(p2, normal);
    float3 q2 = cross(normal, p1);
    tangent = q1 * u1.x + q2 * u2.x;
    bitangent = q1 * u1.y + q2 * u2.y;
    scale = rsqrt(max(max(dot(tangent, tangent), dot(bitangent, bitangent)), 1e-12));
}

float3 stockingShade(Varyings input, float3 normal, float3 color)
{
    float3 tangent, bitangent;
    float scale;
    computeTBN(input, normal, tangent, bitangent, scale);
    float2 xy = stockingNormal.Sample(surfaceSampler, input.uv).rg * 2 - 1;
    float3 mapped = normalize((tangent * xy.x + bitangent * xy.y) * scale +
        normal * sqrt(saturate(1 - dot(xy, xy))));
    float3 right = normalize(cameraRight.xyz);
    float3 up = normalize(cameraUp.xyz);
    float2 viewNormal = float2(dot(mapped, right), dot(mapped, up));
    float2 projectedV = float2(dot(bitangent, right), dot(bitangent, up)) * scale;
    float lengthV = length(projectedV);
    float2 along = projectedV / max(lengthV, 1e-4);
    float2 weaveNormal = float2(dot(viewNormal, float2(along.y, -along.x)), dot(viewNormal, along));
    viewNormal = lerp(viewNormal, weaveNormal, smoothstep(0.1, 0.35, lengthV));
    bool maid = material.w > 0;
    // Gentle cylindrical focus keeps sheer leg flanks rich without collapsing into an oily streak.
    float vx = clamp(viewNormal.x * (maid ? 1.10 : 1.06), -0.96, 0.96);
    float2 uv = (float2(vx, viewNormal.y) * 0.5 + 0.5) * 0.5;
    // In D3D12 (V=0 at top), uv.y in [0, 0.5] matches Blender's matcap_v_flip=true
    // upper bright highlight quadrant for School; Maid keeps the lower quadrant (1 - uv.y).
    float4 cap = matcap.Sample(surfaceSampler, float2(uv.x, maid ? (1.0 - uv.y) : uv.y));
    float mask = stockingAlpha.Sample(surfaceSampler, input.uv).b;
    float weight = saturate(mask * cap.a * (maid ? 1.0 : 0.82));
    float facing = saturate(1.0 - abs(vx));
    float3 result;
    if (maid) {
        float3 sheen = cap.rgb * 0.72 * float3(0.96, 0.80, 0.77);
        float wrap = lerp(0.60, 1.0, pow(facing, 0.75));
        result = lerp(color * lerp(0.78, 1.0, facing), sheen * wrap, weight);
    } else if (headForward.w > 0.5) {
        // Soft velvety sheer stockings calibrated to ZZZ InternalLut_Char + IEC sRGB:
        // plum-charcoal flanks (B > R > G, ~sRGB 60,55,66) rising broadly into warm rosy-taupe
        // skin-through center sheen (R > B > G, ~sRGB 110,98,104) without harsh metallic streaks.
        float sheenCurve = pow(max(cap.rgb.r, 0.0), 0.88);
        float centerFocus = pow(facing, 0.48);
        float3 warmSheen = float3(1.03, 0.90, 0.91) * (sheenCurve * 0.84) * lerp(0.55, 1.0, centerFocus);
        float3 edgeBase = color * lerp(float3(0.78, 0.68, 0.92), float3(1.04, 0.92, 0.94), centerFocus);
        result = lerp(edgeBase, warmSheen, weight * lerp(0.46, 0.80, centerFocus));
        result = pow(max(result, 0.0), 1.04) * float3(0.80, 0.74, 0.76);
    } else {
        float3 sheen = pow(max(cap.rgb, 0.0), 1.5) * 1.4 * float3(0.945, 0.784, 0.757);
        result = lerp(color, sheen, weight);
        result = pow(max(result, 0.0), 1.12157) * float3(0.332, 0.360, 0.453);
    }
    float id = stockingId.Sample(surfaceSampler, input.uv).r;
    return lerp(color, result, maid ? step(0.2, id) * (1 - step(0.4, id)) : step(0.8, id));
}

float3 blendMatcapOverlay(float3 baseCol, float3 mcCol, float burst, float alpha)
{
    // Exact Slang port of NapAvatarUI MatCap BlendMode=2 (Photoshop Overlay in albedo space).
    float3 c = saturate((mcCol - 0.5) * burst + mcCol);
    c = lerp(float3(0.5, 0.5, 0.5), c, saturate(alpha));
    float3 lo = 2.0 * baseCol * c;
    float3 hi = 1.0 - 2.0 * (1.0 - baseCol) * (1.0 - c);
    return lerp(lo, hi, step(0.5, baseCol));
}

float3 applyTerminatorSat(float3 albedoColor, float ndotl, float strength)
{
    // Exact Slang port of NapAvatarUI shadow-terminator saturation boost (luma-adaptive power).
    float luma = dot(albedoColor, float3(0.29, 0.60, 0.11));
    float satExp = luma * 0.2875 + 1.4375;
    float band = saturate(1.0 - abs(ndotl) * 3.0);
    float3 boosted = pow(max(albedoColor, 1e-4), satExp);
    return lerp(albedoColor, boosted, band * strength);
}

float3 zzzBodyShade(Varyings input, float3 normal, float3 albedoColor, float3 lightDir, float3 V,
    float selfShadow, float3 keyTint, float3 ambientTint,
    out float3 postRim, out float3 outNormal, out float outRimMask)
{
    bool maid = material.w > 0.5;
    int atlas = int(zzzParams.y + 0.5);
    float4 nTex = controlN.Sample(surfaceSampler, input.uv);
    float4 mTex = controlM.Sample(surfaceSampler, input.uv);
    float4 aTex = controlA.Sample(surfaceSampler, input.uv);
    ZzzSlot slot = zzzMaterialSlot(maid, atlas, mTex.r);

    float3 tangent, bitangent;
    float scale;
    computeTBN(input, normal, tangent, bitangent, scale);
    float2 nXY = (nTex.rg * 2.0 - 1.0) * (slot.isSkin ? 0.45 : 0.80);
    float nZ = sqrt(saturate(1.0 - dot(nXY, nXY)));
    float3 mapped = normalize((tangent * nXY.x + bitangent * nXY.y) * scale + normal * nZ);
    outNormal = mapped;

    float ndotl = dot(mapped, lightDir);
    float aoBias = (nTex.b - 0.5) * 2.0;
    bool zzzSchoolSocks = (!maid && slot.matcapMode == 2 && material.z > 0.5);
    float shad = ndotl * lerp(0.55, 1.0, selfShadow) + aoBias * 1.45 - (1.0 - selfShadow) * 0.32 - (zzzSchoolSocks ? 0.16 : 0.0);
    float w = max(slot.smoothness * 1.8, 0.08);
    float toShallow = smoothstep(-0.18 - w, -0.18 + w, shad);
    float toLit = smoothstep(0.24 - w, 0.24 + w, shad);
    float3 ramp = lerp(slot.shadow, slot.shallow, toShallow);
    ramp = lerp(ramp, float3(1.0, 1.0, 1.0), toLit);

    // NapAvatarUI order: apply MatCap (Stockings BlendMode=0 Lerp / Metal BlendMode=2 Overlay)
    // and terminator saturation to albedo BEFORE lighting.
    float3 baseAlbedo = albedoColor;
    float mcMask = saturate(aTex.b) * slot.matcapBurst;
    if (zzzSchoolSocks) {
        // Exact NapAvatarUI (EID 835) stocking MatCap (BlendMode=0 Lerp, MatCapRefractDepth=0.5):
        // Applied BEFORE 3-band toon lighting so the sharp vertical center silk ribbon (U=0.25)
        // combines with the directional shadow->shallow->lit terminator into multi-band vertical leg lines.
        float3 camR = normalize(cameraRight.xyz);
        float3 camU = normalize(cameraUp.xyz);
        float2 mcUv = (float2(dot(mapped, camR), dot(mapped, camU)) * 0.5 + 0.5) * 0.5;
        float4 cap = matcap.Sample(surfaceSampler, float2(mcUv.x, 1.0 - mcUv.y));
        float3 sockCap = pow(max(cap.rgb, 0.0), 1.24) * 0.94;
        float sockWeight = saturate(aTex.b * cap.a * 0.78);
        baseAlbedo = lerp(baseAlbedo, sockCap * float3(0.945, 0.784, 0.757), sockWeight);
    } else if (slot.matcapMode == 1 && mcMask > 0.01) {
        float3 camR = normalize(cameraRight.xyz);
        float3 camU = normalize(cameraUp.xyz);
        float2 mcUv = float2(dot(mapped, camR) * 0.5 + 0.5, 0.5 - dot(mapped, camU) * 0.5);
        float3 mc = matcapMetal.Sample(surfaceSampler, mcUv).rgb * slot.specColor;
        float metal = saturate(mTex.g * 3.0);
        baseAlbedo = blendMatcapOverlay(baseAlbedo, mc, 0.35 + 0.45 * metal, mcMask * (0.45 + 0.35 * metal));
    }
    if (slot.matcapMode != 2 || zzzSchoolSocks) {
        baseAlbedo = applyTerminatorSat(baseAlbedo, ndotl, slot.isSkin ? 0.32 : (slot.isHair ? 0.28 : (zzzSchoolSocks ? 0.30 : 0.22)));
    }

    // ZZZ UI studio lighting bands: rosy-clean key, subtle mauve shallow transition, cool lavender shadow + blue-slate ambient floor.
    float3 shallowTint = float3(0.800, 0.720, 0.7484);
    float3 shadowTint = float3(0.776, 0.760, 0.800);
    float3 litTint = lerp(shadowTint, shallowTint, toShallow);
    litTint = lerp(litTint, keyTint, toLit);
    float3 ambientFloor = float3(0.0467, 0.0705, 0.0943);
    float3 specKeyTint = float3(1.000, 0.985, 0.920);

    // NapAvatarUI PBR metallic split (diffuse = (1 - 0.96*M) * albedo, F0 = lerp(0.04, albedo, M)).
    float metallic = (slot.isSkin || slot.matcapMode == 2) ? 0.0 : saturate(mTex.g);
    float3 diffAlbedo = baseAlbedo * (1.0 - 0.96 * metallic);
    float3 f0 = lerp(float3(0.04, 0.04, 0.04), baseAlbedo, metallic);
    float3 color = diffAlbedo * (ramp * litTint + ambientFloor);

    // Maid Stocking MatCap (calibrated velvety sheer weave).
    if (slot.matcapMode == 2 && material.z > 0.5 && maid) {
        float3 sockLight = lerp(slot.shadow * ambientTint, keyTint, toLit) + ambientFloor * 0.65;
        float3 baseForSocks = albedoColor * lerp(0.72, 0.96, toLit) * sockLight;
        color = stockingShade(input, normal, baseForSocks);
        float sockOcc = lerp(0.68, 1.0, smoothstep(0.0, 1.0, selfShadow));
        color *= float3(0.96, 0.94, 0.96) * sockOcc;
    }

    // Specular: NapAvatarUI hair angel-ring (cb3[82] in showcase) & wrapped GGX (with patent-leather shoe treatment).
    bool isSchoolLoafer = (!maid && atlas == 2 && mTex.r >= 0.4 && mTex.r < 0.6 && mTex.b > 0.25);
    bool isShoeLeather = slot.isLeather || isSchoolLoafer;
    float3 specLightDir = slot.isHair ? avatarHairLightDirection() : lightDir;
    float3 H = normalize(specLightDir + V);
    float ndoth = saturate(dot(mapped, H));
    if (slot.isHair) {
        float hairNdotl = dot(mapped, specLightDir);
        float hTerm = ndoth * 0.5 + 0.5;
        float lFade = sqrt(saturate(hairNdotl * 0.5 + 0.5));
        float hairBand = saturate((mTex.b - (1.0 - hTerm * lFade) + 0.02) / 0.26);
        float viewFocus = smoothstep(0.32, 0.78, ndoth) * smoothstep(0.15, 0.65, mTex.b);
        float3 hairSpec = (baseAlbedo * 0.55 + float3(0.11, 0.115, 0.135)) * (hairBand * viewFocus * 0.48) * specKeyTint;
        color += hairSpec * lerp(0.40, 1.0, selfShadow);
    } else if (!slot.isSkin && slot.matcapMode != 2) {
        if (isSchoolLoafer) {
            // School navy leather loafers: keep rich midnight-navy diffuse (p50 ~ 18,24,38) + broad cool-blue glossy reflection.
            float litFactor = toLit * lerp(0.65, 1.0, selfShadow);
            color = color * float3(0.24, 0.30, 0.44) * lerp(0.52, 1.15, litFactor) + float3(0.001, 0.002, 0.006);
            float3 camR = normalize(cameraRight.xyz);
            float3 camU = normalize(cameraUp.xyz);
            float2 mcUv = float2(dot(mapped, camR) * 0.5 + 0.5, 0.5 - dot(mapped, camU) * 0.5);
            float3 mc = matcapMetal.Sample(surfaceSampler, mcUv).rgb;
            float broadSpec = pow(ndoth, 16.0);
            float crispBand = smoothstep(0.26, 0.54, broadSpec);
            float glossMask = saturate(mTex.b * 2.1);
            float3 leatherRefl = float3(0.76, 0.86, 1.00) * (crispBand * 0.24 + broadSpec * 0.10) * glossMask * specKeyTint;
            float3 envGloss = mc * float3(0.55, 0.68, 0.88) * (pow(1.0 - saturate(dot(mapped, V)), 2.2) * 0.20 * glossMask * saturate(mapped.y * 0.6 + 0.5));
            color += (leatherRefl + envGloss) * lerp(0.40, 1.0, selfShadow);
        } else if (slot.isLeather) {
            color = color * lerp(0.11, 0.21, toLit * lerp(0.65, 1.0, selfShadow)) + float3(0.001, 0.002, 0.005);
            float rough = clamp((1.0 - aTex.g) * 0.34, 0.11, 0.28);
            float specPow = exp2(lerp(9.4, 4.8, rough));
            float rawSpec = pow(ndoth, specPow);
            float crispSpec = lerp(rawSpec, smoothstep(0.16, 0.34, rawSpec), 0.65);
            float specMask = saturate(mTex.b * 3.0 + 0.40);
            float3 shoeSpec = float3(0.76, 0.88, 1.00) * crispSpec * specMask * (slot.toonSpec * 4.2) * specKeyTint;
            color += shoeSpec * saturate(ndotl * 1.6 + 0.30) * lerp(0.35, 1.0, selfShadow);
        } else {
            // NapAvatarUI wrapped GGX specular (wrap(x) = saturate(x * 0.75 + 0.25)).
            float rough = clamp(1.0 - aTex.g, 0.10, 0.94);
            float r2 = rough * rough;
            float a2 = r2 * r2;
            float wNdotL = saturate(ndotl * 0.75 + 0.25);
            float wNdotH = saturate(dot(mapped, H) * 0.75 + 0.25);
            float wLdotH = saturate(dot(lightDir, H) * 0.75 + 0.25);
            float dDenom = wNdotH * wNdotH * (a2 - 1.0) + 1.00001;
            float ggx = a2 / (dDenom * dDenom * max(wLdotH * wLdotH, 0.1) * (r2 * 4.0 + 2.0));
            float specTerm = min(ggx * 0.32, 2.4);
            float specMask = saturate(mTex.b * 2.4 + metallic * 1.6);
            float3 spec = f0 * slot.specColor * specTerm * specMask * (slot.toonSpec * 4.5) * wNdotL * specKeyTint;
            color += spec * lerp(0.35, 1.0, selfShadow);
            if (metallic > 0.15) {
                // Metallic environment tint boost from MatCap highlight
                color += baseAlbedo * slot.specColor * (metallic * 0.22 * litTint);
            }
        }
    }

    // Rim color for post-LUT DeferredShading directional Fresnel + Screen-Space Depth Rim (matches NapAvatarUI RT1).
    float ndotv = saturate(dot(mapped, V));
    float notUnderside = smoothstep(-0.38, 0.05, mapped.y);
    float rimLightGate = smoothstep(-0.08, 0.62, dot(mapped, lightDir)) * lerp(0.45, 1.0, selfShadow);
    float grazing = pow(1.0 - ndotv, zzzSchoolSocks ? 2.6 : 2.8);
    float3 warmRim = float3(1.000, 0.875, 0.850);
    float3 coolRim = float3(0.702529, 0.674118, 0.749020);
    float3 rimTint = zzzSchoolSocks
        ? lerp(coolRim, float3(0.92, 0.90, 0.95), toLit)
        : lerp(baseAlbedo * 0.55 + float3(0.10, 0.11, 0.14), lerp(coolRim, warmRim, toLit), 0.72);
    float matRimScale = slot.isSkin ? 0.18 : (slot.isHair ? 0.34 : (zzzSchoolSocks ? 0.42 : (slot.matcapMode == 2 ? 0.18 : (isShoeLeather ? 0.22 : 0.28))));
    // Directional grazing rim encoded into RT1 (decoded as (rim * 5)^2 in zzzResolveFragmentMain):
    // Lights upper/right-side contours (including vertical legs) while keeping undersides zero.
    float dirWeight = rimLightGate * notUnderside;
    postRim = rimTint * (matRimScale * dirWeight * grazing);
    outRimMask = (slot.isSkin ? 0.35 : (zzzSchoolSocks ? 0.88 : (slot.matcapMode == 2 ? 0.45 : (isShoeLeather ? 0.45 : 0.72)))) * dirWeight;

    return color;
}

float3 zzzFaceShade(Varyings input, float3 normal, float3 albedoColor, float3 lightDir, float3 V,
    float selfShadow, float3 keyTint)
{
    float3 hf = normalize(headForward.xyz);
    float3 hr = normalize(headRight.xyz);
    float rdotl = dot(lightDir, hr);
    float fdotl = dot(lightDir, hf);
    float2 lProj = float2(rdotl, fdotl);
    float lLen = length(lProj);
    if (lLen > 1e-4) lProj /= lLen;

    float2 flUv = (lProj.x >= 0.0) ? input.uv : float2(1.0 - input.uv.x, input.uv.y);
    float4 fl = faceLightmap.Sample(surfaceSampler, flUv);

    // Map horizontal angle to SDF threshold so side-lit cheeks show crisp ZZZ anime half-shadow.
    float threshold = 1.0 - (lProj.y * 0.5 + 0.5);
    float sdf = fl.r * 0.96 + 0.01;
    float shadowShift = (1.0 - selfShadow) * 0.16;
    float lit = smoothstep(threshold + shadowShift - 0.045, threshold + shadowShift + 0.045, sdf);
    float faceAo = lerp(0.92, 1.0, fl.a);

    // In-game NapAvatarUIFace skin shadow tint (cb3[44] = (0.880, 0.784, 0.784) linear);
    // avoid multiplying by ambientTint so shaded cheeks retain ZZZ's luminous ~80%-lit look.
    float3 faceShadow = float3(0.880, 0.784, 0.784);
    float3 ramp = lerp(faceShadow, float3(1.0, 1.0, 1.0), lit) * faceAo;
    float3 ambientFloor = float3(0.0467, 0.0705, 0.0943) * 0.72;
    float3 color = albedoColor * (ramp * keyTint + ambientFloor);

    // Subtle nose / cheek highlight from face lightmap G channel.
    float3 H = normalize(lightDir + V);
    float noseMask = smoothstep(0.55, 0.78, fl.g) * step(0.42, input.uv.x) * step(input.uv.x, 0.58);
    color += float3(0.10, 0.09, 0.09) * noseMask * pow(saturate(dot(normal, H)), 12.0) * lit * keyTint;

    // In-game NapAvatarUIFace writes zero deferred rim (o1 = 0).
    return color;
}

float3 zzzEyeShade(float3 albedoColor, float3 keyTint, float3 ambientTint, int kind, float selfShadow)
{
    float3 env = lerp(ambientTint, keyTint, lerp(0.55, 0.85, selfShadow));
    if (kind == 2) {
        // Keep iris, sclera and eye highlights crisp and luminous like ZZZ.
        return albedoColor * lerp(float3(1.0, 1.0, 1.0), env, 0.35) * 1.04;
    }
    return albedoColor * lerp(float3(1.0, 1.0, 1.0), env, 0.55);
}

float3 zzzAccessoryShade(float3 normal, float3 albedoColor, float3 lightDir, float3 V,
    float3 keyTint, float3 ambientTint, out float3 postRim, out float3 outNormal, out float outRimMask)
{
    outNormal = normal;
    float ndotl = dot(normal, lightDir);
    float halfLambert = ndotl * 0.5 + 0.5;
    float toShallow = smoothstep(0.32, 0.52, halfLambert);
    float toLit = smoothstep(0.52, 0.72, halfLambert);

    float3 shadowTint = srgbToLinear(float3(0.72, 0.74, 0.82));
    float3 shallowTint = srgbToLinear(float3(0.88, 0.90, 0.92));
    float3 ramp = lerp(shadowTint, shallowTint, toShallow);
    ramp = lerp(ramp, float3(1.0, 1.0, 1.0), toLit);

    float3 envTint = lerp(ambientTint, keyTint, toLit);
    float3 color = albedoColor * (ramp * envTint + float3(0.032, 0.044, 0.054));

    // Gentle waxy watermelon rind specular highlight on the lit side
    float3 H = normalize(lightDir + V);
    float ndoth = saturate(dot(normal, H));
    float spec = pow(ndoth, 28.0) * smoothstep(0.10, 0.65, ndotl);
    color += float3(0.16, 0.18, 0.14) * spec * keyTint;

    // Subtle directional rim matching ZZZ character materials
    float ndotv = saturate(dot(normal, V));
    float notUnderside = smoothstep(-0.35, 0.10, normal.y);
    float rimLightGate = smoothstep(-0.08, 0.62, ndotl);
    float grazing = pow(1.0 - ndotv, 2.8);
    float dirWeight = rimLightGate * notUnderside;
    float3 rimTint = lerp(albedoColor * 0.55 + float3(0.12, 0.14, 0.12), float3(0.92, 0.96, 0.86), 0.65);
    postRim = rimTint * (0.24 * dirWeight * grazing);
    outRimMask = 0.58 * dirWeight;
    return color;
}

[shader("fragment")]
float4 fragmentMain(Varyings input, bool frontFace : SV_IsFrontFace) : SV_Target
{
    float4 sampled = albedo.Sample(surfaceSampler, input.uv) * baseColor;
    if (material.x == 1) clip(sampled.a - material.y);
    float alpha = material.x == 2 ? sampled.a : 1;
    float3 normal = normalize(input.normal) * (frontFace ? 1 : -1);
    float3 color;
    int zzzKind = int(zzzParams.x + 0.5);
    if (zzzKind > 0 && zzzParams.w > 0.5) {
        bool perspective = dot(cameraClipW.xyz, cameraClipW.xyz) > 0;
        float3 V = perspective ? normalize(cameraPosition.xyz - input.world) : normalize(cameraTowardEye.xyz);
        float3 bodyLightDir = avatarBodyLightDirection();
        float3 faceLightDir = avatarFaceLightDirection();
        // Match ZZZ UI showcase (cb0[24].w = 0, BlackShadowMap): body/clothes/hair selfShadow = 1.0;
        // keep subtle hair-on-face shadow pass (NapStencilShadowCaster, +67 deg / 0 deg) for face/eye details.
        float rawShadow = (zzzKind == 1 || zzzKind == 3) ? sampleAvatarSelfShadow(input.world, normal, faceLightDir) : 1.0;
        float3 keyTint = float3(1.000, 0.950, 0.966);
        float3 ambientTint = float3(0.776, 0.760, 0.800);
        float3 postRim = float3(0.0, 0.0, 0.0);
        float3 outNormal = normal;
        float outRimMask = 0.0;
        if (zzzKind == 1) {
            color = zzzFaceShade(input, normal, sampled.rgb, faceLightDir, V, lerp(0.86, 1.0, rawShadow), keyTint);
        } else if (zzzKind == 2 || zzzKind == 3) {
            color = zzzEyeShade(sampled.rgb, keyTint, ambientTint, zzzKind, zzzKind == 2 ? 1.0 : lerp(0.75, 1.0, rawShadow));
        } else if (zzzKind == 5) {
            color = zzzAccessoryShade(normal, sampled.rgb, bodyLightDir, V, keyTint, ambientTint, postRim, outNormal, outRimMask);
        } else {
            color = zzzBodyShade(input, normal, sampled.rgb, bodyLightDir, V, 1.0, keyTint, ambientTint, postRim, outNormal, outRimMask);
        }
        if (headForward.w > 0.5) {
            // Full InternalLut_Char for non-emissive body/face; partial bypass for luminous eyes.
            float lutMix = (zzzKind == 2) ? 0.35 : ((zzzKind == 3) ? 0.85 : 1.0);
            color = lerp(color, applyZzzLut(color), lutMix);
        }
        color += postRim;
    } else {
        float light = smoothstep(-0.1, 0.55, dot(normal, avatarPropLightDirection()));
        color = sampled.rgb * lerp(float3(0.70, 0.72, 0.81), float3(1.03, 1.01, 0.99), light);
        if (material.z > 0) color = stockingShade(input, normal, color);
    }
    // The desktop compositor expects alpha in display space and RGB already
    // multiplied by it. MSAA then resolves the silhouette in that same space.
    color = linearToSrgb(color);
    return float4(color * alpha, alpha);
}

// ---------------------------------------------------------------------------
// ZZZ-equivalent multi-pass character pipeline (NapAvatarUI GBuffer -> DeferredShading + UberPost)
// ---------------------------------------------------------------------------

[shader("vertex")]
FullscreenVaryings zzzResolveVertexMain(uint vertexId : SV_VertexID)
{
    FullscreenVaryings output;
    float2 uv = float2((vertexId << 1) & 2, vertexId & 2);
    output.position = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    output.uv = uv;
    return output;
}

[shader("fragment")]
ZzzGbufferOut zzzGbufferFragmentMain(Varyings input, bool frontFace : SV_IsFrontFace)
{
    float4 sampled = albedo.Sample(surfaceSampler, input.uv) * baseColor;
    if (material.x == 1) clip(sampled.a - material.y);
    float alpha = material.x == 2 ? sampled.a : 1.0;
    float3 normal = normalize(input.normal) * (frontFace ? 1.0 : -1.0);

    bool perspective = dot(cameraClipW.xyz, cameraClipW.xyz) > 0.0;
    float3 V = perspective ? normalize(cameraPosition.xyz - input.world) : normalize(cameraTowardEye.xyz);
    float3 bodyLightDir = avatarBodyLightDirection();
    float3 faceLightDir = avatarFaceLightDirection();
    int zzzKind = int(zzzParams.x + 0.5);
    // Match ZZZ UI showcase (cb0[24].w = 0, BlackShadowMap): body/clothes/hair selfShadow = 1.0;
    // keep subtle hair-on-face shadow pass (NapStencilShadowCaster, +67 deg / 0 deg) for face/eye details.
    float rawShadow = (zzzKind == 1 || zzzKind == 3) ? sampleAvatarSelfShadow(input.world, normal, faceLightDir) : 1.0;
    float3 keyTint = float3(1.000, 0.950, 0.966);
    float3 ambientTint = float3(0.776, 0.760, 0.800);

    float3 color = sampled.rgb;
    float3 rimColor = float3(0.0, 0.0, 0.0);
    float3 outNormal = normal;
    float rimMask = 0.0;
    float lutBypass = 0.0;

    if (zzzKind == 1) {
        color = zzzFaceShade(input, normal, sampled.rgb, faceLightDir, V, lerp(0.86, 1.0, rawShadow), keyTint);
        // In-game NapAvatarUIFace writes o1 = (0, 0, 0, 0) (no deferred screen-space rim on face).
        rimColor = float3(0.0, 0.0, 0.0);
        rimMask = 0.0;
    } else if (zzzKind == 2 || zzzKind == 3) {
        color = zzzEyeShade(sampled.rgb, keyTint, ambientTint, zzzKind, zzzKind == 2 ? 1.0 : lerp(0.75, 1.0, rawShadow));
        lutBypass = (zzzKind == 2) ? 0.65 : 0.15;
    } else if (zzzKind == 5) {
        color = zzzAccessoryShade(normal, sampled.rgb, bodyLightDir, V, keyTint, ambientTint, rimColor, outNormal, rimMask);
    } else if (zzzKind > 0 && zzzParams.w > 0.5) {
        color = zzzBodyShade(input, normal, sampled.rgb, bodyLightDir, V, 1.0, keyTint, ambientTint, rimColor, outNormal, rimMask);
    } else {
        float light = smoothstep(-0.1, 0.55, dot(normal, avatarPropLightDirection()));
        color = sampled.rgb * lerp(float3(0.70, 0.72, 0.81), float3(1.03, 1.01, 0.99), light);
        if (material.z > 0.0) color = stockingShade(input, normal, color);
    }

    ZzzGbufferOut output;
    output.hdr = float4(max(color, 0.0) * alpha, alpha);
    // Exact NapAvatarUI RT1 encoding: min(sqrt(max(rim, 0)) * 0.2, 1.0), alpha = LUT bypass weight.
    output.rim = float4(min(sqrt(max(rimColor, 0.0)) * 0.2, 1.0), lutBypass);
    output.normal = float4(normalize(outNormal) * 0.5 + 0.5, rimMask);
    return output;
}

[shader("fragment")]
ZzzGbufferOut zzzOutlineFragmentMain(OutlineVaryings input)
{
    float4 sampled = albedo.Sample(surfaceSampler, input.uv) * baseColor;
    if (material.x == 1) clip(sampled.a - material.y);

    int kind = int(zzzParams.x + 0.5);
    int atlas = int(zzzParams.y + 0.5);
    bool maid = material.w > 0.5;
    float3 tint = srgbToLinear(float3(0.68, 0.48, 0.46));
    if (kind == 4) {
        float id = controlM.Sample(surfaceSampler, input.uv).r;
        tint = zzzMaterialSlot(maid, atlas, id).outlineTint;
    } else if (kind == 5) {
        tint = srgbToLinear(float3(0.16, 0.22, 0.16));
    }
    float3 color = sampled.rgb * lerp(tint, float3(1.0, 1.0, 1.0), 0.10);

    ZzzGbufferOut output;
    output.hdr = float4(max(color, 0.0), 1.0);
    output.rim = float4(0.0, 0.0, 0.0, 0.0);
    output.normal = float4(0.5, 0.5, 1.0, 0.0);
    return output;
}

float linearizeZzzDepth(float d, bool perspective)
{
    if (perspective) {
        const float zNear = 0.25;
        const float zFar = 25.0;
        return (zNear * zFar) / max(zFar - d * (zFar - zNear), 1e-4);
    }
    // Ortho depth: z = 0.5 - 0.42 * dot(p, eye) -> increasing d means farther from camera.
    return (d - 0.5) / 0.42;
}

float sampleMinDepthMs(int2 px, int2 maxCoord)
{
    int2 c = clamp(px, int2(0, 0), maxCoord);
    float d0 = zzzDepthMs.Load(c, 0);
    float d1 = zzzDepthMs.Load(c, 1);
    float d2 = zzzDepthMs.Load(c, 2);
    float d3 = zzzDepthMs.Load(c, 3);
    return min(min(d0, d1), min(d2, d3));
}

[shader("fragment")]
float4 zzzResolveFragmentMain(FullscreenVaryings input) : SV_Target
{
    int2 size = max(int2(resolveParams.xy + 0.5), int2(1, 1));
    int2 maxCoord = size - int2(1, 1);
    int2 px = clamp(int2(input.position.xy), int2(0, 0), maxCoord);

    float4 hdr = zzzHdrColor.Load(int3(px, 0));
    if (hdr.a <= 1e-4) return float4(0.0, 0.0, 0.0, 0.0);
    float3 linearCol = hdr.rgb / hdr.a;

    float4 rimEnc = zzzRimTarget.Load(int3(px, 0));
    float4 normEnc = zzzNormalTarget.Load(int3(px, 0));

    // 1. DeferredShading: apply InternalLut_Char (exposure = 1.0) with per-pixel emission/eye bypass.
    float3 color = linearCol;
    if (resolveParams.w > 0.5) {
        float3 lutCol = applyZzzLut(linearCol);
        color = lerp(lutCol, linearCol, rimEnc.a);
    }

    // 2. DeferredShading: directional Screen-Space Depth Rim added AFTER InternalLut_Char.
    float rimMask = normEnc.a;
    if (rimMask > 0.01 && dot(rimEnc.rgb, rimEnc.rgb) > 1e-5) {
        bool perspective = resolveParams.z > 0.5;
        float3 N = normalize(normEnc.rgb * 2.0 - 1.0);
        float3 camR = normalize(cameraRight.xyz);
        float3 camU = normalize(cameraUp.xyz);
        float2 sn = float2(dot(N, camR), -dot(N, camU));
        float snLen = length(sn);
        float edgeFactor = smoothstep(0.18, 0.65, snLen);
        if (edgeFactor > 0.01) {
            float2 dir = sn / max(snLen, 1e-4);
            float2 perp = float2(-dir.y, dir.x);

            float dCenter = sampleMinDepthMs(px, maxCoord);
            float zCenter = linearizeZzzDepth(dCenter, perspective);

            float stepPx = clamp(min(resolveParams.x, resolveParams.y) / 900.0, 0.9, 1.85);
            float2 o0 = dir * (stepPx * 0.9);
            float2 o1 = dir * (stepPx * 1.65);
            float2 o2 = dir * (stepPx * 2.25);
            float2 dL = (dir * 0.86 + perp * 0.50) * (stepPx * 1.35);
            float2 dR = (dir * 0.86 - perp * 0.50) * (stepPx * 1.35);

            float g0 = smoothstep(0.055, 0.20, linearizeZzzDepth(sampleMinDepthMs(px + int2(round(o0)), maxCoord), perspective) - zCenter);
            float g1 = smoothstep(0.055, 0.20, linearizeZzzDepth(sampleMinDepthMs(px + int2(round(o1)), maxCoord), perspective) - zCenter);
            float g2 = smoothstep(0.055, 0.20, linearizeZzzDepth(sampleMinDepthMs(px + int2(round(o2)), maxCoord), perspective) - zCenter);
            float gL = smoothstep(0.055, 0.20, linearizeZzzDepth(sampleMinDepthMs(px + int2(round(dL)), maxCoord), perspective) - zCenter);
            float gR = smoothstep(0.055, 0.20, linearizeZzzDepth(sampleMinDepthMs(px + int2(round(dR)), maxCoord), perspective) - zCenter);

            float avgGap = g0 * 0.30 + g1 * 0.22 + g2 * 0.16 + gL * 0.16 + gR * 0.16;
            float ssRim = avgGap * edgeFactor * rimMask;
            // Exact DeferredShading rim decoding: (r2.xyz * 5)^2
            float3 rimCol = (rimEnc.rgb * 5.0) * (rimEnc.rgb * 5.0);
            // Smooth directional Fresnel rim + crisp Screen-Space Depth Rim accent (matches ZZZ RT1 -> EID 1190).
            color += (0.55 * rimMask + 0.75 * ssRim) * rimCol;
        }
    }

    // 3. UberPost: subtle silhouette-contained specular highlight bloom (zero alpha bleed).
    float3 bloom = float3(0.0, 0.0, 0.0);
    static const int2 bloomOffsets[4] = { int2(2, 0), int2(-2, 0), int2(0, 2), int2(0, -2) };
    for (int i = 0; i < 4; ++i) {
        float4 s = zzzHdrColor.Load(int3(clamp(px + bloomOffsets[i], int2(0, 0), maxCoord), 0));
        if (s.a > 0.5) {
            float3 c = s.rgb / s.a;
            bloom += max(c - 0.94, 0.0);
        }
    }
    color += bloom * (0.045 * hdr.a);

    // 4. UberPost: exact IEC sRGB OETF with premultiplied alpha for DirectComposition.
    color = linearToSrgb(color);
    return float4(color * hdr.a, hdr.a);
}
