#version 450
#extension GL_GOOGLE_include_directive : require

// G-Buffer 几何通道：输出反照率+金属度、世界空间法线+粗糙度、自发光。
// 只处理不透明 / Alpha Mask 材质，透明物体在前向叠加通道中绘制。
#include "common/material.glsl"

layout(location = 0) in vec4 fragColor;
layout(location = 1) in vec3 fragNormal;
layout(location = 2) in vec2 fragUV;
layout(location = 3) in vec3 fragWorldPos;

// 仅声明 POM 需要的字段（与 SceneUniform 前缀布局一致）。
layout(set = 0, binding = 0) uniform SceneUniform {
    mat4 viewProjection;
    mat4 lightViewProjection[3];
    mat4 inverseViewProjection;
    vec4 cameraPosition;
} scene;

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

#define ALBEDO_MAP uTextures[materialPush.materialIndex * 3u]
#define MR_MAP uTextures[materialPush.materialIndex * 3u + 1u]
#define NORMAL_MAP uTextures[materialPush.materialIndex * 3u + 2u]

// 虚拟纹理：12 物理图集 / 13 页表 / 14 缺失页反馈。
layout(set = 0, binding = 12) uniform sampler2D vtAtlas;
layout(set = 0, binding = 13) uniform usampler2D vtPageTable;
layout(set = 0, binding = 14) buffer VtFeedback {
    uint requested[];
} vtFeedback;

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

layout(location = 0) out vec4 outAlbedoMetallic;
layout(location = 1) out vec4 outNormalRoughness;
layout(location = 2) out vec4 outEmissive;
// 材质扩展：x 着色模型, y 清漆粗糙度, z 各向异性, w 各向异性角度。
layout(location = 3) out vec4 outMaterialA;
// 材质扩展：rgb 绒光颜色, a 次表面散射强度（仅皮肤非零）。
layout(location = 4) out vec4 outMaterialB;

// 视差遮挡贴图：法线贴图 alpha 通道作为高度（0 表示表面，越大越深）。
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

    outAlbedoMetallic = vec4(albedoSample.rgb, metallic);
    outNormalRoughness = vec4(N, roughness);
    // alpha 通道携带平面反射开关，供延迟光照阶段决定是否采样反射纹理。
    outEmissive = vec4(material.emissiveFactor.rgb, material.heightParams.y > 0.5 ? 1.0 : 0.0);
    const float shadingModel = material.materialExtra.w;
    // 布料不使用各向异性角度，这里复用 w 通道存放绒光强度以省一个附件。
    const float angleOrSheen =
        abs(shadingModel - 2.0) < 0.5 ? material.specialParams.w : material.specialParams.z;
    // Toon：w 通道不参与着色，改为携带描边粗细；materialB 的 rgb 携带描边颜色，
    // 供色调映射阶段的屏幕空间描边按材质取值。
    const bool isToon = abs(shadingModel - 4.0) < 0.5;
    const float outlineWidth = isToon ? material.outlineParams.x : angleOrSheen;
    outMaterialA = vec4(shadingModel, material.specialParams.x, material.specialParams.y,
                        outlineWidth);
    // 只有皮肤材质把次表面强度写入 alpha，作为后续屏幕空间散射的掩码。
    const float sssMask = abs(shadingModel - 3.0) < 0.5 ? material.sheenColor.a : 0.0;
    outMaterialB = vec4(isToon ? material.outlineColor.rgb : material.sheenColor.rgb, sssMask);
}
