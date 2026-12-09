#version 460
#extension GL_EXT_ray_tracing : require
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require

// Whitted 模式的命中着色器：回传反照率、朝向外部（顶点法线）的法线与材质类别。
// 顶点布局：position@0, packedNormal@12（八面体 int16x2）, packedUV@16, packedColor@20，共 24 字节。
struct MeshInfo {
    uint64_t vertexAddress;
    uint64_t indexAddress;
    uint vertexStride;
    uint materialKind;
};

struct Payload {
    vec3 albedo;
    float hitT;
    vec3 normal;
    float kind;
};

layout(set = 0, binding = 2, std430) readonly buffer MeshTable { MeshInfo meshes[]; };
layout(location = 0) rayPayloadInEXT Payload payload;

layout(buffer_reference, std430) buffer FloatBuffer { float values[]; };
layout(buffer_reference, std430) buffer UintBuffer { uint values[]; };

vec3 palette(uint index) {
    const float f = float(index);
    return 0.45 + 0.35 * cos(6.2831853 * (vec3(0.00, 0.33, 0.67) + f * 0.17));
}

// 八面体编码法线（R16G16_SNORM 存储在两个 int16 中）。
vec3 DecodeOctahedral(vec2 e) {
    vec3 n = vec3(e.x, e.y, 1.0 - abs(e.x) - abs(e.y));
    if (n.z < 0.0) {
        n.xy = (1.0 - abs(n.yx)) * sign(n.xy + vec2(1e-6));
    }
    return normalize(n);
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

    // 使用顶点法线，保证法线朝向物体外部（折射进出判断需要）。
    const vec3 n0 = DecodeOctahedral(
        unpackSnorm2x16(floatBitsToUint(vertices.values[i0 * stride + 3u])));
    const vec3 n1 = DecodeOctahedral(
        unpackSnorm2x16(floatBitsToUint(vertices.values[i1 * stride + 3u])));
    const vec3 n2 = DecodeOctahedral(
        unpackSnorm2x16(floatBitsToUint(vertices.values[i2 * stride + 3u])));

    vec3 normal = n0 + n1 + n2;
    if (dot(normal, normal) < 1e-8) {
        normal = cross(p1 - p0, p2 - p0);
    }
    normal = normalize(normal);

    payload.albedo = palette(meshIndex);
    payload.normal = normal;
    payload.hitT = gl_HitTEXT;
    payload.kind = float(mesh.materialKind);
}
