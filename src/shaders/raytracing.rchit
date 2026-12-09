#version 460
#extension GL_EXT_ray_tracing : require
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require

// 每个网格的设备地址表：顶点/索引缓冲地址与顶点步长。
struct MeshInfo {
    uint64_t vertexAddress;
    uint64_t indexAddress;
    uint vertexStride;
    uint padding;
};

layout(set = 0, binding = 2, std430) readonly buffer MeshTable { MeshInfo meshes[]; };
layout(location = 0) rayPayloadInEXT vec4 payload;

// 通过设备地址直接读取原始顶点/索引数据（顶点布局：position/color/normal/uv）。
layout(buffer_reference, std430) buffer FloatBuffer { float values[]; };
layout(buffer_reference, std430) buffer UintBuffer { uint values[]; };

vec3 palette(uint index) {
    const float f = float(index);
    return 0.42 + 0.38 * cos(6.2831853 * (vec3(0.00, 0.33, 0.67) + f * 0.17));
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
    const vec3 rayDirection = normalize(gl_WorldRayDirectionEXT);
    if (dot(normal, rayDirection) > 0.0) {
        normal = -normal;
    }

    const vec3 lightDirection = normalize(vec3(-0.45, -1.0, -0.35));
    const float diffuse = max(dot(normal, -lightDirection), 0.0);
    const float skyAmbient = clamp(0.5 + 0.5 * normal.y, 0.0, 1.0);

    const vec3 albedo = palette(meshIndex);
    vec3 color = albedo * (0.12 + 1.05 * diffuse);
    color += vec3(0.10, 0.14, 0.22) * skyAmbient;

    // 距离衰减，让加速结构实例的前后关系更清晰。
    color /= 1.0 + 0.012 * gl_HitTEXT * gl_HitTEXT;
    payload = vec4(color, gl_HitTEXT);
}
