#version 450

layout(location = 0) in vec2 fragUV;
layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 0) uniform sampler2D sourceMap;

layout(push_constant) uniform PushConstants {
    vec2 direction; // 源纹理的 1/尺寸
    float threshold; // 未使用
    float padding;   // 上采样权重
} pc;

void main() {
    vec2 d = pc.direction;

    // 3x3 帐篷滤波上采样，配合叠加混合逐级累加到较大层。
    vec3 result = vec3(0.0);
    result += texture(sourceMap, fragUV + vec2(-1.0, -1.0) * d).rgb * 0.0625;
    result += texture(sourceMap, fragUV + vec2(0.0, -1.0) * d).rgb * 0.125;
    result += texture(sourceMap, fragUV + vec2(1.0, -1.0) * d).rgb * 0.0625;
    result += texture(sourceMap, fragUV + vec2(-1.0, 0.0) * d).rgb * 0.125;
    result += texture(sourceMap, fragUV).rgb * 0.25;
    result += texture(sourceMap, fragUV + vec2(1.0, 0.0) * d).rgb * 0.125;
    result += texture(sourceMap, fragUV + vec2(-1.0, 1.0) * d).rgb * 0.0625;
    result += texture(sourceMap, fragUV + vec2(0.0, 1.0) * d).rgb * 0.125;
    result += texture(sourceMap, fragUV + vec2(1.0, 1.0) * d).rgb * 0.0625;

    outColor = vec4(result * pc.padding, 1.0);
}
