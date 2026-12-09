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

layout(location = 0) out vec3 fragRay;

void main() {
    vec2 pos = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    vec2 ndc = pos * 2.0 - 1.0;
    gl_Position = vec4(ndc, 1.0, 1.0);

    vec4 world = scene.inverseViewProjection * vec4(ndc, 1.0, 1.0);
    fragRay = world.xyz / world.w - scene.cameraPosition.xyz;
}
