#version 450

layout(location = 0) in vec2 fragUV;
layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 0) uniform sampler2D inputMap;

layout(push_constant) uniform PushConstants {
    vec2 direction;
    float threshold;
    float padding;
} pc;

void main() {
    vec2 texel = 1.0 / vec2(textureSize(inputMap, 0));
    vec2 stepUV = pc.direction * texel;

    vec3 result = texture(inputMap, fragUV).rgb * 0.2270270270;
    result += texture(inputMap, fragUV + stepUV * 1.3846153846).rgb * 0.3162162162;
    result += texture(inputMap, fragUV - stepUV * 1.3846153846).rgb * 0.3162162162;
    result += texture(inputMap, fragUV + stepUV * 3.2307692308).rgb * 0.0702702703;
    result += texture(inputMap, fragUV - stepUV * 3.2307692308).rgb * 0.0702702703;
    outColor = vec4(result, 1.0);
}
