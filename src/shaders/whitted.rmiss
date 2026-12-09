#version 460
#extension GL_EXT_ray_tracing : require

// Whitted 模式的未命中：命中距离为负，颜色由 raygen 的天空函数计算。
struct Payload {
    vec3 albedo;
    float hitT;
    vec3 normal;
    float kind;
};

layout(location = 0) rayPayloadInEXT Payload payload;

void main() {
    payload.albedo = vec3(0.0);
    payload.hitT = -1.0;
    payload.normal = vec3(0.0, 1.0, 0.0);
    payload.kind = 0.0;
}
