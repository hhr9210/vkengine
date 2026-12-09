#version 450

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

layout(location = 0) in float vFixed;
layout(location = 1) in vec3 vWorld;
layout(location = 2) in float vAxis;

layout(location = 0) out vec4 outColor;

void main() {
    vec3 cam = scene.cameraPosition.xyz;
    float distanceToCamera = length(vWorld.xz - cam.xz);
    float fade = 1.0 - smoothstep(24.0, 60.0, distanceToCamera);
    if (fade <= 0.001) {
        discard;
    }

    // 每 10 格一条主网格线，颜色略亮。
    bool major = abs(mod(vFixed, 10.0)) < 0.01;
    vec3 color = major ? vec3(0.44, 0.46, 0.50) : vec3(0.32, 0.34, 0.37);
    float alpha = major ? 0.40 : 0.22;

    // 世界坐标轴：沿 X 的线在 z=0 处为红色，沿 Z 的线在 x=0 处为蓝色。
    if (vAxis < 0.5 && abs(vFixed) < 0.5) {
        color = vec3(0.85, 0.32, 0.30);
        alpha = 0.65;
    } else if (vAxis > 0.5 && abs(vFixed) < 0.5) {
        color = vec3(0.30, 0.50, 0.90);
        alpha = 0.65;
    }

    outColor = vec4(color, alpha * fade);
}
