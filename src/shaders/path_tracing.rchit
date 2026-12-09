#version 460
#extension GL_EXT_ray_tracing : require
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require

// 路径追踪的命中着色器：只回传几何信息与漫反射反照率。
struct MeshInfo {
    uint64_t vertexAddress;
    uint64_t indexAddress;
    uint vertexStride;
    uint padding;
};

struct Payload {
    vec3 albedo;
    float hitT;
    vec3 normal;
    float hit;
};

layout(set = 0, binding = 2, std430) readonly buffer MeshTable { MeshInfo meshes[]; };
layout(location = 0) rayPayloadInEXT Payload payload;

layout(buffer_reference, std430) buffer FloatBuffer { float values[]; };
layout(buffer_reference, std430) buffer UintBuffer { uint values[]; };

vec3 palette(uint index) {
    const float f = float(index);
    return 0.45 + 0.35 * cos(6.2831853 * (vec3(0.00, 0.33, 0.67) + f * 0.17));
}

void main() {
    const uint meshIndex = uint(gl_InstanceCustomIndexEXT);
    const MeshInfo mesh = meshes[meshIndex];
    const uint stride = mesh.vertexStride / 4u;
    const uint base = uint(gl_PrimitiveID) * 3u;

    UintBuffer indices = UintBuffer(mesh.indexAddress);
    FloatBuffer vertices = FloatBuffer(mesh.vertexAddress);

    const uint i0 = indices.values[base + 0u];
    const uint i1 = indices.values[base + 1u];
    const uint i2 = indices.values[base + 2u];

    const vec3 p0 = vec3(vertices.values[i0 * stride + 0u], vertices.values[i0 * stride + 1u],
                         vertices.values[i0 * stride + 2u]);
    const vec3 p1 = vec3(vertices.values[i1 * stride + 0u], vertices.values[i1 * stride + 1u],
                         vertices.values[i1 * stride + 2u]);
    const vec3 p2 = vec3(vertices.values[i2 * stride + 0u], vertices.values[i2 * stride + 1u],
                         vertices.values[i2 * stride + 2u]);

    vec3 normal = normalize(cross(p1 - p0, p2 - p0));
    if (dot(normal, normalize(gl_WorldRayDirectionEXT)) > 0.0) {
        normal = -normal;
    }

    payload.albedo = palette(meshIndex);
    payload.normal = normal;
    payload.hitT = gl_HitTEXT;
    payload.hit = 1.0;
}
