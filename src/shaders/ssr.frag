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

layout(set = 0, binding = 1) uniform sampler2D depthMap;
layout(set = 0, binding = 2) uniform sampler2D hdrMap;
// 延迟模式：rgb 世界空间法线，a 粗糙度（前向模式为占位，按标志忽略）。
layout(set = 0, binding = 3) uniform sampler2D gbufferNormal;

layout(push_constant) uniform PushConstants {
    float strength;    // 0 表示关闭
    float maxDistance; // 最大追踪距离
    float thickness;   // 命中厚度容差
    float useGBufferNormal; // 1 时读取 G-Buffer 法线/粗糙度
} pc;

vec3 WorldPosition(vec2 uv, float depth) {
    vec4 world = scene.inverseViewProjection * vec4(uv * 2.0 - 1.0, depth, 1.0);
    return world.xyz / world.w;
}

void main() {
    if (pc.strength < 0.5) {
        outColor = vec4(0.0);
        return;
    }

    float depth = texture(depthMap, fragUV).r;
    if (depth >= 0.9999) {
        outColor = vec4(0.0);
        return;
    }

    vec3 world = WorldPosition(fragUV, depth);
    vec3 cameraPos = scene.cameraPosition.xyz;

    // 延迟模式使用 G-Buffer 法线与粗糙度；前向模式由深度导数重建法线。
    float roughness = 1.0;
    vec3 normal;
    if (pc.useGBufferNormal > 0.5) {
        vec4 normalRough = texture(gbufferNormal, fragUV);
        normal = normalize(normalRough.xyz);
        roughness = clamp(normalRough.a, 0.0, 1.0);
    } else {
        normal = normalize(cross(dFdx(world), dFdy(world)));
        if (dot(normal, cameraPos - world) < 0.0) {
            normal = -normal;
        }
    }

    vec3 viewDir = normalize(world - cameraPos);
    // 粗糙表面反射更弱：延迟模式用 G-Buffer 粗糙度衰减命中强度。
    float gloss = 1.0 - smoothstep(0.0, 0.5, roughness);
    vec3 reflectDir = reflect(viewDir, normal);
    if (dot(reflectDir, normal) <= 0.0) {
        outColor = vec4(0.0);
        return;
    }

    // 把反射射线投影到屏幕空间做步进。
    vec3 startPos = world + normal * 0.05;
    vec3 endPos = startPos + reflectDir * pc.maxDistance;
    vec4 startClip = scene.viewProjection * vec4(startPos, 1.0);
    vec4 endClip = scene.viewProjection * vec4(endPos, 1.0);
    if (startClip.w <= 0.0 || endClip.w <= 0.0) {
        outColor = vec4(0.0);
        return;
    }
    vec2 startUV = startClip.xy / startClip.w * 0.5 + 0.5;
    vec2 endUV = endClip.xy / endClip.w * 0.5 + 0.5;
    vec2 delta = endUV - startUV;

    const int kSteps = 32;
    float previousT = 0.0;
    for (int i = 1; i <= kSteps; ++i) {
        float t = float(i) / float(kSteps);
        vec2 uv = startUV + delta * t;
        if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) {
            break;
        }

        float sceneDepth = texture(depthMap, uv).r;
        if (sceneDepth >= 0.9999) {
            previousT = t;
            continue;
        }

        vec3 scenePos = WorldPosition(uv, sceneDepth);
        float rayDistance = t * pc.maxDistance;
        float sceneDistance = length(scenePos - startPos);
        if (sceneDistance < rayDistance - pc.thickness) {
            // 二分细化命中位置。
            float lo = previousT;
            float hi = t;
            for (int j = 0; j < 4; ++j) {
                float mid = (lo + hi) * 0.5;
                vec2 midUV = startUV + delta * mid;
                float midDepth = texture(depthMap, midUV).r;
                if (midDepth < 0.9999) {
                    vec3 midPos = WorldPosition(midUV, midDepth);
                    if (length(midPos - startPos) < mid * pc.maxDistance - pc.thickness) {
                        hi = mid;
                        continue;
                    }
                }
                lo = mid;
            }

            vec2 hitUV = startUV + delta * hi;
            vec3 reflection = texture(hdrMap, hitUV).rgb;
            // 屏幕边缘淡出，避免采样越界造成的硬边。
            float edge = max(abs(hitUV.x * 2.0 - 1.0), abs(hitUV.y * 2.0 - 1.0));
            float fade = 1.0 - smoothstep(0.75, 1.0, edge);
            outColor = vec4(reflection, fade * gloss);
            return;
        }
        previousT = t;
    }

    outColor = vec4(0.0);
}
