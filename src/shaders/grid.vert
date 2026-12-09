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

layout(location = 0) out float vFixed;
layout(location = 1) out vec3 vWorld;
layout(location = 2) out float vAxis;

// 每条主轴 2*60+1 条线，共 242 条线 / 484 个顶点。
const int kHalfCount = 60;

void main() {
    int lineIndex = gl_VertexIndex >> 1;
    int endpoint = gl_VertexIndex & 1;
    const int perAxis = kHalfCount * 2 + 1;
    int axis = lineIndex / perAxis;
    int offsetIndex = lineIndex - axis * perAxis;

    vec3 cam = scene.cameraPosition.xyz;
    float baseX = floor(cam.x);
    float baseZ = floor(cam.z);
    float extent = float(kHalfCount);

    vec3 world;
    if (axis == 0) {
        // 沿 X 方向的线，固定在整数 Z 上。
        world.x = baseX + (endpoint == 0 ? -extent : extent);
        world.z = baseZ + float(offsetIndex - kHalfCount);
        vFixed = world.z;
    } else {
        // 沿 Z 方向的线，固定在整数 X 上。
        world.x = baseX + float(offsetIndex - kHalfCount);
        world.z = baseZ + (endpoint == 0 ? -extent : extent);
        vFixed = world.x;
    }
    world.y = 0.002; // 轻微抬高，避免与地面共面产生 z-fighting
    vWorld = world;
    vAxis = float(axis);

    gl_Position = scene.viewProjection * vec4(world, 1.0);
}
