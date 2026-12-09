#version 450

// 延迟贴花：程序化单位立方体（无需顶点缓冲），只负责光栅化贴花体积盒。

layout(set = 0, binding = 0) uniform SceneUniform {
    mat4 viewProjection;
} scene;

layout(push_constant) uniform PushConstants {
    mat4 model;
    uint materialIndex;
} pc;

const vec3 CUBE_POS[8] = vec3[8](
    vec3(-0.5, -0.5, -0.5), vec3(0.5, -0.5, -0.5), vec3(0.5, 0.5, -0.5), vec3(-0.5, 0.5, -0.5),
    vec3(-0.5, -0.5, 0.5),  vec3(0.5, -0.5, 0.5),  vec3(0.5, 0.5, 0.5),  vec3(-0.5, 0.5, 0.5));

const int CUBE_INDEX[36] = int[36](
    0, 2, 1, 0, 3, 2, // -Z
    4, 5, 6, 4, 6, 7, // +Z
    0, 1, 5, 0, 5, 4, // -Y
    3, 7, 6, 3, 6, 2, // +Y
    0, 4, 7, 0, 7, 3, // -X
    1, 2, 6, 1, 6, 5  // +X
);

void main() {
    vec3 local = CUBE_POS[CUBE_INDEX[gl_VertexIndex]];
    vec4 world = pc.model * vec4(local, 1.0);
    gl_Position = scene.viewProjection * world;
}
