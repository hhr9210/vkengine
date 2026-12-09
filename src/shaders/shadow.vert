#version 450

layout(location = 0) in vec3 inPosition;
layout(location = 3) in vec2 inUV;

layout(location = 0) out vec2 fragUV;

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

// 阴影通道实例矩阵：每个级联 / 每层光照阴影占一段连续区域。
layout(set = 1, binding = 0) readonly buffer ShadowInstances {
    mat4 models[];
} shadowInstances;

// 聚光/点光阴影矩阵，索引 = 起始层 * 6 + 面。
layout(set = 0, binding = 9) readonly buffer LightShadowMatrices {
    mat4 matrices[];
} lightShadowData;

layout(push_constant) uniform PushConstants {
    // x：0 级联阴影 / 1 聚光点光阴影；y：级联索引或矩阵索引。
    ivec4 mode;
    // Bindless 材质索引（片段着色器使用，顶点侧忽略）。
    uint materialIndex;
} pc;

void main() {
    mat4 model = shadowInstances.models[gl_InstanceIndex];
    mat4 viewProjection = pc.mode.x == 0 ? scene.lightViewProjection[pc.mode.y]
                                         : lightShadowData.matrices[pc.mode.y];
    gl_Position = viewProjection * model * vec4(inPosition, 1.0);
    fragUV = inUV;
}
