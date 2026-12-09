#version 450

layout(location = 0) in vec2 fragUV;
layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 0) uniform sampler2D hdrMap;

layout(push_constant) uniform PushConstants {
    float threshold;
} pc;

void main() {
    vec3 color = texture(hdrMap, fragUV).rgb;
    float brightness = max(color.r, max(color.g, color.b));
    float knee = max(pc.threshold * 0.5, 1e-4);
    float soft = clamp(brightness - pc.threshold + knee, 0.0, 2.0 * knee);
    soft = soft * soft / (4.0 * knee + 1e-4);
    float contribution = max(soft, brightness - pc.threshold) / max(brightness, 1e-4);
    outColor = vec4(color * contribution, 1.0);
}
