#version 450

layout(location = 0) in vec2 fragUV;
layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 0) uniform sampler2D hdrMap;

void main() {
    // 每个像素对 2x2 邻域取平均，输出 log2 亮度；随后由 vkCmdBlitImage 缩小到 1x1。
    vec2 texel = 1.0 / vec2(textureSize(hdrMap, 0));
    vec4 samples = texture(hdrMap, fragUV + vec2(-0.5, -0.5) * texel);
    samples += texture(hdrMap, fragUV + vec2(0.5, -0.5) * texel);
    samples += texture(hdrMap, fragUV + vec2(-0.5, 0.5) * texel);
    samples += texture(hdrMap, fragUV + vec2(0.5, 0.5) * texel);
    samples *= 0.25;

    float luminance = dot(samples.rgb, vec3(0.2126, 0.7152, 0.0722));
    // 天空像素（alpha = 0）不参与测光，用中性目标值代替，
    // 否则镜头转向天空占比大的位置时曝光会被压得过低，画面突然变暗。
    float weight = clamp(samples.a, 0.0, 1.0);
    float logLuminance = mix(log2(0.18), log2(max(luminance, 1e-4)), weight);
    outColor = vec4(logLuminance, 0.0, 0.0, 1.0);
}
