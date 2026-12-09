#version 450

layout(location = 0) in vec2 fragUV;
layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 0) uniform sampler2D sourceMap;

layout(push_constant) uniform PushConstants {
    vec2 direction; // 源纹理的 1/尺寸
    float threshold; // 未使用
    float padding;   // 未使用
} pc;

void main() {
    vec2 d = pc.direction;

    // 13-tap 降采样：内圈 4 次、外圈 8 次，避免高光闪烁。
    vec3 result = vec3(0.0);
    result += texture(sourceMap, fragUV + vec2(-1.0, -1.0) * d).rgb * 0.125;
    result += texture(sourceMap, fragUV + vec2(1.0, -1.0) * d).rgb * 0.125;
    result += texture(sourceMap, fragUV + vec2(-1.0, 1.0) * d).rgb * 0.125;
    result += texture(sourceMap, fragUV + vec2(1.0, 1.0) * d).rgb * 0.125;

    result += texture(sourceMap, fragUV + vec2(-2.0, -2.0) * d).rgb * 0.0625;
    result += texture(sourceMap, fragUV + vec2(0.0, -2.0) * d).rgb * 0.0625;
    result += texture(sourceMap, fragUV + vec2(2.0, -2.0) * d).rgb * 0.0625;
    result += texture(sourceMap, fragUV + vec2(-2.0, 0.0) * d).rgb * 0.0625;
    result += texture(sourceMap, fragUV + vec2(2.0, 0.0) * d).rgb * 0.0625;
    result += texture(sourceMap, fragUV + vec2(-2.0, 2.0) * d).rgb * 0.0625;
    result += texture(sourceMap, fragUV + vec2(0.0, 2.0) * d).rgb * 0.0625;
    result += texture(sourceMap, fragUV + vec2(2.0, 2.0) * d).rgb * 0.0625;

    outColor = vec4(result, 1.0);
}
