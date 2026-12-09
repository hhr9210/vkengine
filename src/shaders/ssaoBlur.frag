#version 450

layout(location = 0) in vec2 fragUV;
layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 0) uniform SceneUniform {
    mat4 viewProjection;
    mat4 lightViewProjection[3];
    mat4 inverseViewProjection;
    vec4 cameraPosition;
    vec4 lightDirection;
    vec4 lightColor;
    vec4 params;
    vec4 cascadeSplits;
} scene;

layout(set = 0, binding = 1) uniform sampler2DMS depthMap;
layout(set = 0, binding = 2) uniform sampler2D aoInput;

layout(push_constant) uniform PushConstants {
    vec4 params;
} pc;

// 与 SSAO 一致：前向多采样 / 延迟单采样深度统一求平均。
float AverageDepth(ivec2 pixel) {
    int samples = max(textureSamples(depthMap), 1);
    float depth = 0.0;
    for (int s = 0; s < samples; ++s) {
        depth += texelFetch(depthMap, pixel, s).r;
    }
    return depth / float(samples);
}

void main() {
    vec2 texel = 1.0 / vec2(textureSize(aoInput, 0));
    ivec2 depthSize = textureSize(depthMap);
    ivec2 centerPixel = clamp(ivec2(fragUV * vec2(depthSize)), ivec2(0), depthSize - 1);
    float centerDepth = AverageDepth(centerPixel);

    // 深度感知的双边模糊：跨轮廓的 AO 不参与加权，
    // 避免前景物体的暗部渗到后方背景上形成“凭空变暗”的光晕。
    float result = 0.0;
    float weightSum = 0.0;
    for (int x = -1; x <= 1; ++x) {
        for (int y = -1; y <= 1; ++y) {
            vec2 uv = fragUV + vec2(x, y) * texel;
            ivec2 pixel = clamp(ivec2(uv * vec2(depthSize)), ivec2(0), depthSize - 1);
            float depth = AverageDepth(pixel);
            float weight = 1.0 - smoothstep(0.0005, 0.0035, abs(depth - centerDepth));
            result += texture(aoInput, uv).r * weight;
            weightSum += weight;
        }
    }
    float ao = weightSum > 0.0001 ? result / weightSum : texture(aoInput, fragUV).r;
    outColor = vec4(ao, ao, ao, 1.0);
}
