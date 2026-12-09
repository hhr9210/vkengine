#version 450

// 屏幕空间全局光照（SSGI）：从 G-Buffer / 深度得到接收点，
// 在余弦半球上发射若干屏幕空间射线，命中后采集场景 HDR 颜色作为一次弹射的间接光。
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
// 延迟模式：rgb 世界空间法线（前向模式为占位，按标志忽略）。
layout(set = 0, binding = 3) uniform sampler2D gbufferNormal;
// 延迟模式：rgb 反照率（前向模式为占位，按标志忽略）。
layout(set = 0, binding = 4) uniform sampler2D gbufferAlbedo;

layout(push_constant) uniform PushConstants {
    float strength;    // 0 表示关闭
    float maxDistance; // 世界空间最大追踪距离
    float thickness;   // 命中厚度容差
    float useGBuffer;  // 1 时读取 G-Buffer 法线/反照率
} pc;

vec3 WorldPosition(vec2 uv, float depth) {
    vec4 world = scene.inverseViewProjection * vec4(uv * 2.0 - 1.0, depth, 1.0);
    return world.xyz / world.w;
}

float Hash(vec2 p) {
    return fract(sin(dot(p, vec2(12.9898, 78.233))) * 43758.5453);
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

    vec3 normal;
    vec3 albedo = vec3(1.0);
    if (pc.useGBuffer > 0.5) {
        normal = normalize(texture(gbufferNormal, fragUV).xyz);
        albedo = max(texture(gbufferAlbedo, fragUV).rgb, vec3(0.0));
    } else {
        normal = normalize(cross(dFdx(world), dFdy(world)));
        if (dot(normal, cameraPos - world) < 0.0) {
            normal = -normal;
        }
    }
    if (dot(normal, cameraPos - world) < 0.0) {
        normal = -normal;
    }

    // 构造切空间，用于余弦半球采样。
    const vec3 up = abs(normal.y) < 0.999 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
    const vec3 tangent = normalize(cross(up, normal));
    const vec3 bitangent = cross(normal, tangent);
    const mat3 tbn = mat3(tangent, bitangent, normal);

    const int kRays = 8;
    const int kSteps = 16;
    const float maxDistance = max(pc.maxDistance, 0.1);

    vec3 indirect = vec3(0.0);

    for (int r = 0; r < kRays; ++r) {
        const float fr = float(r);
        const float u1 = Hash(fragUV * 91.7 + vec2(fr * 0.37, fr * 0.73));
        const float u2 = Hash(fragUV.yx * 53.1 + vec2(fr * 0.19, fr * 0.61));

        const float phi = 6.2831853 * u1;
        const float cosTheta = sqrt(1.0 - u2);
        const float sinTheta = sqrt(u2);
        const vec3 localDir = vec3(cos(phi) * sinTheta, sin(phi) * sinTheta, cosTheta);
        const vec3 rayDir = normalize(tbn * localDir);

        if (dot(rayDir, normal) <= 0.0) {
            continue;
        }

        const vec3 startPos = world + normal * 0.06;
        const vec3 endPos = startPos + rayDir * maxDistance;
        const vec4 startClip = scene.viewProjection * vec4(startPos, 1.0);
        const vec4 endClip = scene.viewProjection * vec4(endPos, 1.0);
        if (startClip.w <= 0.0 || endClip.w <= 0.0) {
            continue;
        }

        const vec2 startUV = startClip.xy / startClip.w * 0.5 + 0.5;
        const vec2 endUV = endClip.xy / endClip.w * 0.5 + 0.5;
        const vec2 delta = endUV - startUV;

        for (int i = 1; i <= kSteps; ++i) {
            const float t = float(i) / float(kSteps);
            const vec2 uv = startUV + delta * t;
            if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) {
                break;
            }

            const float sceneDepth = texture(depthMap, uv).r;
            if (sceneDepth >= 0.9999) {
                continue;
            }

            const vec3 scenePos = WorldPosition(uv, sceneDepth);
            const float rayDistance = t * maxDistance;
            const float sceneDistance = length(scenePos - startPos);
            if (sceneDistance < rayDistance - pc.thickness) {
                // 命中：采集该处的场景颜色作为间接光。
                const float edge = max(abs(uv.x * 2.0 - 1.0), abs(uv.y * 2.0 - 1.0));
                const float fade = 1.0 - smoothstep(0.78, 1.0, edge);
                const float atten = 1.0 / (1.0 + rayDistance * rayDistance * 0.10);
                indirect += texture(hdrMap, uv).rgb * fade * atten;
                break;
            }
        }
    }

    indirect /= float(kRays);
    // 余弦半球采样与粗糙近似的能量补偿。
    indirect *= 2.2;

    outColor = vec4(indirect * albedo, 1.0);
}
