#version 450

layout(location = 0) in vec2 fragUV;
layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 0) uniform sampler2D hdrMap;
layout(set = 0, binding = 1) uniform sampler2D bloomMap;
layout(set = 0, binding = 2) uniform sampler2D aoMap;
layout(set = 0, binding = 3) uniform sampler2D ssrMap;
layout(set = 0, binding = 4) uniform sampler2D depthMap;
// 屏幕空间全局光照（半分辨率间接光）。
layout(set = 0, binding = 6) uniform sampler2D ssgiMap;
// 皮肤次表面掩码（延迟模式 G-Buffer materialB，前向模式绑定占位纹理）。
layout(set = 0, binding = 7) uniform sampler2D sssMaskMap;
// 材质扩展 A（延迟模式 G-Buffer materialA，x = 着色模型），用于限制描边只作用于 Toon。
layout(set = 0, binding = 8) uniform sampler2D materialAMap;

layout(set = 0, binding = 5) uniform SceneUniform {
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
    float exposure;
    float bloomIntensity;
    float aoStrength;
    float tonemapMode; // 0 Reinhard / 1 ACES / 2 AgX
    float focusDistance;
    float dofRange;
    float dofAperture;
    float dofEnabled;
    float shutter;
    float motionBlurEnabled;
    float reflectionStrength;
    float ssrEnabled;
    float nearZ;
    float farZ;
    float colorContrast;
    float colorSaturation;
    float colorTemperature;
    float vignette;
    float ssgiStrength;
    // 屏幕空间皮肤次表面散射开关。
    float sssEnabled;
    // 屏幕空间描边（NPR）：粗细/颜色来自材质，强度为全局风格系数。
    float outlineStrength;
    float outlineEnabled;
    float debugView; // 0 正常 / 1 HDR / 2 Bloom / 3 SSAO / 4 SSR / 5 SSGI
} pc;

vec3 AcesToneMap(vec3 color) {
    const float a = 2.51;
    const float b = 0.03;
    const float c = 2.43;
    const float d = 0.59;
    const float e = 0.14;
    return clamp((color * (a * color + b)) / (color * (c * color + d) + e), 0.0, 1.0);
}

vec3 ReinhardToneMap(vec3 color) {
    return color / (color + vec3(1.0));
}

// Narkowicz / Filament 风格的 AgX 近似：先转到 AgX 色彩空间，
// 在 log2 曝光区间做 S 曲线压缩，再转回线性。
vec3 AgxContrastApprox(vec3 x) {
    vec3 x2 = x * x;
    vec3 x4 = x2 * x2;
    return 15.5 * x4 * x2 - 40.14 * x4 * x + 31.96 * x4 - 6.868 * x2 * x + 0.4298 * x2 +
           0.1191 * x - 0.00232;
}

vec3 AgxToneMap(vec3 color) {
    const mat3 agxIn = mat3(vec3(0.856627153315983, 0.137318972929847, 0.111898212999950),
                            vec3(0.095121240538159, 0.761241990602591, 0.076799418603190),
                            vec3(0.048251606145858, 0.101439036467562, 0.811302368396859));
    const mat3 agxOut = mat3(vec3(1.127100581814437, -0.141329763498438, -0.141329763498438),
                             vec3(-0.110606643096603, 1.157823702216272, -0.110606643096603),
                             vec3(-0.016493938717835, -0.016493938717835, 1.251936406595040));
    const float agxMinEv = -12.47393;
    const float agxMaxEv = 4.026069;

    color = agxIn * color;
    color = clamp(log2(max(color, vec3(1e-10))), agxMinEv, agxMaxEv);
    color = (color - agxMinEv) / (agxMaxEv - agxMinEv);
    color = AgxContrastApprox(color);
    color = agxOut * color;
    return max(color, vec3(0.0));
}

vec3 WorldPosition(vec2 uv, float depth) {
    vec4 world = scene.inverseViewProjection * vec4(uv * 2.0 - 1.0, depth, 1.0);
    return world.xyz / world.w;
}

// 指定屏幕坐标处的线性视距，用于深度拉普拉斯描边。
float LinearDepthAt(vec2 uv) {
    vec2 clampedUV = clamp(uv, vec2(0.0), vec2(1.0));
    float d = texture(depthMap, clampedUV).r;
    vec3 world = WorldPosition(clampedUV, d);
    return length(world - scene.cameraPosition.xyz);
}

// 描边邻域深度：若该像素被更近的非 Toon 几何遮挡，则它属于前方物体的轮廓，
// 不能当作当前 Toon 物体的轮廓参与拉普拉斯，否则重叠处会多出一条黑边。
float OutlineNeighborDepth(vec2 uv, float centerDepth) {
    float d = LinearDepthAt(uv);
    if (d < centerDepth * 0.98 - 0.01) {
        const float isToon =
            step(3.5, texture(materialAMap, clamp(uv, vec2(0.0), vec2(1.0))).x);
        if (isToon < 0.5) {
            return centerDepth;
        }
    }
    return d;
}

// AO 以半分辨率渲染：按 4 邻域做深度感知的双线性上采样，
// 避免半分辨率结果在轮廓处渗到背景，形成“凭空变暗”的暗晕。
float SampleAO(vec2 uv) {
    ivec2 aoSize = textureSize(aoMap, 0);
    ivec2 depthSize = textureSize(depthMap, 0);
    vec2 aoPos = uv * vec2(aoSize) - 0.5;
    ivec2 base = ivec2(floor(aoPos));
    vec2 frac = aoPos - vec2(base);
    float centerDepth = texture(depthMap, uv).r;

    float sum = 0.0;
    float weightSum = 0.0;
    for (int y = 0; y <= 1; ++y) {
        for (int x = 0; x <= 1; ++x) {
            float bilinear =
                (x == 0 ? 1.0 - frac.x : frac.x) * (y == 0 ? 1.0 - frac.y : frac.y);
            if (bilinear <= 0.0) {
                continue;
            }
            ivec2 aoPixel = clamp(base + ivec2(x, y), ivec2(0), aoSize - 1);
            vec2 aoUV = (vec2(aoPixel) + 0.5) / vec2(aoSize);
            // 用 AO 像素中心对应的全分辨率深度判断是否属于同一表面。
            ivec2 depthPixel =
                clamp(ivec2(aoUV * vec2(depthSize)), ivec2(0), depthSize - 1);
            float d = texelFetch(depthMap, depthPixel, 0).r;
            float w = bilinear / (1.0 + abs(d - centerDepth) * 500.0);
            sum += texture(aoMap, aoUV).r * w;
            weightSum += w;
        }
    }
    return weightSum > 1.0e-6 ? sum / weightSum : texture(aoMap, uv).r;
}

void main() {
    float depth = texture(depthMap, fragUV).r;
    vec3 hdr = texture(hdrMap, fragUV).rgb;

    // 后期 RT 调试视图：直接显示指定缓冲，跳过后处理合成。
    if (pc.debugView > 0.5) {
        vec3 debug = vec3(0.0);
        if (pc.debugView < 1.5) {
            // HDR（仅曝光 + 色调映射）
            vec3 c = AcesToneMap(max(hdr * pc.exposure, vec3(0.0)));
            debug = pow(c, vec3(1.0 / 2.2));
        } else if (pc.debugView < 2.5) {
            // Bloom 缓冲
            vec3 c = AcesToneMap(max(texture(bloomMap, fragUV).rgb * pc.exposure, vec3(0.0)));
            debug = pow(c, vec3(1.0 / 2.2));
        } else if (pc.debugView < 3.5) {
            // SSAO：1 为无遮挡，0 为全遮挡
            debug = vec3(SampleAO(fragUV));
        } else if (pc.debugView < 4.5) {
            // SSR：显示反射颜色，未命中为黑
            vec3 reflection = texture(ssrMap, fragUV).rgb;
            debug = pow(clamp(reflection, 0.0, 1.0), vec3(1.0 / 2.2));
        } else {
            // SSGI
            vec3 c = AcesToneMap(max(texture(ssgiMap, fragUV).rgb * pc.exposure, vec3(0.0)));
            debug = pow(c, vec3(1.0 / 2.2));
        }
        outColor = vec4(debug, 1.0);
        return;
    }

    // 相机运动模糊：用上一帧视图投影重投影，沿速度方向多次采样 HDR。
    if (pc.motionBlurEnabled > 0.5 && depth < 0.9999) {
        vec3 world = WorldPosition(fragUV, depth);
        vec4 prevClip = scene.prevViewProjection * vec4(world, 1.0);
        if (prevClip.w > 0.0) {
            vec2 prevUV = prevClip.xy / prevClip.w * 0.5 + 0.5;
            vec2 velocity = (fragUV - prevUV) * pc.shutter;
            // 限制过大的屏幕空间速度，避免镜头切换时的整屏拖影。
            if (max(abs(velocity.x), abs(velocity.y)) < 0.08) {
                vec3 accum = hdr;
                float weight = 1.0;
                const int kSamples = 8;
                for (int i = 1; i <= kSamples; ++i) {
                    vec2 uv = clamp(fragUV + velocity * (float(i) / float(kSamples)),
                                    vec2(0.001), vec2(0.999));
                    accum += texture(hdrMap, uv).rgb;
                    weight += 1.0;
                }
                hdr = accum / weight;
            }
        }
    }

    // 景深：按与对焦平面的距离计算弥散圆，用黄金角螺旋采样做散景模糊。
    if (pc.dofEnabled > 0.5 && depth < 0.9999) {
        vec3 world = WorldPosition(fragUV, depth);
        float distance = length(world - scene.cameraPosition.xyz);
        float coc = clamp(abs(distance - pc.focusDistance) / max(pc.dofRange, 0.001), 0.0, 1.0);
        if (coc > 0.002) {
            float radius = coc * pc.dofAperture * 0.01;
            vec3 accum = hdr;
            float weight = 1.0;
            const int kSamples = 12;
            for (int i = 0; i < kSamples; ++i) {
                float fi = float(i);
                float angle = fi * 2.39996323;
                float r = sqrt((fi + 0.5) / float(kSamples)) * radius;
                vec2 offset = vec2(cos(angle), sin(angle)) * r;
                vec2 uv = clamp(fragUV + offset, vec2(0.001), vec2(0.999));
                accum += texture(hdrMap, uv).rgb;
                weight += 1.0;
            }
            hdr = accum / weight;
        }
    }

    // 屏幕空间反射：命中遮罩存于 alpha。
    if (pc.ssrEnabled > 0.5) {
        vec4 reflection = texture(ssrMap, fragUV);
        hdr += reflection.rgb * reflection.a * pc.reflectionStrength;
    }

    hdr += texture(bloomMap, fragUV).rgb * pc.bloomIntensity;
    float ao = mix(1.0, SampleAO(fragUV), pc.aoStrength);
    hdr *= ao;

    // 屏幕空间全局光照：对半分辨率结果做一次 5 点平滑，减少采样噪点。
    if (pc.ssgiStrength > 0.0001) {
        const ivec2 giSize = textureSize(ssgiMap, 0);
        const vec2 texel = 1.0 / vec2(giSize);
        vec3 gi = texture(ssgiMap, fragUV).rgb * 0.4;
        gi += texture(ssgiMap, fragUV + vec2(texel.x, 0.0)).rgb * 0.15;
        gi += texture(ssgiMap, fragUV - vec2(texel.x, 0.0)).rgb * 0.15;
        gi += texture(ssgiMap, fragUV + vec2(0.0, texel.y)).rgb * 0.15;
        gi += texture(ssgiMap, fragUV - vec2(0.0, texel.y)).rgb * 0.15;
        hdr += gi * pc.ssgiStrength;
    }

    // 皮肤次表面散射：对皮肤掩码区域做深度感知的小半径模糊，
    // 让光照在薄表面周围产生柔和的透光扩散。
    if (pc.sssEnabled > 0.5 && depth < 0.9999) {
        float centerMask = texture(sssMaskMap, fragUV).a;
        if (centerMask > 0.01) {
            const vec2 texel = 1.0 / vec2(textureSize(depthMap, 0));
            vec3 accum = hdr;
            float weight = 1.0;
            const int kSamples = 10;
            for (int i = 0; i < kSamples; ++i) {
                float fi = float(i);
                float angle = fi * 2.39996323;
                float radius = sqrt((fi + 0.5) / float(kSamples)) * 9.0;
                vec2 uv = clamp(fragUV + vec2(cos(angle), sin(angle)) * texel * radius,
                                vec2(0.001), vec2(0.999));
                float neighborDepth = texture(depthMap, uv).r;
                // 深度接近才混合，避免前景/背景颜色渗入皮肤。
                float depthWeight = 1.0 - smoothstep(0.001, 0.004, abs(neighborDepth - depth));
                float maskWeight = texture(sssMaskMap, uv).a;
                float w = depthWeight * maskWeight;
                accum += texture(hdrMap, uv).rgb * w;
                weight += w;
            }
            hdr = mix(hdr, accum / weight, clamp(centerMask, 0.0, 1.0));
        }
    }

    // NPR 描边：只对 Toon 材质（着色模型 4）及其邻域生效，轮廓处线性视距的二阶差分显著。
    // 粗细与颜色取自 G-Buffer（materialA.w / materialB.rgb），支持每个 Toon 材质独立设置。
    float outlineMask = 0.0;
    vec3 outlineTint = vec3(0.0);
    if (pc.outlineEnabled > 0.5 && depth < 0.9999) {
        const vec2 probe = 1.0 / vec2(textureSize(depthMap, 0));
        const vec2 offsets[5] = {vec2(0.0), vec2(1.0, 0.0), vec2(-1.0, 0.0),
                                 vec2(0.0, 1.0), vec2(0.0, -1.0)};
        // 中心与四邻域：统计 Toon 像素数量，并累加其描边粗细与颜色（边缘处平滑过渡）。
        float toonCount = 0.0;
        float widthSum = 0.0;
        vec3 colorSum = vec3(0.0);
        for (int i = 0; i < 5; ++i) {
            const vec2 uv = clamp(fragUV + offsets[i] * probe, vec2(0.0), vec2(1.0));
            const vec4 materialA = texture(materialAMap, uv);
            const float isToon = step(3.5, materialA.x);
            toonCount += isToon;
            widthSum += isToon * max(materialA.w, 0.1);
            colorSum += isToon * texture(sssMaskMap, uv).rgb;
        }
        // 只有中心像素本身属于 Toon 材质时才落笔，避免线条溢到前方普通物体上。
        const float centerToon = step(3.5, texture(materialAMap, fragUV).x);
        if (toonCount > 0.5 && centerToon > 0.5) {
            const float inverseCount = 1.0 / toonCount;
            const vec2 texel = (widthSum * inverseCount) / vec2(textureSize(depthMap, 0));
            outlineTint = colorSum * inverseCount;
            float dc = LinearDepthAt(fragUV);
            float dl = OutlineNeighborDepth(fragUV - vec2(texel.x, 0.0), dc);
            float dr = OutlineNeighborDepth(fragUV + vec2(texel.x, 0.0), dc);
            float du = OutlineNeighborDepth(fragUV - vec2(0.0, texel.y), dc);
            float dd = OutlineNeighborDepth(fragUV + vec2(0.0, texel.y), dc);
            float lap = abs(dl + dr - 2.0 * dc) + abs(du + dd - 2.0 * dc);
            float rel = lap / max(dc, 1.0);
            outlineMask = smoothstep(0.006, 0.03, rel) * pc.outlineStrength;
        }
    }

    vec3 exposed = hdr * pc.exposure;
    vec3 mapped;
    if (pc.tonemapMode < 0.5) {
        mapped = ReinhardToneMap(exposed);
    } else if (pc.tonemapMode < 1.5) {
        mapped = AcesToneMap(exposed);
    } else {
        mapped = AgxToneMap(exposed);
    }

    // 调色：色温 → 对比度 → 饱和度 → 暗角。
    mapped *= vec3(1.0 + 0.15 * pc.colorTemperature, 1.0,
                   1.0 - 0.15 * pc.colorTemperature);
    mapped = clamp((mapped - 0.5) * pc.colorContrast + 0.5, 0.0, 1.0);
    float luma = dot(mapped, vec3(0.2126, 0.7152, 0.0722));
    mapped = clamp(mix(vec3(luma), mapped, pc.colorSaturation), 0.0, 1.0);
    if (pc.vignette > 0.0) {
        vec2 centered = fragUV - 0.5;
        float falloff = smoothstep(0.85, 0.15, length(centered) * 1.41421356);
        mapped *= mix(1.0, falloff, pc.vignette);
    }

    // 描边叠加在色调映射后的画面上，保持风格化线条的纯色观感。
    mapped = mix(mapped, outlineTint, clamp(outlineMask, 0.0, 1.0));

    outColor = vec4(mapped, 1.0);
}
