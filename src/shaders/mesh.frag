#version 450
#extension GL_GOOGLE_include_directive : require

// 前向网格着色：解析材质贴图与法线，交给共享光照管线。
#include "common/scene.glsl"
#include "common/material.glsl"

layout(location = 0) in vec4 fragColor;
layout(location = 1) in vec3 fragNormal;
layout(location = 2) in vec2 fragUV;
layout(location = 3) in vec3 fragWorldPos;

// Bindless 材质：全局贴图数组（每个材质占 3 个连续槽位）+ 材质存储缓冲。
layout(set = 1, binding = 0) uniform sampler2D uTextures[1024];
layout(set = 1, binding = 1) readonly buffer MaterialBuffer {
    MaterialUniform materials[];
};
layout(push_constant) uniform MaterialPush {
    uint materialIndex;
    uint vtEnabled; // 1 表示该材质基础色走虚拟纹理
    uint vtTilesX;
    uint vtTilesY;
} materialPush;

// 材质下标 → 3 个贴图槽。
#define ALBEDO_MAP uTextures[materialPush.materialIndex * 3u]
#define MR_MAP uTextures[materialPush.materialIndex * 3u + 1u]
#define NORMAL_MAP uTextures[materialPush.materialIndex * 3u + 2u]

// 虚拟纹理：12 物理图集 / 13 页表 / 14 缺失页反馈。
layout(set = 0, binding = 12) uniform sampler2D vtAtlas;
layout(set = 0, binding = 13) uniform usampler2D vtPageTable;
layout(set = 0, binding = 14) buffer VtFeedback {
    uint requested[];
} vtFeedback;

#include "common/pbr.glsl"
#include "common/shadow.glsl"
#include "common/cluster.glsl"
#include "common/lighting.glsl"

#ifdef VKE_OIT
// 加权混合 OIT：0 为累积颜色矩，1 为透射率（1-reveal）。
layout(location = 0) out vec4 outAccum;
layout(location = 1) out vec4 outReveal;
#else
layout(location = 0) out vec4 outColor;
#endif

// 命中页表时从图集采样，否则回退原贴图并记录缺失页。
vec4 SampleAlbedoVT(vec2 uv) {
    if (materialPush.vtEnabled == 0u) {
        return texture(ALBEDO_MAP, uv);
    }
    const float tilesX = float(materialPush.vtTilesX);
    const float tilesY = float(materialPush.vtTilesY);
    vec2 scaled = fract(uv) * vec2(tilesX, tilesY);
    ivec2 tile = clamp(ivec2(floor(scaled)), ivec2(0),
                       ivec2(int(materialPush.vtTilesX) - 1, int(materialPush.vtTilesY) - 1));
    uint page = texelFetch(vtPageTable, tile, 0).r;
    if (page == 0xFFFFFFFFu) {
        atomicOr(vtFeedback.requested[tile.y * int(materialPush.vtTilesX) + tile.x], 1u);
        return texture(ALBEDO_MAP, uv);
    }
    vec2 inTile = scaled - vec2(tile);
    uint pageX = page % materialPush.vtTilesX;
    uint pageY = page / materialPush.vtTilesX;
    vec2 atlasUV = (vec2(float(pageX), float(pageY)) + inTile) / vec2(tilesX, tilesY);
    return texture(vtAtlas, atlasUV);
}

// 视差遮挡贴图：法线贴图 alpha 通道作为高度（0 表示表面，越大越深）。
// 沿视线在切空间里逐层步进，返回被遮挡后的采样坐标。
vec2 ParallaxUV(vec2 uv, mat3 tbn, vec3 worldPos, float scale) {
    if (scale <= 0.0) {
        return uv;
    }
    vec3 V = normalize(scene.cameraPosition.xyz - worldPos);
    vec3 viewTS = vec3(dot(V, tbn[0]), dot(V, tbn[1]), dot(V, tbn[2]));
    if (viewTS.z <= 0.05) {
        return uv;
    }
    const int MAX_LAYERS = 24;
    float layers = mix(float(MAX_LAYERS), 6.0, abs(viewTS.z));
    float layerDepth = 1.0 / layers;
    vec2 delta = (viewTS.xy / viewTS.z) * scale / layers;
    float currentDepth = 0.0;
    vec2 currentUV = uv;
    float height = texture(NORMAL_MAP, currentUV).a;
    for (int i = 0; i < MAX_LAYERS; ++i) {
        if (currentDepth >= height) {
            break;
        }
        currentUV -= delta;
        height = texture(NORMAL_MAP, currentUV).a;
        currentDepth += layerDepth;
    }
    return currentUV;
}

void main() {
    // 平面反射通道：丢弃镜面以下的片元，避免地板与物体底部挡住倒影。
    // 正常通道的 reflectionParams.x 为极小值，这里不会触发。
    if (fragWorldPos.y < scene.reflectionParams.x) {
        discard;
    }
    MaterialUniform material = materials[materialPush.materialIndex];
    // 由屏幕空间导数构造切线空间，无需顶点切线。
    vec3 N = normalize(fragNormal);
    // 双面材质：背面使用翻转的法线，法线贴图的切线基也随之翻转。
    if (!gl_FrontFacing) {
        N = -N;
    }
    vec3 dp1 = dFdx(fragWorldPos);
    vec3 dp2 = dFdy(fragWorldPos);
    vec2 duv1 = dFdx(fragUV);
    vec2 duv2 = dFdy(fragUV);
    vec3 dp2perp = cross(dp2, N);
    vec3 dp1perp = cross(N, dp1);
    vec3 T = dp2perp * duv1.x + dp1perp * duv2.x;
    vec3 B = dp2perp * duv1.y + dp1perp * duv2.y;
    float invMax = inversesqrt(max(max(dot(T, T), dot(B, B)), 1e-8));
    mat3 TBN = mat3(T * invMax, B * invMax, N);

    // 视差遮挡：按高度通道偏移后续所有贴图的采样坐标。
    vec2 surfaceUV = ParallaxUV(fragUV, TBN, fragWorldPos, material.heightParams.x);

    vec4 albedoSample = material.baseColorFactor * SampleAlbedoVT(surfaceUV) * fragColor;
    if (material.materialExtra.x > 0.5 && material.materialExtra.x < 1.5) {
        if (albedoSample.a < material.materialExtra.y) {
            discard;
        }
        albedoSample.a = 1.0;
    }
    vec2 mrSample = texture(MR_MAP, surfaceUV).gb;
    float metallic = clamp(material.materialParams.x * mrSample.y, 0.0, 1.0);
    float roughness = clamp(material.materialParams.y * mrSample.x, 0.045, 1.0);

    vec3 sampledNormal = texture(NORMAL_MAP, surfaceUV).rgb * 2.0 - 1.0;
    sampledNormal.xy *= material.materialParams.z;
    N = normalize(TBN * sampledNormal);

    SurfaceShading surface;
    surface.N = N;
    surface.V = normalize(scene.cameraPosition.xyz - fragWorldPos);
    surface.albedo = albedoSample.rgb;
    surface.metallic = metallic;
    surface.roughness = roughness;
    surface.F0 = mix(vec3(0.04), albedoSample.rgb, metallic);
    surface.anisotropy = clamp(material.specialParams.y, 0.0, 1.0);
    surface.clearcoatRoughness = clamp(material.specialParams.x, 0.02, 1.0);
    surface.sheenTint = material.sheenColor.rgb;
    surface.sheenStrength = material.specialParams.w;
    surface.sssStrength = material.sheenColor.a;
    surface.shadingModel = material.materialExtra.w;
    surface.toonBands = max(scene.nprParams.x, 1.0);
    surface.toon = surface.shadingModel > 3.5;
    surface.anisoT = AnisoTangent(N, material.specialParams.z);
    surface.anisoB = cross(N, surface.anisoT);
    float anisoAspect = sqrt(max(1.0 - 0.9 * surface.anisotropy, 0.1));
    float alphaIso = roughness * roughness;
    surface.alphaT = max(alphaIso * anisoAspect, 1e-3);
    surface.alphaB = max(alphaIso / anisoAspect, 1e-3);

    int cascade = 0;
    // 级联分割按相机前向距离计算，这里必须用视图空间深度；
    // 用欧氏距离会让屏幕边缘像素提前切到下一级联，阴影可能整块丢失/错位。
    float viewDepth = -(scene.view * vec4(fragWorldPos, 1.0)).z;
    if (viewDepth > scene.cascadeSplits.x) {
        cascade = 1;
    }
    if (viewDepth > scene.cascadeSplits.y) {
        cascade = 2;
    }

    vec3 color = DirectSunLight(surface, fragWorldPos, cascade, viewDepth);
    color += ApplyIBL(surface);
    color += ClusterLighting(fragWorldPos, surface);

    vec2 reflectionUV = gl_FragCoord.xy / scene.reflectionParams.zw;
    color = ApplyPlanarReflection(color, surface, reflectionUV, material.heightParams.y);

    int debugMode = int(scene.params.z + 0.5);
    color = ApplyDebugView(debugMode, surface, color, material.emissiveFactor.rgb, viewDepth,
                           cascade);
#ifdef VKE_OIT
    // WBOIT 权重：alpha 越大、离相机越近，贡献越高；限制上下界避免过亮/过暗。
    float alpha = albedoSample.a;
    float weight = clamp(pow(min(1.0, alpha * 10.0) + 0.01, 3.0) * 1e8 *
                             pow(1.0 - gl_FragCoord.z * 0.9, 3.0),
                         1e-2, 3.0e3);
    outAccum = vec4(color * alpha, alpha) * weight;
    outReveal = vec4(alpha);
#else
    outColor = vec4(color, albedoSample.a);
#endif
}
