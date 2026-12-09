#version 450

layout(location = 0) in vec2 fragUV;
layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 0) uniform sampler2D currentMap;
layout(set = 0, binding = 1) uniform sampler2D historyMap;
layout(set = 0, binding = 2) uniform sampler2D depthMap;

layout(set = 0, binding = 3) uniform SceneUniform {
    mat4 viewProjection;
    mat4 lightViewProjection[3];
    mat4 inverseViewProjection;
    vec4 cameraPosition;
    vec4 lightDirection;
    vec4 lightColor;
    vec4 params;
    vec4 cascadeSplits;
    mat4 prevViewProjection;
} scene;

layout(push_constant) uniform PushConstants {
    float invWidth;
    float invHeight;
    float reset;     // 1 = 丢弃历史
    float blend;     // 历史权重
    float reproject; // 1 = 使用深度重投影（仅单采样深度有效）
} pc;

void main() {
    vec3 current = texture(currentMap, fragUV).rgb;
    if (pc.reset > 0.5) {
        outColor = vec4(current, 1.0);
        return;
    }

    // 3x3 邻域统计：用方差裁剪代替简单的 min/max 包围盒，
    // 收紧历史颜色范围，明显减少缓慢移动物体的拖影。
    vec2 texel = vec2(pc.invWidth, pc.invHeight);
    vec3 sum = vec3(0.0);
    vec3 sumSq = vec3(0.0);
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            vec3 sampleColor = texture(currentMap, fragUV + vec2(x, y) * texel).rgb;
            sum += sampleColor;
            sumSq += sampleColor * sampleColor;
        }
    }
    vec3 mean = sum / 9.0;
    vec3 variance = max(sumSq / 9.0 - mean * mean, vec3(0.0));
    vec3 sigma = sqrt(variance);
    vec3 neighborhoodMin = mean - 1.25 * sigma;
    vec3 neighborhoodMax = mean + 1.25 * sigma;

    // 深度重投影：用当前深度重建世界坐标，再投影到上一帧 UV。
    vec2 historyUV = fragUV;
    float historyScale = 1.0;
    if (pc.reproject > 0.5) {
        float depth = texture(depthMap, fragUV).r;
        if (depth < 0.9999) {
            vec4 ndc = vec4(fragUV * 2.0 - 1.0, depth, 1.0);
            vec4 world = scene.inverseViewProjection * ndc;
            world /= world.w;
            vec4 prevClip = scene.prevViewProjection * world;
            if (prevClip.w > 0.0) {
                vec2 prevNDC = prevClip.xy / prevClip.w;
                vec2 prevUV = prevNDC * 0.5 + 0.5;
                if (all(greaterThanEqual(prevUV, vec2(0.0))) &&
                    all(lessThanEqual(prevUV, vec2(1.0)))) {
                    historyUV = prevUV;
                } else {
                    historyScale = 0.0;
                }
            } else {
                historyScale = 0.0;
            }
        } else {
            // 天空深度无法稳定重投影，直接使用当前帧，避免旋转时天空拖影。
            historyScale = 0.0;
        }
    }

    vec3 history = texture(historyMap, historyUV).rgb;
    vec3 clampedHistory = clamp(history, neighborhoodMin, neighborhoodMax);
    // 历史被明显裁剪说明该像素大概率发生了运动/遮挡变化，进一步降低历史权重。
    float clipFactor = all(equal(clampedHistory, history)) ? 1.0 : 0.5;
    history = clampedHistory;

    // 运动越快，历史权重越低，减少拖影。
    float motion = length((historyUV - fragUV) / texel);
    float historyWeight = pc.blend * historyScale * clipFactor * (motion > 24.0 ? 0.5 : 1.0);
    vec3 result = mix(current, history, historyWeight);
    outColor = vec4(result, 1.0);
}
