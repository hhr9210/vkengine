#version 450
#extension GL_GOOGLE_include_directive : require

// 延迟贴花：读取场景深度重建世界坐标，把贴花纹理沿体积盒局部 -Z 方向
// 投影到落在盒内的可见表面上，混合进 G-Buffer 的反照率/金属度附件。
// 其余 G-Buffer 附件通过写掩码关闭，不参与修改。
#include "common/material.glsl"

layout(set = 0, binding = 0) uniform SceneUniform {
    mat4 viewProjection;
    mat4 lightViewProjection[3];
    mat4 inverseViewProjection;
    vec4 cameraPosition;
} scene;

// set 2：场景深度（延迟模式为单采样）。
layout(set = 2, binding = 0) uniform sampler2DMS sceneDepth;

// Bindless 材质：贴图数组 + 材质存储缓冲。
layout(set = 1, binding = 0) uniform sampler2D uTextures[1024];
layout(set = 1, binding = 1) readonly buffer MaterialBuffer {
    MaterialUniform materials[];
};

layout(push_constant) uniform PushConstants {
    mat4 model;
    uint materialIndex;
} pc;

layout(location = 0) out vec4 outAlbedoMetallic;
layout(location = 1) out vec4 outNormalRoughness;
layout(location = 2) out vec4 outEmissive;
layout(location = 3) out vec4 outMaterialA;
layout(location = 4) out vec4 outMaterialB;

void main() {
    MaterialUniform material = materials[pc.materialIndex];
    // 逆矩阵在着色器内计算，避免推入常量超过 128 字节。
    mat4 inverseModel = inverse(pc.model);
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    vec2 depthSize = vec2(textureSize(sceneDepth));
    float depth = texelFetch(sceneDepth, pixel, 0).r;
    if (depth >= 0.99999) {
        discard;
    }

    vec2 uv = (vec2(pixel) + 0.5) / depthSize;
    vec4 world = scene.inverseViewProjection * vec4(uv * 2.0 - 1.0, depth, 1.0);
    if (abs(world.w) < 1.0e-6) {
        discard;
    }
    vec3 worldPos = world.xyz / world.w;

    // 只在贴花体积盒内部的表面生效；留 1% 余量，避免表面恰好落在盒面上时被深度误差剔除。
    vec3 local = (inverseModel * vec4(worldPos, 1.0)).xyz;
    if (any(greaterThan(abs(local), vec3(0.51)))) {
        discard;
    }

    // 沿局部 Z 投影，UV 取局部 XY。
    vec2 decalUV = local.xy + 0.5;
    vec4 texel = material.baseColorFactor * texture(uTextures[pc.materialIndex * 3u], decalUV);
    if (texel.a < 0.004) {
        discard;
    }

    // alpha 输出贴花不透明度供 RGB 混合使用；混合状态里 alpha 通道保持目标值（金属度）。
    outAlbedoMetallic = vec4(texel.rgb, texel.a);
    outNormalRoughness = vec4(0.0);
    outEmissive = vec4(0.0);
    outMaterialA = vec4(0.0);
    outMaterialB = vec4(0.0);
}
