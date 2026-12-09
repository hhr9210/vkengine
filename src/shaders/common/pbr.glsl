// 共享 PBR / NPR 光照函数：前向（mesh.frag）与延迟（deferred.frag）保持一致。
// 依赖 scene.glsl 中的 scene UBO。

const float PI = 3.14159265359;

float DistributionGGX(float NdotH, float roughness) {
    float a = roughness * roughness;
    float a2 = a * a;
    float d = NdotH * NdotH * (a2 - 1.0) + 1.0;
    return a2 / max(PI * d * d, 1e-5);
}

float GeometrySchlick(float NdotX, float roughness) {
    float k = (roughness + 1.0) * (roughness + 1.0) / 8.0;
    return NdotX / (NdotX * (1.0 - k) + k);
}

// 各向异性 GGX：at / ab 分别为切线、副切线方向的 alpha（= 粗糙度平方）。
float DistributionGGXAniso(float NdotH, float TdotH, float BdotH, float at, float ab) {
    float a2 = at * ab;
    vec3 v = vec3(ab * TdotH, at * BdotH, a2 * NdotH);
    float v2 = dot(v, v);
    return a2 / max(PI * v2 * v2, 1e-6);
}

// 由世界法线与角度构造切向（拉丝方向），无需 UV 切线。
vec3 AnisoTangent(vec3 N, float angle) {
    vec3 up = abs(N.y) < 0.99 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
    vec3 T = normalize(cross(up, N));
    vec3 B = cross(N, T);
    return normalize(T * cos(angle) + B * sin(angle));
}

// 特殊材质在常规 PBR 之外追加的光照项：
// 1 清漆（第二层高光）/ 2 布料（掠射绒光）/ 3 皮肤（包裹漫反射 + 背光透射）。
vec3 SpecialMaterialLight(vec3 N, vec3 V, vec3 L, vec3 H, vec3 albedo, vec3 radiance,
                          float NdotL, float NdotV, float shadingModel, float coatRoughness,
                          vec3 sheenTint, float sheenStrength, float sssStrength) {
    if (shadingModel < 0.5) {
        return vec3(0.0);
    }
    if (shadingModel < 1.5) {
        const float NdotH = max(dot(N, H), 0.0);
        const float VdotH = max(dot(V, H), 0.0);
        const float D = DistributionGGX(NdotH, coatRoughness);
        const float G = GeometrySchlick(NdotL, coatRoughness) *
                        GeometrySchlick(NdotV, coatRoughness);
        const vec3 F = vec3(0.04 + 0.96 * pow(1.0 - VdotH, 5.0));
        return D * G * F / (4.0 * NdotL * NdotV + 0.001) * radiance * NdotL;
    }
    if (shadingModel < 2.5) {
        const float grazing = pow(1.0 - NdotV, 3.0);
        const float sheen = pow(1.0 - max(dot(N, H), 0.0), 3.0);
        return sheenTint * sheenStrength * (0.45 * grazing + 0.35 * sheen) * radiance * NdotL;
    }
    const float wrap = clamp((dot(N, L) + 0.5) / 1.5, 0.0, 1.0);
    const float back = pow(max(dot(V, -L), 0.0), 3.0);
    const vec3 tint = albedo * vec3(1.0, 0.45, 0.32);
    return tint * sssStrength * radiance * (0.22 * wrap + 0.35 * back);
}

// 卡通（NPR）光照：半兰伯特量化成有限色阶 + 边缘光 + 硬高光。
vec3 ToonLight(vec3 N, vec3 V, vec3 L, vec3 albedo, vec3 radiance, float shadow, float bands) {
    const vec3 light = radiance * shadow;
    const float wrap = clamp(dot(N, L) * 0.5 + 0.5, 0.0, 1.0);
    const float b = max(bands, 1.0);
    float level = clamp(floor(wrap * b) / max(b - 1.0, 1.0), 0.0, 1.0);
    vec3 color = albedo * level * light;
    const float rim = pow(1.0 - max(dot(N, V), 0.0), 3.0);
    color += light * rim * 0.35;
    const vec3 H = normalize(L + V);
    const float spec = smoothstep(0.94, 0.98, dot(N, H));
    color += light * spec * 0.8;
    return color;
}
