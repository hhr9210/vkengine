// 场景级共享资源声明：前向 / 延迟通道共用的 UBO、光源、阴影与反射资源。
// 使用方需在 #version 之后先 include 本文件，再 include pbr / shadow / lighting。

layout(set = 0, binding = 0) uniform SceneUniform {
    mat4 viewProjection;
    mat4 lightViewProjection[3];
    mat4 inverseViewProjection;
    vec4 cameraPosition;
    vec4 lightDirection;
    vec4 lightColor;
    vec4 params;
    vec4 cascadeSplits;
    mat4 prevViewProjection;
    mat4 view;
    vec4 clusterParams; // x near, y far, z tanHalfFov, w aspect
    vec4 nprParams;     // x 卡通色阶数
    // x 镜面高度（极小时关闭裁剪）, y 反射强度, z/w 视口宽高（屏幕 UV 采样）。
    vec4 reflectionParams;
} scene;

struct GpuLight {
    vec4 positionRange;  // xyz 位置, w 半径
    vec4 colorIntensity; // rgb*强度, w 类型（1 点光 / 2 聚光）
    vec4 directionCos;   // xyz 方向, w 外锥余弦
    vec4 lightParams;    // x 内锥余弦, y 阴影起始层, z 阴影面数
};

layout(set = 0, binding = 6) readonly buffer LightBuffer {
    GpuLight lights[];
} lightBuffer;
layout(set = 0, binding = 7) readonly buffer ClusterCounts {
    uint counts[];
} clusterCounts;
layout(set = 0, binding = 8) readonly buffer ClusterIndices {
    uint indices[];
} clusterIndices;

layout(set = 0, binding = 1) uniform sampler2DArray shadowMap;
layout(set = 0, binding = 2) uniform samplerCube irradianceMap;
layout(set = 0, binding = 3) uniform samplerCube prefilteredMap;
layout(set = 0, binding = 4) uniform sampler2D brdfLUT;
// 聚光/点光阴影矩阵（索引 = 起始层 * 6 + 面）与阴影图数组。
layout(set = 0, binding = 9) readonly buffer LightShadowMatrices {
    mat4 matrices[];
} lightShadowData;
layout(set = 0, binding = 10) uniform sampler2DArray lightShadowMap;
// 平面反射结果：半分辨率 HDR，按屏幕 UV 采样。
layout(set = 0, binding = 11) uniform sampler2D planarReflectionMap;
