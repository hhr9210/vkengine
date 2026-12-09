#version 450
#extension GL_GOOGLE_include_directive : require

// 全屏延迟光照：采样 G-Buffer 与深度重建世界坐标，交给共享光照管线。
// 深度为远端时输出天空盒，与 sky.frag 保持一致。
#include "common/scene.glsl"

layout(location = 0) in vec2 fragUV;
layout(location = 0) out vec4 outColor;

// G-Buffer：反照率+金属度、世界空间法线+粗糙度、自发光、深度、材质扩展。
layout(set = 1, binding = 0) uniform sampler2D albedoMetallicMap;
layout(set = 1, binding = 1) uniform sampler2D normalRoughnessMap;
layout(set = 1, binding = 2) uniform sampler2D emissiveMap;
// x 着色模型, y 清漆粗糙度, z 各向异性, w 各向异性角度。
layout(set = 1, binding = 4) uniform sampler2D materialAMap;
// rgb 绒光颜色, a 次表面散射强度。
layout(set = 1, binding = 5) uniform sampler2D materialBMap;
layout(set = 1, binding = 3) uniform sampler2D depthMap;

#include "common/pbr.glsl"
#include "common/shadow.glsl"
#include "common/cluster.glsl"
#include "common/lighting.glsl"

vec3 WorldPosition(vec2 uv, float depth) {
    vec4 world = scene.inverseViewProjection * vec4(uv * 2.0 - 1.0, depth, 1.0);
    return world.xyz / world.w;
}

vec3 SkyColor(vec2 uv) {
    vec3 ray = normalize(WorldPosition(uv, 1.0) - scene.cameraPosition.xyz);
    vec3 sky = texture(prefilteredMap, ray).rgb;
    vec3 sunDirection = -normalize(scene.lightDirection.xyz);
    float sun = pow(max(dot(ray, sunDirection), 0.0), 800.0);
    sky += vec3(1.0, 0.88, 0.65) * sun * 18.0;
    return sky;
}

void main() {
    float depth = texture(depthMap, fragUV).r;
    // 深度为远端：没有几何体覆盖，输出天空。
    if (depth >= 0.9999) {
        // alpha = 0 标记天空像素，自动曝光测光时排除。
        outColor = vec4(SkyColor(fragUV), 0.0);
        return;
    }

    vec3 worldPos = WorldPosition(fragUV, depth);
    vec4 albedoSample = texture(albedoMetallicMap, fragUV);
    vec4 normalSample = texture(normalRoughnessMap, fragUV);
    vec4 emissiveSample = texture(emissiveMap, fragUV);
    // alpha 为平面反射开关（gbuffer.frag 写入）。
    float planarReflectionFlag = emissiveSample.a;
    // 从材质扩展附件读取特殊着色模型与参数。
    vec4 materialA = texture(materialAMap, fragUV);

    SurfaceShading surface;
    surface.N = normalize(normalSample.xyz);
    surface.V = normalize(scene.cameraPosition.xyz - worldPos);
    surface.albedo = albedoSample.rgb;
    surface.metallic = clamp(albedoSample.a, 0.0, 1.0);
    surface.roughness = clamp(normalSample.a, 0.045, 1.0);
    surface.F0 = mix(vec3(0.04), albedoSample.rgb, surface.metallic);
    surface.shadingModel = materialA.x;
    surface.clearcoatRoughness = clamp(materialA.y, 0.02, 1.0);
    surface.anisotropy = clamp(materialA.z, 0.0, 1.0);
    surface.toonBands = max(scene.nprParams.x, 1.0);
    surface.toon = surface.shadingModel > 3.5;
    // 布料复用 w 通道存放绒光强度（与 gbuffer.frag 的打包约定一致）。
    surface.sheenStrength = 1.0;
    float anisoAngle = materialA.w;
    if (surface.shadingModel > 1.5 && surface.shadingModel < 2.5) {
        surface.sheenStrength = materialA.w;
        anisoAngle = 0.0;
    }
    vec4 materialB = texture(materialBMap, fragUV);
    surface.sheenTint = materialB.rgb;
    surface.sssStrength = materialB.a;
    surface.anisoT = AnisoTangent(surface.N, anisoAngle);
    surface.anisoB = cross(surface.N, surface.anisoT);
    float anisoAspect = sqrt(max(1.0 - 0.9 * surface.anisotropy, 0.1));
    float alphaIso = surface.roughness * surface.roughness;
    surface.alphaT = max(alphaIso * anisoAspect, 1e-3);
    surface.alphaB = max(alphaIso / anisoAspect, 1e-3);

    int cascade = 0;
    // 与级联分割一致：使用相机前向的视图空间深度。
    float viewDepth = -(scene.view * vec4(worldPos, 1.0)).z;
    if (viewDepth > scene.cascadeSplits.x) {
        cascade = 1;
    }
    if (viewDepth > scene.cascadeSplits.y) {
        cascade = 2;
    }

    vec3 color = DirectSunLight(surface, worldPos, cascade, viewDepth);
    color += ApplyIBL(surface);
    color += ClusterLighting(worldPos, surface);
    color = ApplyPlanarReflection(color, surface, fragUV, planarReflectionFlag);

    int debugMode = int(scene.params.z + 0.5);
    color = ApplyDebugView(debugMode, surface, color, emissiveSample.rgb, viewDepth, cascade);
    outColor = vec4(color, 1.0);
}
