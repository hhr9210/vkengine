#version 450

layout(location = 0) in vec3 fragRay;

layout(set = 0, binding = 0) uniform SceneUniform {
    mat4 viewProjection;
    mat4 lightViewProjection[3];
    mat4 inverseViewProjection;
    vec4 cameraPosition;
    vec4 lightDirection;
    vec4 lightColor;
    vec4 params;
} scene;

// 预过滤立方体贴图：程序化天空或加载的 HDR 环境贴图（mip 0 作为背景）。
layout(set = 0, binding = 3) uniform samplerCube prefilteredMap;

layout(location = 0) out vec4 outColor;

void main() {
    vec3 ray = normalize(fragRay);
    // 背景直接采样环境立方体贴图，加载 HDR 后天空同步替换。
    vec3 sky = texture(prefilteredMap, ray).rgb;

    vec3 sunDirection = -normalize(scene.lightDirection.xyz);
    float sun = pow(max(dot(ray, sunDirection), 0.0), 800.0);
    sky += vec3(1.0, 0.88, 0.65) * sun * 18.0;

    // alpha = 0 标记天空像素：自动曝光测光时排除背景，避免镜头朝天时曝光骤降。
    outColor = vec4(sky, 0.0);
}
