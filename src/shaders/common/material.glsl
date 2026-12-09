// 材质数据布局：与 C++ 侧 Renderer::MaterialUniform 严格一一对应（9 个 vec4）。
// 使用方自行声明 layout(set = ?, binding = 1) readonly buffer MaterialBuffer，
// 因为不同通道使用不同的描述符集合编号。

struct MaterialUniform {
    vec4 baseColorFactor; // rgb 基础色, a 不透明度
    vec4 materialParams;  // x metallic, y roughness, z normal scale
    vec4 emissiveFactor;  // rgb 自发光, a 强度
    vec4 materialExtra;   // x alpha mode, y cutoff, z double sided, w shading model
    // x clearcoat roughness, y anisotropy, z anisotropy angle(rad), w sheen strength
    vec4 specialParams;
    vec4 sheenColor;      // rgb sheen color, a sss strength
    vec4 outlineParams;   // x Toon 描边粗细
    vec4 outlineColor;    // rgb Toon 描边颜色
    vec4 heightParams;    // x 视差高度比例（0 关闭 POM）
};
