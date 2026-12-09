#version 460
#extension GL_EXT_ray_tracing : require

// 路径追踪的未命中：标记 hit=0，天空颜色由 raygen 统一计算。
struct Payload {
    vec3 albedo;
    float hitT;
    vec3 normal;
    float hit;
};

layout(location = 0) rayPayloadInEXT Payload payload;

void main() {
    payload.albedo = vec3(0.0);
    payload.hitT = -1.0;
    payload.normal = vec3(0.0, 1.0, 0.0);
    payload.hit = 0.0;
}
