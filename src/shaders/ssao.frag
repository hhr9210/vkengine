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

layout(set = 0, binding = 1) uniform sampler2DMS depthMap;
layout(set = 0, binding = 2) uniform sampler2D aoInput;
// 延迟模式的 G-Buffer 世界空间法线（前向模式为占位，按 flags 忽略）。
layout(set = 0, binding = 3) uniform sampler2D gbufferNormal;

layout(push_constant) uniform PushConstants {
    vec4 params; // x radius, y bias, z strength
    vec4 flags;  // x = 1 使用 G-Buffer 法线
    vec4 aoInfo; // xy = 当前 AO 目标分辨率
} pc;

vec3 WorldPosition(vec2 uv, float depth) {
    vec4 world = scene.inverseViewProjection * vec4(uv * 2.0 - 1.0, depth, 1.0);
    return world.xyz / world.w;
}

float AverageDepth(ivec2 pixel) {
    // 前向模式深度是多采样，延迟模式是单采样，统一按实际采样数求平均。
    int samples = max(textureSamples(depthMap), 1);
    float depth = 0.0;
    for (int s = 0; s < samples; ++s) {
        depth += texelFetch(depthMap, pixel, s).r;
    }
    return depth / float(samples);
}

float Hash(vec2 p) {
    return fract(sin(dot(p, vec2(12.9898, 78.233))) * 43758.5453);
}

void main() {
    ivec2 depthSize = textureSize(depthMap);
    // AO 以半分辨率渲染：先把当前像素映射回全分辨率深度坐标，
    // 否则只会采样到屏幕某一角的深度，AO 会整体错位成“残影”。
    vec2 uv = gl_FragCoord.xy / max(pc.aoInfo.xy, vec2(1.0));
    ivec2 pixel = clamp(ivec2(uv * vec2(depthSize)), ivec2(0), depthSize - 1);

    float depth = AverageDepth(pixel);
    if (depth >= 0.99999) {
        outColor = vec4(1.0);
        return;
    }

    vec3 position = WorldPosition(uv, depth);

    // 延迟模式直接读取 G-Buffer 法线，避免从深度求导带来的噪声与薄边伪影。
    vec3 normal;
    if (pc.flags.x > 0.5) {
        normal = normalize(texture(gbufferNormal, uv).xyz);
    } else {
        normal = normalize(cross(dFdx(position), dFdy(position)));
        if (dot(normal, scene.cameraPosition.xyz - position) < 0.0) {
            normal = -normal;
        }
    }

    float radius = pc.params.x;
    float bias = pc.params.y; // 以 sin(仰角) 为单位的偏置，抑制平面自遮挡
    float strength = pc.params.z;

    // 以法线为轴构造切平面基；每像素随机旋转切片起点，打散方向性噪声。
    float angle = Hash(uv) * 6.28318530718;
    vec3 randomVec = vec3(cos(angle), sin(angle), 0.0);
    vec3 tangent = normalize(randomVec - normal * dot(randomVec, normal));
    vec3 bitangent = cross(normal, tangent);

    // 地平线式 AO：沿多个切片方向在屏幕空间步进，取每个方向上的最大地平线高度。
    // 相比随机半球点采样，结果连续、噪点少，也不依赖厚度阈值来压制跨深度误判。
    const int DIRECTION_COUNT = 8;
    const int STEP_COUNT = 6;
    float occlusion = 0.0;

    for (int d = 0; d < DIRECTION_COUNT; ++d) {
        float theta = angle + float(d) * (6.28318530718 / float(DIRECTION_COUNT));
        vec3 direction = tangent * cos(theta) + bitangent * sin(theta);

        // 把半径端点投影到屏幕，得到该切片方向的屏幕步进向量。
        vec4 endClip = scene.viewProjection * vec4(position + direction * radius, 1.0);
        if (endClip.w <= 0.0) {
            continue;
        }
        vec2 endUV = endClip.xy / endClip.w * 0.5 + 0.5;
        vec2 stepUV = (endUV - uv) / float(STEP_COUNT);

        float maxSinHorizon = 0.0;
        for (int s = 1; s <= STEP_COUNT; ++s) {
            vec2 sampleUV = uv + stepUV * float(s);
            if (sampleUV.x < 0.0 || sampleUV.x > 1.0 || sampleUV.y < 0.0 ||
                sampleUV.y > 1.0) {
                continue;
            }
            ivec2 samplePixel =
                clamp(ivec2(sampleUV * vec2(depthSize)), ivec2(0), depthSize - 1);
            float sampleDepth = AverageDepth(samplePixel);
            if (sampleDepth >= 0.99999) {
                continue;
            }
            vec3 samplePosition = WorldPosition(sampleUV, sampleDepth);

            vec3 diff = samplePosition - position;
            float sampleDistance = length(diff);
            if (sampleDistance < 1.0e-5 || sampleDistance > radius * 1.5) {
                continue;
            }

            // cosH = sin(仰角)：遮挡物越高，该方向的地平线越高，遮蔽越强。
            float sinHorizon = dot(diff, normal) / sampleDistance;
            // 距离衰减，避免半径边缘处的遮挡物贡献过强。
            float falloff = 1.0 - smoothstep(0.0, 1.0, sampleDistance / radius);
            maxSinHorizon = max(maxSinHorizon, max(sinHorizon - bias, 0.0) * falloff);
        }
        occlusion += maxSinHorizon;
    }

    float ao = 1.0 - occlusion / float(DIRECTION_COUNT) * strength;
    ao = clamp(ao, 0.0, 1.0);
    outColor = vec4(ao, ao, ao, 1.0);
}
