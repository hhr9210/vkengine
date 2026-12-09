#version 450

// 加权混合 OIT 合成：读取 subpass 0 累积的颜色矩与透射率，还原颜色后按覆盖度混合。
layout(input_attachment_index = 0, set = 0, binding = 0) uniform subpassInput inAccum;
layout(input_attachment_index = 1, set = 0, binding = 1) uniform subpassInput inReveal;

layout(location = 0) out vec4 outColor;

void main() {
    vec4 accum = subpassLoad(inAccum);
    float reveal = clamp(subpassLoad(inReveal).r, 0.0, 1.0);
    float alpha = 1.0 - reveal;
    // accum.rgb 为 sum(color * alpha * weight)，accum.a 为 sum(alpha * weight)，
    // 相除得到加权平均颜色；覆盖度 alpha 交给标准 SRC_ALPHA 混合叠加到 HDR。
    vec3 color = accum.rgb / max(accum.a, 1e-5);
    outColor = vec4(color, alpha);
}
