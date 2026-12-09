// 聚簇查表：16×9 屏幕分块 × 24 深度切片。
// 依赖 scene.glsl 中的 scene UBO 与 clusterCounts / clusterIndices。

// 由世界坐标定位所属簇，返回簇下标。
uint ClusterIndexAt(vec3 worldPos) {
    vec4 viewPos = scene.view * vec4(worldPos, 1.0);
    float viewZ = max(-viewPos.z, scene.clusterParams.x);
    float zNorm = log(viewZ / scene.clusterParams.x) /
                  log(scene.clusterParams.y / scene.clusterParams.x);
    uint sliceIndex = uint(clamp(zNorm, 0.0, 1.0) * 23.999);
    float halfHeight = viewZ * scene.clusterParams.z;
    float halfWidth = halfHeight * scene.clusterParams.w;
    float tileX = clamp(viewPos.x / max(halfWidth, 1e-5) * 0.5 + 0.5, 0.0, 0.9999);
    float tileY = clamp(viewPos.y / max(halfHeight, 1e-5) * 0.5 + 0.5, 0.0, 0.9999);
    uint clusterX = uint(tileX * 16.0);
    uint clusterY = uint(tileY * 9.0);
    return (sliceIndex * 9u + clusterY) * 16u + clusterX;
}
