#version 460
#extension GL_EXT_ray_tracing : require

// 未命中：按射线方向生成天空渐变。
layout(location = 0) rayPayloadInEXT vec4 payload;

void main() {
    const vec3 direction = normalize(gl_WorldRayDirectionEXT);
    const float t = clamp(direction.y * 0.5 + 0.5, 0.0, 1.0);
    const vec3 horizon = vec3(0.10, 0.13, 0.20);
    const vec3 zenith = vec3(0.35, 0.55, 0.95);
    payload = vec4(mix(horizon, zenith, t), -1.0);
}
