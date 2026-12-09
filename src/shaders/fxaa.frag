#version 450

layout(location = 0) in vec2 fragUV;
layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 0) uniform sampler2D currentMap;
layout(set = 0, binding = 1) uniform sampler2D historyMap;

layout(push_constant) uniform PushConstants {
    float invWidth;
    float invHeight;
    float reset;
    float blend;
} pc;

// 亮度（用于边缘检测）
float Luma(vec3 color) {
    return dot(color, vec3(0.299, 0.587, 0.114));
}

// 简化版 FXAA：在检测到边缘的像素上沿边缘方向混合邻域颜色。
void main() {
    vec3 center = texture(currentMap, fragUV).rgb;
    vec2 texel = vec2(pc.invWidth, pc.invHeight);

    vec3 north = texture(currentMap, fragUV + vec2(0.0, -texel.y)).rgb;
    vec3 south = texture(currentMap, fragUV + vec2(0.0, texel.y)).rgb;
    vec3 west = texture(currentMap, fragUV + vec2(-texel.x, 0.0)).rgb;
    vec3 east = texture(currentMap, fragUV + vec2(texel.x, 0.0)).rgb;

    float lumaCenter = Luma(center);
    float lumaNorth = Luma(north);
    float lumaSouth = Luma(south);
    float lumaWest = Luma(west);
    float lumaEast = Luma(east);

    float lumaMin = min(lumaCenter, min(min(lumaNorth, lumaSouth), min(lumaWest, lumaEast)));
    float lumaMax = max(lumaCenter, max(max(lumaNorth, lumaSouth), max(lumaWest, lumaEast)));
    float contrast = lumaMax - lumaMin;

    vec3 result = center;
    if (contrast > 0.08) {
        // 边缘方向：水平/垂直梯度更强的方向做加权混合。
        float gradH = abs(lumaWest - lumaEast);
        float gradV = abs(lumaNorth - lumaSouth);
        vec2 offset = gradH >= gradV ? vec2(texel.x * 0.5, 0.0) : vec2(0.0, texel.y * 0.5);
        vec3 neighborA = texture(currentMap, fragUV - offset).rgb;
        vec3 neighborB = texture(currentMap, fragUV + offset).rgb;
        result = mix(center, (neighborA + neighborB) * 0.5, 0.65);
    }

    outColor = vec4(result, 1.0);
}
