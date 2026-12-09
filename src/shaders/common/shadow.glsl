// 共享阴影采样：级联 PCSS 与点光/聚光阴影。
// 依赖 scene.glsl 中的 shadowMap / lightShadowData / lightShadowMap。

// 通用 PCSS：先搜索遮挡物估计平均遮挡深度，再按半影大小做可变半径 PCF。
float PcssShadow(sampler2DArray shadowTex, vec3 coord, float receiver, vec2 texel,
                 float softness) {
    float blockerSum = 0.0;
    float blockerCount = 0.0;
    for (int x = -2; x <= 2; ++x) {
        for (int y = -2; y <= 2; ++y) {
            float depth =
                texture(shadowTex, coord + vec3(vec2(x, y) * texel * 2.0, 0.0)).r;
            if (depth < receiver) {
                blockerSum += depth;
                blockerCount += 1.0;
            }
        }
    }
    if (blockerCount < 0.5) {
        return 1.0;
    }

    float averageBlocker = blockerSum / blockerCount;
    float penumbra = max(receiver - averageBlocker, 0.0) / max(averageBlocker, 1e-4);
    float radius = clamp(penumbra * 180.0 * softness, 0.35, 8.0);

    float visibility = 0.0;
    float taps = 0.0;
    for (int x = -2; x <= 2; ++x) {
        for (int y = -2; y <= 2; ++y) {
            float depth =
                texture(shadowTex, coord + vec3(vec2(x, y) * texel * radius * 0.4, 0.0)).r;
            visibility += receiver > depth ? 0.0 : 1.0;
            taps += 1.0;
        }
    }
    return visibility / taps;
}

float SampleShadow(vec3 worldPos, int cascade, float NdotL) {
    vec4 lightPos = scene.lightViewProjection[cascade] * vec4(worldPos, 1.0);
    vec3 projected = lightPos.xyz / lightPos.w;
    vec2 uv = projected.xy * 0.5 + 0.5;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0 || projected.z > 1.0) {
        return 1.0;
    }

    float bias = max(0.0025 * (1.0 - NdotL), 0.0006);
    float receiver = projected.z - bias;
    vec2 texel = 1.0 / vec2(textureSize(shadowMap, 0).xy);
    return PcssShadow(shadowMap, vec3(uv, float(cascade)), receiver, texel,
                      scene.cascadeSplits.w);
}

// 聚光/点光阴影：点光按主方向选面，聚光直接使用透视矩阵。
float SampleLightShadow(vec3 worldPos, GpuLight light, float NdotL) {
    float layerStart = light.lightParams.y;
    float faceCount = light.lightParams.z;
    if (layerStart < -0.5 || faceCount < 0.5) {
        return 1.0;
    }

    int baseLayer = int(layerStart + 0.5);
    int face = 0;
    if (light.colorIntensity.w < 1.5) {
        vec3 dir = worldPos - light.positionRange.xyz;
        vec3 absDir = abs(dir);
        if (absDir.x >= absDir.y && absDir.x >= absDir.z) {
            face = dir.x > 0.0 ? 0 : 1;
        } else if (absDir.y >= absDir.z) {
            face = dir.y > 0.0 ? 2 : 3;
        } else {
            face = dir.z > 0.0 ? 4 : 5;
        }
    }

    vec4 clip = lightShadowData.matrices[baseLayer * 6 + face] * vec4(worldPos, 1.0);
    if (clip.w <= 0.0) {
        return 1.0;
    }
    vec3 projected = clip.xyz / clip.w;
    vec2 uv = projected.xy * 0.5 + 0.5;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0 || projected.z > 1.0) {
        return 1.0;
    }

    int imageLayer = baseLayer + (faceCount > 1.5 ? face : 0);
    float bias = max(0.0020 * (1.0 - NdotL), 0.0005);
    float receiver = projected.z - bias;
    vec2 texel = 1.0 / vec2(textureSize(lightShadowMap, 0).xy);
    return PcssShadow(lightShadowMap, vec3(uv, float(imageLayer)), receiver, texel,
                      scene.cascadeSplits.w);
}

// 级联选择 + 级联间混合；关闭阴影或超出最远级联时返回 1。
float ShadowFactor(vec3 worldPos, int cascade, float viewDepth, float NdotL) {
    if (scene.params.y < 0.5) {
        return 1.0;
    }
    if (viewDepth > scene.cascadeSplits.z) {
        return 1.0;
    }

    float shadow = SampleShadow(worldPos, cascade, NdotL);
    if (cascade < 2) {
        float splitFar = cascade == 0 ? scene.cascadeSplits.x : scene.cascadeSplits.y;
        float blendStart = splitFar * 0.85;
        if (viewDepth > blendStart) {
            float t = clamp((viewDepth - blendStart) / max(splitFar - blendStart, 1e-3), 0.0, 1.0);
            shadow = mix(shadow, SampleShadow(worldPos, cascade + 1, NdotL), t);
        }
    }
    return shadow;
}
