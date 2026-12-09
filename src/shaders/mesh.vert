#version 450

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec4 inColor;
// 八面体编码的法线（R16G16_SNORM）。
layout(location = 2) in vec2 inNormalOct;
layout(location = 3) in vec2 inUV;

// 将八面体编码解码回单位法线。
vec3 DecodeOctahedral(vec2 e) {
    vec3 n = vec3(e.x, e.y, 1.0 - abs(e.x) - abs(e.y));
    if (n.z < 0.0) {
        n.xy = (1.0 - abs(n.yx)) * sign(n.xy + vec2(1e-6));
    }
    return normalize(n);
}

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

// 实例矩阵：每次实例化绘制从该缓冲按 gl_InstanceIndex 读取模型矩阵。
layout(set = 0, binding = 5) readonly buffer InstanceBuffer {
    mat4 models[];
} instances;

layout(location = 0) out vec4 fragColor;
layout(location = 1) out vec3 fragNormal;
layout(location = 2) out vec2 fragUV;
layout(location = 3) out vec3 fragWorldPos;

void main() {
    mat4 model = instances.models[gl_InstanceIndex];
    vec4 worldPosition = model * vec4(inPosition, 1.0);
    gl_Position = scene.viewProjection * worldPosition;

    fragColor = inColor;
    // 法线使用逆转置矩阵，保证非均匀缩放下方向仍然正确。
    mat3 normalMatrix = transpose(inverse(mat3(model)));
    fragNormal = normalMatrix * DecodeOctahedral(inNormalOct);
    fragUV = inUV;
    fragWorldPos = worldPosition.xyz;
}
