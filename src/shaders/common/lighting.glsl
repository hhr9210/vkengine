// 共享光照管线：SurfaceShading 汇总表面参数，提供直接光 / IBL / 聚簇光 / 平面反射 / 调试视图。
// 依赖 scene.glsl、pbr.glsl、shadow.glsl、cluster.glsl。

struct SurfaceShading {
    vec3 N;
    vec3 V;
    vec3 albedo;
    vec3 F0;
    float metallic;
    float roughness;
    float anisotropy;
    vec3 anisoT;
    vec3 anisoB;
    float alphaT;
    float alphaB;
    float clearcoatRoughness;
    vec3 sheenTint;
    float sheenStrength;
    float sssStrength;
    float shadingModel;
    float toonBands;
    bool toon;
};

// 太阳（主方向光）：cascade / viewDepth 用于级联阴影选择。
vec3 DirectSunLight(SurfaceShading s, vec3 worldPos, int cascade, float viewDepth) {
    vec3 L = normalize(-scene.lightDirection.xyz);
    vec3 H = normalize(L + s.V);
    float NdotL = max(dot(s.N, L), 0.0);
    float NdotV = max(dot(s.N, s.V), 1e-4);
    float NdotH = max(dot(s.N, H), 0.0);
    float VdotH = max(dot(s.V, H), 0.0);
    float shadow = ShadowFactor(worldPos, cascade, viewDepth, NdotL);
    vec3 radiance = scene.lightColor.rgb * scene.lightDirection.w;
    if (s.toon) {
        return ToonLight(s.N, s.V, L, s.albedo, radiance, shadow, s.toonBands);
    }
    vec3 F = s.F0 + (1.0 - s.F0) * pow(1.0 - VdotH, 5.0);
    float specD = s.anisotropy > 0.001
                      ? DistributionGGXAniso(NdotH, dot(s.anisoT, H), dot(s.anisoB, H),
                                             s.alphaT, s.alphaB)
                      : DistributionGGX(NdotH, s.roughness);
    vec3 specular = specD * GeometrySchlick(NdotL, s.roughness) *
                    GeometrySchlick(NdotV, s.roughness) * F / (4.0 * NdotL * NdotV + 0.001);
    vec3 kD = (1.0 - F) * (1.0 - s.metallic);

    vec3 color = (kD * s.albedo / PI + specular) * radiance * NdotL * shadow;
    color += SpecialMaterialLight(s.N, s.V, L, H, s.albedo, radiance, NdotL, NdotV,
                                  s.shadingModel, s.clearcoatRoughness, s.sheenTint,
                                  s.sheenStrength, s.sssStrength) * shadow;
    return color;
}

// split-sum 预过滤 IBL：漫反射辐照度 + 镜面预过滤 + BRDF LUT。
vec3 ApplyIBL(SurfaceShading s) {
    vec3 irradiance = texture(irradianceMap, s.N).rgb;
    if (s.toon) {
        // 卡通材质只用环境漫反射压平明暗，避免镜面反射破坏风格。
        return s.albedo * irradiance * 0.4 * scene.params.x;
    }
    float NdotV = max(dot(s.N, s.V), 1e-4);
    vec3 diffuseIBL = s.albedo * irradiance * (1.0 - s.metallic);
    vec3 R = reflect(-s.V, s.N);
    float maxLod = scene.params.w;
    vec3 prefiltered = textureLod(prefilteredMap, R, s.roughness * maxLod).rgb;
    vec2 brdf = texture(brdfLUT, vec2(NdotV, s.roughness)).rg;
    vec3 specularIBL = prefiltered * (s.F0 * brdf.x + brdf.y);
    vec3 color = (diffuseIBL + specularIBL) * scene.params.x;

    // 特殊材质的 IBL 追加：清漆环境反射 / 布料环境绒光。
    if (s.shadingModel > 0.5 && s.shadingModel < 1.5) {
        vec3 coatEnv = textureLod(prefilteredMap, R, s.clearcoatRoughness * maxLod).rgb;
        color += coatEnv * 0.35 * scene.params.x;
    } else if (s.shadingModel > 1.5 && s.shadingModel < 2.5) {
        color += s.sheenTint * s.sheenStrength * irradiance * 0.18 * scene.params.x;
    }
    return color;
}

// Clustered 点光/聚光：只遍历该片元所属簇内的光源。
vec3 ClusterLighting(vec3 worldPos, SurfaceShading s) {
    uint clusterIndex = ClusterIndexAt(worldPos);
    uint lightCount = min(clusterCounts.counts[clusterIndex], 32u);
    float NdotV = max(dot(s.N, s.V), 1e-4);
    vec3 color = vec3(0.0);
    for (uint i = 0; i < lightCount; ++i) {
        uint lightIndex = clusterIndices.indices[clusterIndex * 32u + i];
        GpuLight light = lightBuffer.lights[lightIndex];
        vec3 toLight = light.positionRange.xyz - worldPos;
        float distanceSquared = dot(toLight, toLight);
        float distance = sqrt(distanceSquared);
        if (distance > light.positionRange.w) {
            continue;
        }
        vec3 Lp = toLight / max(distance, 1e-5);
        float NdotLp = max(dot(s.N, Lp), 0.0);
        if (NdotLp <= 0.0) {
            continue;
        }
        vec3 Hp = normalize(Lp + s.V);
        float NdotHp = max(dot(s.N, Hp), 0.0);
        float VdotHp = max(dot(s.V, Hp), 0.0);
        vec3 Fp = s.F0 + (1.0 - s.F0) * pow(1.0 - VdotHp, 5.0);
        float specDp = s.anisotropy > 0.001
                           ? DistributionGGXAniso(NdotHp, dot(s.anisoT, Hp), dot(s.anisoB, Hp),
                                                  s.alphaT, s.alphaB)
                           : DistributionGGX(NdotHp, s.roughness);
        vec3 specularP = specDp * GeometrySchlick(NdotLp, s.roughness) *
                         GeometrySchlick(NdotV, s.roughness) * Fp /
                         (4.0 * NdotLp * NdotV + 0.001);
        vec3 kDp = (1.0 - Fp) * (1.0 - s.metallic);

        float window = clamp(1.0 - pow(distance / max(light.positionRange.w, 1e-4), 4.0), 0.0, 1.0);
        float attenuation = window * window / (distanceSquared + 1.0);
        if (light.colorIntensity.w > 1.5) {
            vec3 spotDirection = normalize(light.directionCos.xyz);
            float cosAngle = dot(-Lp, spotDirection);
            float innerCos = max(light.lightParams.x, light.directionCos.w + 1e-4);
            attenuation *= smoothstep(light.directionCos.w, innerCos, cosAngle);
        }
        vec3 radianceP = light.colorIntensity.rgb * attenuation;
        float lightShadow = SampleLightShadow(worldPos, light, NdotLp);
        if (s.toon) {
            color += ToonLight(s.N, s.V, Lp, s.albedo, radianceP, lightShadow, s.toonBands);
        } else {
            color += (kDp * s.albedo / PI + specularP) * radianceP * NdotLp * lightShadow;
            color += SpecialMaterialLight(s.N, s.V, Lp, Hp, s.albedo, radianceP, NdotLp, NdotV,
                                          s.shadingModel, s.clearcoatRoughness, s.sheenTint,
                                          s.sheenStrength, s.sssStrength) * lightShadow;
        }
    }
    return color;
}

// 平面反射：镜面材质按屏幕 UV 采样反射纹理，按 Fresnel 与粗糙度混合。
vec3 ApplyPlanarReflection(vec3 color, SurfaceShading s, vec2 reflectionUV, float enabled) {
    if (enabled <= 0.5 || scene.reflectionParams.y <= 0.0) {
        return color;
    }
    vec3 reflectionColor = texture(planarReflectionMap, reflectionUV).rgb;
    float NdotV = max(dot(s.N, s.V), 1e-4);
    float fresnel = 0.04 + 0.96 * pow(1.0 - NdotV, 5.0);
    float weight = clamp(scene.reflectionParams.y * (1.0 - s.roughness) *
                             (0.55 + 0.45 * fresnel), 0.0, 1.0);
    return mix(color, reflectionColor, weight);
}

// 调试视图：1 反照率 / 2 法线 / 3 粗糙度 / 4 金属度 / 5 级联 / 6 深度 / 7 自发光。
vec3 ApplyDebugView(int debugMode, SurfaceShading s, vec3 color, vec3 emissive,
                    float viewDepth, int cascade) {
    if (debugMode == 1) {
        color = s.albedo;
    } else if (debugMode == 2) {
        color = s.N * 0.5 + 0.5;
    } else if (debugMode == 3) {
        color = vec3(s.roughness);
    } else if (debugMode == 4) {
        color = vec3(s.metallic);
    } else if (debugMode == 5) {
        vec3 cascadeColors[3] = vec3[3](vec3(1.0, 0.25, 0.2), vec3(0.25, 1.0, 0.3),
                                        vec3(0.25, 0.5, 1.0));
        color = viewDepth > scene.cascadeSplits.z ? vec3(0.15) : cascadeColors[cascade];
    } else if (debugMode == 6) {
        // 线性视图深度（越远越亮）。
        color = vec3(1.0 - exp(-viewDepth * 0.05));
    } else if (debugMode == 7) {
        color = emissive;
    }

    // 调试视图不叠加自发光，避免干扰其他通道观察。
    if (debugMode == 0) {
        color += emissive;
    }
    return color;
}
