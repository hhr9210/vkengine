#define GLM_ENABLE_EXPERIMENTAL

#include "renderer/Renderer.h"

#include "core/Log.h"
#include "renderer/gpu/GpuImageUtils.h"
#include "renderer/loader/ModelLoader.h"

#include <glm/gtc/packing.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/euler_angles.hpp>
#include <glm/gtx/matrix_decompose.hpp>

#include <stb_image.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace vke {
namespace {

// 把加载器使用的宽松顶点压缩成 GPU 侧 24 字节布局：
// 位置 float3 / 八面体法线 int16x2 / UV half2 / 颜色 RGBA8。
Renderer::GpuVertex PackVertex(const ModelVertex& vertex) {
    Renderer::GpuVertex packed;
    packed.position = vertex.position;

    glm::vec3 normal = vertex.normal;
    const float lengthSq = glm::dot(normal, normal);
    normal = lengthSq > 1e-12f ? normal * glm::inversesqrt(lengthSq)
                               : glm::vec3(0.0f, 0.0f, 1.0f);

    // 八面体编码：把单位法线投影到八面体表面，再折叠到 [-1,1]^2。
    normal /= (std::abs(normal.x) + std::abs(normal.y) + std::abs(normal.z));
    if (normal.z < 0.0f) {
        const float x = normal.x;
        const float y = normal.y;
        normal.x = (1.0f - std::abs(y)) * (x >= 0.0f ? 1.0f : -1.0f);
        normal.y = (1.0f - std::abs(x)) * (y >= 0.0f ? 1.0f : -1.0f);
    }

    packed.packedNormal = glm::packSnorm2x16(glm::vec2(normal.x, normal.y));
    packed.packedUV = glm::packHalf2x16(vertex.uv);
    packed.packedColor =
        glm::packUnorm4x8(glm::clamp(vertex.color, glm::vec4(0.0f), glm::vec4(1.0f)));
    return packed;
}

std::vector<Renderer::GpuVertex> PackVertices(const std::vector<ModelVertex>& vertices) {
    std::vector<Renderer::GpuVertex> packed(vertices.size());
    for (size_t i = 0; i < vertices.size(); ++i) {
        packed[i] = PackVertex(vertices[i]);
    }
    return packed;
}

// 顶点聚类 LOD 简化：把顶点量化到规则网格、合并同格顶点，再丢弃退化与重复三角形。
// 仅用于近似的 LOD 网格，保留材质索引，不保证接缝封闭。
bool SimplifyPrimitive(const MeshPrimitive& source, uint32_t targetVertexCount,
                       MeshPrimitive& out) {
    if (source.vertices.size() < 64 || source.indices.size() < 96 || targetVertexCount < 4) {
        return false;
    }

    glm::vec3 minBounds(std::numeric_limits<float>::max());
    glm::vec3 maxBounds(std::numeric_limits<float>::lowest());
    for (const ModelVertex& vertex : source.vertices) {
        minBounds = glm::min(minBounds, vertex.position);
        maxBounds = glm::max(maxBounds, vertex.position);
    }
    const glm::vec3 extent = maxBounds - minBounds;
    const float maxExtent = std::max({extent.x, extent.y, extent.z, 1.0e-4f});

    // 把位置量化到 grid^3 网格，返回格子线性索引（grid <= 128，索引 < 2^21）。
    auto cellIndex = [&](const glm::vec3& position, int grid) -> uint32_t {
        const int x = std::clamp(
            static_cast<int>((position.x - minBounds.x) / maxExtent * static_cast<float>(grid)), 0,
            grid - 1);
        const int y = std::clamp(
            static_cast<int>((position.y - minBounds.y) / maxExtent * static_cast<float>(grid)), 0,
            grid - 1);
        const int z = std::clamp(
            static_cast<int>((position.z - minBounds.z) / maxExtent * static_cast<float>(grid)), 0,
            grid - 1);
        return static_cast<uint32_t>((x * grid + y) * grid + z);
    };

    std::unordered_map<uint32_t, uint32_t> cells;
    auto occupiedCells = [&](int grid) {
        cells.clear();
        for (const ModelVertex& vertex : source.vertices) {
            cells.emplace(cellIndex(vertex.position, grid), 0);
        }
        return cells.size();
    };

    // 二分查找“占用格子数不超过目标顶点数”的最大网格分辨率。
    int low = 2;
    int high = 128;
    int bestGrid = 1;
    while (low <= high) {
        const int mid = (low + high) / 2;
        if (occupiedCells(mid) <= targetVertexCount) {
            bestGrid = mid;
            low = mid + 1;
        } else {
            high = mid - 1;
        }
    }
    if (bestGrid <= 1) {
        return false;
    }

    // 用最佳分辨率聚类，输出位置 / 法线 / UV / 颜色的平均值。
    cells.clear();
    out = MeshPrimitive{};
    out.materialIndex = source.materialIndex;
    std::vector<glm::vec3> positionSum;
    std::vector<glm::vec3> normalSum;
    std::vector<glm::vec2> uvSum;
    std::vector<glm::vec4> colorSum;
    std::vector<uint32_t> counts;
    std::vector<uint32_t> vertexRemap(source.vertices.size(), 0);

    for (size_t i = 0; i < source.vertices.size(); ++i) {
        const ModelVertex& vertex = source.vertices[i];
        const uint32_t cell = cellIndex(vertex.position, bestGrid);
        const auto [it, inserted] = cells.emplace(cell, static_cast<uint32_t>(positionSum.size()));
        if (inserted) {
            positionSum.push_back(glm::vec3(0.0f));
            normalSum.push_back(glm::vec3(0.0f));
            uvSum.push_back(glm::vec2(0.0f));
            colorSum.push_back(glm::vec4(0.0f));
            counts.push_back(0);
        }
        const uint32_t outputIndex = it->second;
        vertexRemap[i] = outputIndex;
        positionSum[outputIndex] += vertex.position;
        normalSum[outputIndex] += vertex.normal;
        uvSum[outputIndex] += vertex.uv;
        colorSum[outputIndex] += vertex.color;
        ++counts[outputIndex];
    }

    out.vertices.resize(positionSum.size());
    for (size_t i = 0; i < positionSum.size(); ++i) {
        const float inverse = 1.0f / static_cast<float>(std::max(counts[i], 1u));
        ModelVertex& vertex = out.vertices[i];
        vertex.position = positionSum[i] * inverse;
        const glm::vec3 normal = normalSum[i];
        const float lengthSq = glm::dot(normal, normal);
        vertex.normal = lengthSq > 1.0e-12f ? normal * glm::inversesqrt(lengthSq)
                                            : glm::vec3(0.0f, 0.0f, 1.0f);
        vertex.uv = uvSum[i] * inverse;
        vertex.color = colorSum[i] * inverse;
    }

    // 重映射索引，剔除退化三角形，并对重复三角形去重。
    std::unordered_set<uint64_t> triangles;
    for (size_t i = 0; i + 2 < source.indices.size(); i += 3) {
        const uint32_t a = vertexRemap[source.indices[i]];
        const uint32_t b = vertexRemap[source.indices[i + 1]];
        const uint32_t c = vertexRemap[source.indices[i + 2]];
        if (a == b || b == c || a == c) {
            continue;
        }
        uint32_t sorted[3] = {a, b, c};
        std::sort(sorted, sorted + 3);
        const uint64_t key = (static_cast<uint64_t>(sorted[0]) << 42) |
                             (static_cast<uint64_t>(sorted[1]) << 21) | sorted[2];
        if (!triangles.insert(key).second) {
            continue;
        }
        out.indices.push_back(a);
        out.indices.push_back(b);
        out.indices.push_back(c);
    }

    if (out.indices.size() < 3 || out.indices.size() >= source.indices.size() ||
        out.vertices.size() >= source.vertices.size()) {
        return false;
    }
    return true;
}

// 程序化基本几何体：立方体 / 球体 / 平面（单位尺寸，原点居中）。
MeshPrimitive BuildPrimitiveCube() {
    const glm::vec3 faces[6][4] = {
        {{0.5f, -0.5f, 0.5f}, {0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, -0.5f}, {0.5f, 0.5f, 0.5f}},
        {{-0.5f, -0.5f, -0.5f}, {-0.5f, -0.5f, 0.5f}, {-0.5f, 0.5f, 0.5f}, {-0.5f, 0.5f, -0.5f}},
        {{-0.5f, 0.5f, 0.5f}, {0.5f, 0.5f, 0.5f}, {0.5f, 0.5f, -0.5f}, {-0.5f, 0.5f, -0.5f}},
        {{-0.5f, -0.5f, -0.5f}, {0.5f, -0.5f, -0.5f}, {0.5f, -0.5f, 0.5f}, {-0.5f, -0.5f, 0.5f}},
        {{-0.5f, -0.5f, 0.5f}, {0.5f, -0.5f, 0.5f}, {0.5f, 0.5f, 0.5f}, {-0.5f, 0.5f, 0.5f}},
        {{0.5f, -0.5f, -0.5f}, {-0.5f, -0.5f, -0.5f}, {-0.5f, 0.5f, -0.5f}, {0.5f, 0.5f, -0.5f}},
    };
    const glm::vec3 normals[6] = {
        {1.0f, 0.0f, 0.0f}, {-1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f},
        {0.0f, -1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, -1.0f},
    };
    const glm::vec2 uvs[4] = {{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}};

    MeshPrimitive primitive;
    for (int face = 0; face < 6; ++face) {
        const uint32_t base = static_cast<uint32_t>(primitive.vertices.size());
        for (int corner = 0; corner < 4; ++corner) {
            ModelVertex vertex{};
            vertex.position = faces[face][corner];
            vertex.normal = normals[face];
            vertex.uv = uvs[corner];
            vertex.color = glm::vec4(1.0f);
            primitive.vertices.push_back(vertex);
        }
        primitive.indices.insert(primitive.indices.end(),
                                 {base, base + 1, base + 2, base, base + 2, base + 3});
    }
    return primitive;
}

MeshPrimitive BuildPrimitiveSphere() {
    constexpr int kSegments = 32;
    constexpr int kRings = 16;
    constexpr float kPi = 3.14159265358979323846f;

    MeshPrimitive primitive;
    for (int y = 0; y <= kRings; ++y) {
        const float v = static_cast<float>(y) / static_cast<float>(kRings);
        const float phi = v * kPi;
        for (int x = 0; x <= kSegments; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(kSegments);
            const float theta = u * 2.0f * kPi;
            const glm::vec3 normal(std::sin(phi) * std::cos(theta), std::cos(phi),
                                   std::sin(phi) * std::sin(theta));
            ModelVertex vertex{};
            vertex.position = normal * 0.5f;
            vertex.normal = normal;
            vertex.uv = glm::vec2(u, v);
            vertex.color = glm::vec4(1.0f);
            primitive.vertices.push_back(vertex);
        }
    }
    for (int y = 0; y < kRings; ++y) {
        for (int x = 0; x < kSegments; ++x) {
            const uint32_t row = static_cast<uint32_t>(kSegments + 1);
            const uint32_t a = static_cast<uint32_t>(y) * row + static_cast<uint32_t>(x);
            const uint32_t b = a + 1;
            const uint32_t c = a + row;
            const uint32_t d = c + 1;
            primitive.indices.insert(primitive.indices.end(), {a, b, d, a, d, c});
        }
    }
    return primitive;
}

MeshPrimitive BuildPrimitivePlane() {
    MeshPrimitive primitive;
    const glm::vec3 positions[4] = {
        {-0.5f, 0.0f, -0.5f}, {0.5f, 0.0f, -0.5f}, {0.5f, 0.0f, 0.5f}, {-0.5f, 0.0f, 0.5f}};
    const glm::vec2 uvs[4] = {{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}};
    for (int corner = 0; corner < 4; ++corner) {
        ModelVertex vertex{};
        vertex.position = positions[corner];
        vertex.normal = glm::vec3(0.0f, 1.0f, 0.0f);
        vertex.uv = uvs[corner];
        vertex.color = glm::vec4(1.0f);
        primitive.vertices.push_back(vertex);
    }
    primitive.indices = {0, 2, 1, 0, 3, 2};
    return primitive;
}

} // namespace

// 模型数据上传、材质与逐帧缓冲的构建 / 销毁。

bool Renderer::UploadMeshPrimitive(const MeshPrimitive& primitive, GpuMesh& outMesh) {
    if (primitive.vertices.empty() || primitive.indices.empty()) {
        return false;
    }
    const std::vector<GpuVertex> packedVertices = PackVertices(primitive.vertices);
    if (!UploadBuffer(packedVertices.data(), packedVertices.size() * sizeof(GpuVertex),
                      MeshBufferUsage(VK_BUFFER_USAGE_VERTEX_BUFFER_BIT), outMesh.vertexBuffer) ||
        !UploadBuffer(primitive.indices.data(), primitive.indices.size() * sizeof(uint32_t),
                      MeshBufferUsage(VK_BUFFER_USAGE_INDEX_BUFFER_BIT), outMesh.indexBuffer)) {
        return false;
    }
    outMesh.vertexCount = static_cast<uint32_t>(primitive.vertices.size());
    outMesh.indexCount = static_cast<uint32_t>(primitive.indices.size());

    // 本地空间包围体，用于视锥 / 遮挡剔除与屏幕尺寸估算。
    glm::vec3 minBounds(std::numeric_limits<float>::max());
    glm::vec3 maxBounds(std::numeric_limits<float>::lowest());
    for (const ModelVertex& vertex : primitive.vertices) {
        minBounds = glm::min(minBounds, vertex.position);
        maxBounds = glm::max(maxBounds, vertex.position);
    }
    outMesh.boundsCenter = (minBounds + maxBounds) * 0.5f;
    outMesh.boundsMin = minBounds;
    outMesh.boundsMax = maxBounds;
    float radius = 0.0f;
    for (const ModelVertex& vertex : primitive.vertices) {
        radius = std::max(radius, glm::length(vertex.position - outMesh.boundsCenter));
    }
    outMesh.boundsRadius = radius;
    return true;
}

void Renderer::GenerateMeshLods(const MeshPrimitive& primitive, uint32_t baseMeshIndex) {
    if (baseMeshIndex >= m_meshLods.size()) {
        m_meshLods.resize(baseMeshIndex + 1,
                          std::array<uint32_t, 3>{baseMeshIndex, baseMeshIndex, baseMeshIndex});
    }
    m_meshLods[baseMeshIndex] = {baseMeshIndex, baseMeshIndex, baseMeshIndex};

    // 过小的网格不做简化，收益有限且容易失真。
    if (primitive.vertices.size() < 200 || primitive.indices.size() < 300) {
        return;
    }

    MeshPrimitive lod1;
    if (!SimplifyPrimitive(primitive, static_cast<uint32_t>(primitive.vertices.size() / 2), lod1)) {
        return;
    }
    GpuMesh lod1Mesh;
    if (!UploadMeshPrimitive(lod1, lod1Mesh)) {
        return;
    }
    m_meshLods[baseMeshIndex][1] = static_cast<uint32_t>(m_meshes.size());
    m_meshes.push_back(std::move(lod1Mesh));

    MeshPrimitive lod2;
    if (!SimplifyPrimitive(primitive, static_cast<uint32_t>(primitive.vertices.size() / 5), lod2)) {
        return;
    }
    GpuMesh lod2Mesh;
    if (!UploadMeshPrimitive(lod2, lod2Mesh)) {
        return;
    }
    m_meshLods[baseMeshIndex][2] = static_cast<uint32_t>(m_meshes.size());
    m_meshes.push_back(std::move(lod2Mesh));
}

int Renderer::AddPrimitiveObject(int type) {
    if (type < 0 || type > 2 || m_materials.empty()) {
        return -1;
    }

    // 每种基本几何体只上传一次，后续对象复用网格。
    uint32_t& cachedMesh = m_primitiveMeshCache[static_cast<size_t>(type)];
    if (cachedMesh == kInvalidMesh) {
        MeshPrimitive primitive;
        if (type == 0) {
            primitive = BuildPrimitiveCube();
        } else if (type == 1) {
            primitive = BuildPrimitiveSphere();
        } else {
            primitive = BuildPrimitivePlane();
        }
        GpuMesh mesh;
        if (!UploadMeshPrimitive(primitive, mesh)) {
            return -1;
        }
        cachedMesh = static_cast<uint32_t>(m_meshes.size());
        m_meshes.push_back(std::move(mesh));
        GenerateMeshLods(primitive, cachedMesh);
        m_blasDirty = true;
    }

    SceneObjectDesc object;
    const char* names[3] = {"立方体", "球体", "平面"};
    object.name = names[type];
    // 同名节点追加序号，便于在层级里区分。
    uint32_t ordinal = 1;
    for (const SceneObjectDesc& existing : m_drawInstances) {
        if (existing.name == object.name) {
            ++ordinal;
        }
    }
    if (ordinal > 1) {
        object.name += " " + std::to_string(ordinal);
    }
    object.meshIndex = cachedMesh;
    object.materialIndex = 0;
    m_drawInstances.push_back(std::move(object));
    m_asDirty = true;
    return static_cast<int>(m_drawInstances.size() - 1);
}

bool Renderer::ApplyModel(ModelData& model) {
    m_meshes.resize(model.primitives.size());
    for (size_t i = 0; i < model.primitives.size(); ++i) {
        if (!UploadMeshPrimitive(model.primitives[i], m_meshes[i])) {
            return false;
        }
    }

    // 为每个基础网格生成两级简化 LOD（追加到 m_meshes 末尾）。
    m_meshLods.assign(model.primitives.size(), std::array<uint32_t, 3>{});
    for (size_t i = 0; i < model.primitives.size(); ++i) {
        GenerateMeshLods(model.primitives[i], static_cast<uint32_t>(i));
    }

    m_drawInstances.reserve(model.instances.size());
    for (size_t i = 0; i < model.instances.size(); ++i) {
        const MeshInstance& instance = model.instances[i];
        if (instance.primitiveIndex >= model.primitives.size()) {
            continue;
        }
        SceneObjectDesc object;
        object.name = instance.name.empty() ? "Object " + std::to_string(i + 1) : instance.name;
        object.meshIndex = instance.primitiveIndex;
        object.materialIndex = model.primitives[instance.primitiveIndex].materialIndex;
        object.decal = instance.decal;

        // 把实例矩阵分解为 TRS，便于编辑器直接编辑。
        glm::vec3 scale(1.0f);
        glm::quat orientation(1.0f, 0.0f, 0.0f, 0.0f);
        glm::vec3 translation(0.0f);
        glm::vec3 skew(0.0f);
        glm::vec4 perspective(0.0f);
        if (glm::decompose(instance.transform, scale, orientation, translation, skew, perspective)) {
            object.transform.position = translation;
            object.transform.scale = scale;
            object.transform.rotation = EulerDegreesYXZ(orientation);
        }
        m_drawInstances.push_back(std::move(object));
    }

    // 默认场景附带一台主摄像机，层级里和普通对象并列显示。
    if (MainCameraIndex() < 0) {
        const int cameraIndex = AddEmptySceneObject("主摄像机", 2);
        if (SceneObjectDesc* cameraObject = SceneObjectAt(static_cast<size_t>(cameraIndex))) {
            cameraObject->transform.position = glm::vec3(0.0f, 2.5f, 9.0f);
            // 朝 -Z 并略微俯视（对象欧拉角：pitch / yaw / roll）。
            cameraObject->transform.rotation = glm::vec3(-10.0f, 0.0f, 0.0f);
        }
        SetMainCamera(cameraIndex);
    }

    const size_t lodMeshCount = m_meshes.size() - model.primitives.size();
    VKE_LOG("场景扩展完成: %zu 网格（LOD 追加 %zu）/ %zu 材质 / %zu 实例", m_meshes.size(),
            lodMeshCount, model.materials.size(), m_drawInstances.size());

    // 保留 CPU 材质数据用于 GPU 上传。
    m_meshes.shrink_to_fit();
    m_pendingMaterials = std::move(model.materials);
    m_asDirty = true;
    m_blasDirty = true;
    return true;
}

bool Renderer::LoadModel() {
    ModelData model;
    const std::filesystem::path modelPath = m_assetDir / "models" / "BoxTextured.glb";
    // 默认模型同样登记为资产，场景保存时可直接引用其 GUID。
    const AssetGuid guid = m_assets.Ensure(modelPath);
    const AssetRecord* record = m_assets.Record(guid);
    const bool loaded =
        record != nullptr && LoadModelDataFromFile(modelPath, guid, record->revision, model);
    if (loaded) {
        AppendDemoScene(model);
        m_loadedModelPath = modelPath;
    } else {
        VKE_LOG("回退到内置场景");
        BuildDefaultScene(model);
        m_loadedModelPath.clear();
    }
    return ApplyModel(model);
}

bool Renderer::LoadModelDataFromFile(const std::filesystem::path& path, AssetGuid guid,
                                     const AssetRevision& revision, ModelData& out) {
    // 优先命中导入缓存，否则解析源文件并写回缓存。此函数不触碰 Vulkan 状态。
    bool loaded = guid != kInvalidAssetGuid && m_importCache.LoadModel(guid, revision, out);
    if (loaded) {
        VKE_LOG("导入缓存命中（模型）: %s", path.filename().string().c_str());
    }
    if (!loaded) {
        loaded = LoadModelFile(path, out);
        if (loaded && !out.primitives.empty() && guid != kInvalidAssetGuid) {
            m_importCache.SaveModel(guid, revision, out);
            VKE_LOG("导入缓存已生成（模型）: %s", path.filename().string().c_str());
        }
    }
    return loaded && !out.primitives.empty();
}

bool Renderer::ApplyLoadedModel(const std::filesystem::path& path, ModelData&& model) {
    // 只能在渲染线程调用：重建网格/材质并替换当前场景。
    vk::vkDeviceWaitIdle(m_context.Device());
    DestroyMaterials();
    DestroyMeshes();
    if (!ApplyModel(model)) {
        return false;
    }
    if (!CreateMaterialResources()) {
        return false;
    }
    m_loadedModelPath = path;
    m_assets.Ensure(path);
    VKE_LOG("已加载模型到场景: %s", path.generic_string().c_str());
    return true;
}

bool Renderer::LoadModelFromFile(const std::filesystem::path& path) {
    const AssetGuid guid = m_assets.Ensure(path);
    const AssetRecord* record = m_assets.Record(guid);
    ModelData model;
    const bool loaded =
        record != nullptr && LoadModelDataFromFile(path, guid, record->revision, model);
    if (!loaded) {
        VKE_ERROR("模型加载失败: %s", path.generic_string().c_str());
        return false;
    }
    return ApplyLoadedModel(path, std::move(model));
}

bool Renderer::AppendModelFromFile(const std::filesystem::path& path) {
    ModelData model;
    if (!LoadModelFile(path, model) || model.primitives.empty()) {
        VKE_ERROR("追加模型失败: %s", path.generic_string().c_str());
        return false;
    }

    vk::vkDeviceWaitIdle(m_context.Device());

    // 追加网格：与 ApplyModel 相同的上传与包围球计算。
    const uint32_t meshBase = static_cast<uint32_t>(m_meshes.size());
    for (const MeshPrimitive& primitive : model.primitives) {
        GpuMesh mesh;
        if (!UploadMeshPrimitive(primitive, mesh)) {
            return false;
        }
        m_meshes.push_back(std::move(mesh));
    }

    // 为新追加的基础网格生成 LOD（追加到列表末尾，不影响既有索引）。
    m_meshLods.resize(meshBase + model.primitives.size(), std::array<uint32_t, 3>{});
    for (size_t i = 0; i < model.primitives.size(); ++i) {
        const uint32_t base = meshBase + static_cast<uint32_t>(i);
        m_meshLods[base] = {base, base, base};
        GenerateMeshLods(model.primitives[i], base);
    }

    // 追加材质：CreateMaterialResources 从当前材质列表末尾开始。
    const uint32_t materialBase = static_cast<uint32_t>(m_materials.size());
    const size_t materialCount = model.materials.size();
    m_pendingMaterials = std::move(model.materials);
    if (!CreateMaterialResources()) {
        m_pendingMaterials.clear();
        return false;
    }

    for (size_t i = 0; i < model.instances.size(); ++i) {
        const MeshInstance& instance = model.instances[i];
        if (instance.primitiveIndex >= model.primitives.size()) {
            continue;
        }
        SceneObjectDesc object;
        object.name = instance.name.empty() ? "Object " + std::to_string(m_drawInstances.size() + 1)
                                            : instance.name;
        object.meshIndex = meshBase + instance.primitiveIndex;
        object.materialIndex =
            materialBase + model.primitives[instance.primitiveIndex].materialIndex;
        object.decal = instance.decal;

        glm::vec3 scale(1.0f);
        glm::quat orientation(1.0f, 0.0f, 0.0f, 0.0f);
        glm::vec3 translation(0.0f);
        glm::vec3 skew(0.0f);
        glm::vec4 perspective(0.0f);
        if (glm::decompose(instance.transform, scale, orientation, translation, skew, perspective)) {
            object.transform.position = translation;
            object.transform.scale = scale;
            object.transform.rotation = EulerDegreesYXZ(orientation);
        }
        m_drawInstances.push_back(std::move(object));
    }

    VKE_LOG("已追加模型: %s（%zu 网格 / %zu 材质 / %zu 实例）", path.generic_string().c_str(),
            model.primitives.size(), materialCount, model.instances.size());
    m_asDirty = true;
    m_blasDirty = true;
    return true;
}

bool Renderer::SetMaterialTexture(size_t materialIndex, int slot,
                                  const std::filesystem::path& path) {    if (materialIndex >= m_materials.size() || slot < 0 || slot > 2) {
        return false;
    }

    int width = 0;
    int height = 0;
    int channels = 0;
    const std::string filePath = path.string();
    // 纹理解码结果按 GUID + 版本缓存，命中时跳过 stbi 解码。
    const AssetGuid guid = m_assets.Ensure(path);
    const AssetRecord* record = m_assets.Record(guid);
    TextureData data;
    const bool fromCache =
        record != nullptr && m_importCache.LoadTexture(guid, record->revision, data);
    if (!fromCache) {
        stbi_uc* pixels = stbi_load(filePath.c_str(), &width, &height, &channels, 4);
        if (pixels == nullptr || width <= 0 || height <= 0) {
            if (pixels != nullptr) {
                stbi_image_free(pixels);
            }
            VKE_ERROR("材质贴图加载失败: %s", filePath.c_str());
            return false;
        }
        data.width = static_cast<uint32_t>(width);
        data.height = static_cast<uint32_t>(height);
        data.rgba.assign(pixels, pixels + static_cast<size_t>(width) * height * 4);
        stbi_image_free(pixels);
        if (record != nullptr) {
            m_importCache.SaveTexture(guid, record->revision, data);
        }
    }

    vk::vkDeviceWaitIdle(m_context.Device());

    GpuTexture texture{};
    // 只有基础色贴图需要 sRGB，MR 与法线保持线性。
    if (!CreateTexture(data, slot == 0, texture)) {
        return false;
    }

    GpuMaterial& material = m_materials[materialIndex];
    GpuTexture* target = slot == 0   ? &material.baseColor
                         : slot == 1 ? &material.metallicRoughness
                                     : &material.normal;
    VkDevice device = m_context.Device();
    gpu::DestroyGpuTexture(device, *target);
    *target = texture;
    material.texturePaths[slot] = filePath;
    // 登记资产 GUID 并立即持久化，保证场景引用与数据库一致。
    material.textureGuids[slot] = guid;
    m_assets.Save();

    VkDescriptorImageInfo imageInfo{};
    imageInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    imageInfo.imageView = target->view;
    imageInfo.sampler = m_textureSampler;

    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = m_bindlessMaterialSet;
    write.dstBinding = 0;
    write.dstArrayElement =
        static_cast<uint32_t>(materialIndex * kMaterialTextureCount + slot);
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = &imageInfo;
    vk::vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    return true;
}

std::string Renderer::MaterialTexturePath(size_t materialIndex, int slot) const {
    if (materialIndex >= m_materials.size() || slot < 0 ||
        slot >= static_cast<int>(kMaterialTextureCount)) {
        return std::string();
    }
    return m_materials[materialIndex].texturePaths[slot];
}

AssetGuid Renderer::MaterialTextureGuid(size_t materialIndex, int slot) const {
    if (materialIndex >= m_materials.size() || slot < 0 ||
        slot >= static_cast<int>(kMaterialTextureCount)) {
        return kInvalidAssetGuid;
    }
    return m_materials[materialIndex].textureGuids[slot];
}

std::string Renderer::MaterialName(size_t index) const {
    if (index >= m_materials.size()) {
        return std::string();
    }

    // 自动生成的英文名（Material 0 / Material__25 / material_1 / 纯数字）没有信息量，
    // 视为空名并按材质参数派生中文名，方便在编辑器里辨认。
    auto isAutoName = [](const std::string& raw) {
        std::string name = raw;
        std::transform(name.begin(), name.end(), name.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (name.empty()) {
            return true;
        }
        if (name.rfind("material", 0) == 0) {
            if (name.size() == 8) {
                return true;
            }
            const char separator = name[8];
            if (separator != ' ' && separator != '_' && separator != '.' && separator != '-') {
                return false;
            }
            for (size_t i = 9; i < name.size(); ++i) {
                const char c = name[i];
                if (!std::isdigit(static_cast<unsigned char>(c)) && c != '_' && c != ' ') {
                    return false;
                }
            }
            return true;
        }
        return std::all_of(name.begin(), name.end(), [](char c) {
            return std::isdigit(static_cast<unsigned char>(c)) || c == '_';
        });
    };

    auto baseNameOf = [&](size_t i) -> std::string {
        const GpuMaterial& material = m_materials[i];
        if (!isAutoName(material.name)) {
            return material.name;
        }
        const MaterialDesc& params = material.params;
        if (params.anisotropy > 0.2f) {
            return "拉丝金属";
        }
        switch (params.shadingModel) {
        case 1:
            return "清漆材质";
        case 2:
            return "布料材质";
        case 3:
            return "皮肤材质";
        case 4:
            return "卡通材质";
        default:
            break;
        }
        if (params.alphaMode == 2) {
            return "透明材质";
        }
        if (params.alphaMode == 1) {
            return "镂空材质";
        }
        if (params.emissiveFactor.x + params.emissiveFactor.y + params.emissiveFactor.z > 0.5f) {
            return "自发光材质";
        }
        if (params.metallic > 0.8f && params.roughness < 0.4f) {
            return "金属材质";
        }
        if (params.metallic < 0.1f && params.roughness > 0.8f) {
            return "粗糙材质";
        }
        return "基础材质";
    };

    const std::string base = baseNameOf(index);
    // 多个材质派生到同一名称时追加序号，保证下拉列表可区分。
    uint32_t ordinal = 1;
    for (size_t i = 0; i < index; ++i) {
        if (baseNameOf(i) == base) {
            ++ordinal;
        }
    }
    return ordinal > 1 ? base + " " + std::to_string(ordinal) : base;
}

void Renderer::SetMaterialName(size_t index, const std::string& name) {
    if (index < m_materials.size()) {
        m_materials[index].name = name;
    }
}

void Renderer::UpdateMaterialUniform(size_t index) {
    if (index >= m_materials.size() || m_bindlessMaterialMapped == nullptr) {
        return;
    }
    const MaterialDesc& params = m_materials[index].params;
    MaterialUniform uniform{};
    uniform.baseColorFactor = params.baseColorFactor;
    uniform.params = glm::vec4(params.metallic, params.roughness, params.normalScale, 0.0f);
    uniform.emissiveFactor = glm::vec4(params.emissiveFactor, 0.0f);
    uniform.materialExtra = glm::vec4(static_cast<float>(params.alphaMode), params.alphaCutoff,
                                      params.doubleSided ? 1.0f : 0.0f,
                                      static_cast<float>(params.shadingModel));
    uniform.specialParams =
        glm::vec4(params.clearcoatRoughness, params.anisotropy,
                  glm::radians(params.anisotropyAngle), params.sheenStrength);
    uniform.sheenColor = glm::vec4(params.sheenColor, params.sssStrength);
    uniform.outlineParams = glm::vec4(params.outlineThickness, 0.0f, 0.0f, 0.0f);
    uniform.outlineColor = glm::vec4(params.outlineColor, 0.0f);
    uniform.heightParams = glm::vec4(params.heightScale, params.planarReflection ? 1.0f : 0.0f, 0.0f,
                                     0.0f);

    std::memcpy(static_cast<uint8_t*>(m_bindlessMaterialMapped) + index * sizeof(MaterialUniform),
                &uniform, sizeof(uniform));
}

// Bindless 材质描述符：一张全局贴图数组 + 一份材质存储缓冲，所有绘制共享，
// 每个绘制只需推入材质下标，不再逐材质绑定描述符集。
bool Renderer::CreateBindlessMaterialResources() {
    // 1x1 白色贴图：未使用的贴图槽全部指向它，避免采样到未写入的描述符。
    TextureData white{};
    white.width = 1;
    white.height = 1;
    white.rgba.assign({255, 255, 255, 255});
    if (!CreateTexture(white, false, m_bindlessWhiteTexture)) {
        return false;
    }

    if (!CreateBuffer(sizeof(MaterialUniform) * kMaxBindlessMaterials,
                      VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                      m_bindlessMaterialBuffer)) {
        return false;
    }
    if (vk::vkMapMemory(m_context.Device(), m_bindlessMaterialBuffer.memory, 0,
                        sizeof(MaterialUniform) * kMaxBindlessMaterials, 0,
                        &m_bindlessMaterialMapped) != VK_SUCCESS) {
        return false;
    }
    std::memset(m_bindlessMaterialMapped, 0, sizeof(MaterialUniform) * kMaxBindlessMaterials);

    VkDescriptorPoolSize poolSizes[2]{};
    poolSizes[0].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    poolSizes[0].descriptorCount = kMaterialTextureSlots;
    poolSizes[1].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    poolSizes[1].descriptorCount = 1;

    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = 1;
    poolInfo.poolSizeCount = 2;
    poolInfo.pPoolSizes = poolSizes;
    VKE_VK_CHECK(
        vk::vkCreateDescriptorPool(m_context.Device(), &poolInfo, nullptr, &m_bindlessPool));

    VkDescriptorSetAllocateInfo allocateInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocateInfo.descriptorPool = m_bindlessPool;
    allocateInfo.descriptorSetCount = 1;
    allocateInfo.pSetLayouts = &m_materialSetLayout;
    VKE_VK_CHECK(vk::vkAllocateDescriptorSets(m_context.Device(), &allocateInfo,
                                              &m_bindlessMaterialSet));

    // 全部贴图槽先填白，之后新增材质时按 3 个一组覆盖。
    std::vector<VkDescriptorImageInfo> whiteInfos(kMaterialTextureSlots);
    for (VkDescriptorImageInfo& info : whiteInfos) {
        info.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        info.imageView = m_bindlessWhiteTexture.view;
        info.sampler = m_textureSampler;
    }

    VkDescriptorBufferInfo bufferInfo{};
    bufferInfo.buffer = m_bindlessMaterialBuffer.buffer;
    bufferInfo.range = VK_WHOLE_SIZE;

    VkWriteDescriptorSet writes[2]{};
    writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[0].dstSet = m_bindlessMaterialSet;
    writes[0].dstBinding = 0;
    writes[0].descriptorCount = kMaterialTextureSlots;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[0].pImageInfo = whiteInfos.data();
    writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[1].dstSet = m_bindlessMaterialSet;
    writes[1].dstBinding = 1;
    writes[1].descriptorCount = 1;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    writes[1].pBufferInfo = &bufferInfo;
    vk::vkUpdateDescriptorSets(m_context.Device(), 2, writes, 0, nullptr);
    return true;
}

void Renderer::DestroyBindlessMaterialResources() {
    VkDevice device = m_context.Device();
    if (device == VK_NULL_HANDLE) {
        return;
    }
    if (m_bindlessMaterialMapped != nullptr) {
        vk::vkUnmapMemory(device, m_bindlessMaterialBuffer.memory);
        m_bindlessMaterialMapped = nullptr;
    }
    gpu::DestroyGpuBuffer(device, m_bindlessMaterialBuffer);
    gpu::DestroyGpuTexture(device, m_bindlessWhiteTexture);

    if (m_bindlessPool != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorPool(device, m_bindlessPool, nullptr);
        m_bindlessPool = VK_NULL_HANDLE;
        m_bindlessMaterialSet = VK_NULL_HANDLE;
    }
}

bool Renderer::CreateMaterialResources() {
    if (m_pendingMaterials.empty()) {
        VKE_ERROR("模型没有材质");
        return false;
    }

    // 追加模型时材质列表非空，新批次从当前末尾开始。
    const size_t materialBase = m_materials.size();
    // 全量重建材质时重置虚拟纹理源选择。
    if (materialBase == 0) {
        m_vt.bestArea = 0;
        m_vt.valid = false;
        m_vt.materialIndex = 0;
    }
    if (materialBase + m_pendingMaterials.size() > kMaxBindlessMaterials) {
        VKE_ERROR("材质数量超过 Bindless 上限（%u）", kMaxBindlessMaterials);
        return false;
    }
    m_materials.resize(materialBase + m_pendingMaterials.size());

    // 本批材质的全部贴图合并成一次命令提交（每个材质 3 张）。
    std::vector<TextureUploadRequest> textureRequests;
    textureRequests.reserve(m_pendingMaterials.size() * kMaterialTextureCount);
    for (const MaterialData& source : m_pendingMaterials) {
        textureRequests.push_back({&source.baseColorTexture, true});
        textureRequests.push_back({&source.metallicRoughnessTexture, false});
        textureRequests.push_back({&source.normalTexture, false});
    }
    std::vector<GpuTexture> uploadedTextures;
    if (!CreateTexturesBatch(textureRequests, uploadedTextures)) {
        return false;
    }

    size_t textureCursor = 0;
    for (size_t i = 0; i < m_pendingMaterials.size(); ++i) {
        const MaterialData& source = m_pendingMaterials[i];
        GpuMaterial& material = m_materials[materialBase + i];
        material.name = source.name;
        material.alphaMode = source.alphaMode;
        material.doubleSided = source.doubleSided;

        material.baseColor = uploadedTextures[textureCursor++];
        material.metallicRoughness = uploadedTextures[textureCursor++];
        material.normal = uploadedTextures[textureCursor++];

        // 选择面积最大的基础色贴图作为虚拟纹理源（最大 4096²，按 128px 分页）。
        if (source.baseColorTexture.Valid() && source.baseColorTexture.width >= 64 &&
            source.baseColorTexture.height >= 64 && source.baseColorTexture.width <= 4096 &&
            source.baseColorTexture.height <= 4096) {
            const uint64_t area = static_cast<uint64_t>(source.baseColorTexture.width) *
                                  source.baseColorTexture.height;
            if (area > m_vt.bestArea) {
                m_vt.bestArea = area;
                m_vt.valid = true;
                m_vt.materialIndex = static_cast<uint32_t>(materialBase + i);
                m_vt.sourceWidth = source.baseColorTexture.width;
                m_vt.sourceHeight = source.baseColorTexture.height;
                m_vt.tilesX = (m_vt.sourceWidth + kVirtualTileSize - 1) / kVirtualTileSize;
                m_vt.tilesY = (m_vt.sourceHeight + kVirtualTileSize - 1) / kVirtualTileSize;
                m_vt.sourceRgba = source.baseColorTexture.rgba;
                m_vt.dirty = true;
            }
        }

        // MaterialData 继承自 MaterialDesc，公共参数直接切片赋值，避免逐字段复制。
        material.params = source;

        MaterialUniform uniform{};
        uniform.baseColorFactor = material.params.baseColorFactor;
        uniform.params = glm::vec4(material.params.metallic, material.params.roughness, 1.0f, 0.0f);
        uniform.emissiveFactor = glm::vec4(material.params.emissiveFactor, 0.0f);
        uniform.materialExtra = glm::vec4(static_cast<float>(material.params.alphaMode),
                                          material.params.alphaCutoff,
                                          material.params.doubleSided ? 1.0f : 0.0f,
                                          static_cast<float>(material.params.shadingModel));
        uniform.specialParams =
            glm::vec4(material.params.clearcoatRoughness, material.params.anisotropy,
                      glm::radians(material.params.anisotropyAngle), material.params.sheenStrength);
        uniform.sheenColor = glm::vec4(material.params.sheenColor, material.params.sssStrength);
        uniform.outlineParams =
            glm::vec4(material.params.outlineThickness, 0.0f, 0.0f, 0.0f);
        uniform.outlineColor = glm::vec4(material.params.outlineColor, 0.0f);
        // y 为平面反射开关（1 表示该表面采样地面镜面反射）。
        uniform.heightParams = glm::vec4(material.params.heightScale,
                                         material.params.planarReflection ? 1.0f : 0.0f, 0.0f,
                                         0.0f);
        // 材质参数写入全局 Bindless 存储缓冲，索引即材质下标。
        if (m_bindlessMaterialMapped == nullptr) {
            VKE_ERROR("Bindless 材质缓冲未初始化");
            return false;
        }
        std::memcpy(static_cast<uint8_t*>(m_bindlessMaterialMapped) +
                        (materialBase + i) * sizeof(MaterialUniform),
                    &uniform, sizeof(uniform));

        // 每个材质占 3 个连续贴图槽：基础色 / 金属粗糙度 / 法线。
        VkDescriptorImageInfo imageInfos[3]{};
        imageInfos[0].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        imageInfos[0].imageView = material.baseColor.view;
        imageInfos[0].sampler = m_textureSampler;
        imageInfos[1].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        imageInfos[1].imageView = material.metallicRoughness.view;
        imageInfos[1].sampler = m_textureSampler;
        imageInfos[2].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        imageInfos[2].imageView = material.normal.view;
        imageInfos[2].sampler = m_textureSampler;

        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = m_bindlessMaterialSet;
        write.dstBinding = 0;
        write.dstArrayElement = static_cast<uint32_t>((materialBase + i) * 3);
        write.descriptorCount = 3;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo = imageInfos;
        vk::vkUpdateDescriptorSets(m_context.Device(), 1, &write, 0, nullptr);
    }

    // 输出材质名，便于确认导入模型与演示场景的材质命名结果。
    {
        std::string summary;
        const size_t shown = std::min<size_t>(m_pendingMaterials.size(), 12);
        for (size_t i = 0; i < shown; ++i) {
            if (!summary.empty()) {
                summary += "、";
            }
            summary += MaterialName(materialBase + i);
        }
        VKE_LOG("材质列表: %s%s", summary.c_str(),
                m_pendingMaterials.size() > shown ? "…" : "");
    }

    m_pendingMaterials.clear();
    return true;
}

bool Renderer::CreateSceneUniformBuffers() {
    m_sceneUniformBuffers.resize(kMaxFramesInFlight);
    m_sceneUniformMapped.assign(kMaxFramesInFlight, nullptr);

    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        if (!CreateBuffer(sizeof(SceneUniform), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          m_sceneUniformBuffers[i])) {
            return false;
        }
        if (vk::vkMapMemory(m_context.Device(), m_sceneUniformBuffers[i].memory, 0, sizeof(SceneUniform), 0,
                            &m_sceneUniformMapped[i]) != VK_SUCCESS) {
            return false;
        }
    }

    // 平面反射镜像相机 UBO：每帧由主场景 UBO 复制并替换镜像视图投影。
    m_reflectionUniformBuffers.assign(kMaxFramesInFlight, GpuBuffer{});
    m_reflectionUniformMapped.assign(kMaxFramesInFlight, nullptr);
    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        if (!CreateBuffer(sizeof(SceneUniform), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          m_reflectionUniformBuffers[i])) {
            return false;
        }
        if (vk::vkMapMemory(m_context.Device(), m_reflectionUniformBuffers[i].memory, 0,
                            sizeof(SceneUniform), 0, &m_reflectionUniformMapped[i]) != VK_SUCCESS) {
            return false;
        }
    }

    // 每帧实例矩阵缓冲，供实例化绘制使用。
    // 前 kMaxInstances 条留给 CPU 路径（透明实例），后 kMaxInstances 条供 GPU 剔除压缩写回，
    // 两者共用同一个顶点着色器绑定点。
    const VkDeviceSize instanceBufferSize = sizeof(glm::mat4) * kMaxInstances * 2;
    m_instanceBuffers.assign(kMaxFramesInFlight, GpuBuffer{});
    m_instanceMapped.assign(kMaxFramesInFlight, nullptr);
    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        if (!CreateBuffer(instanceBufferSize, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          m_instanceBuffers[i])) {
            return false;
        }
        if (vk::vkMapMemory(m_context.Device(), m_instanceBuffers[i].memory, 0, instanceBufferSize, 0,
                            &m_instanceMapped[i]) != VK_SUCCESS) {
            return false;
        }
    }

    // 阴影实例矩阵缓冲：级联区域 + 聚光/点光阴影区域。
    const VkDeviceSize shadowInstanceSize =
        sizeof(glm::mat4) *
        (kCascadeCount * kMaxInstances + kMaxLightShadowLayers * kMaxLightShadowInstances);
    m_shadowPass.res.shadowInstanceBuffers.assign(kMaxFramesInFlight, GpuBuffer{});
    m_shadowPass.res.shadowInstanceMapped.assign(kMaxFramesInFlight, nullptr);
    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        if (!CreateBuffer(shadowInstanceSize, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          m_shadowPass.res.shadowInstanceBuffers[i])) {
            return false;
        }
        if (vk::vkMapMemory(m_context.Device(), m_shadowPass.res.shadowInstanceBuffers[i].memory, 0, shadowInstanceSize,
                            0, &m_shadowPass.res.shadowInstanceMapped[i]) != VK_SUCCESS) {
            return false;
        }
    }

    // 聚光/点光阴影矩阵（每帧槽一份，片段/顶点着色器共用）。
    const VkDeviceSize lightShadowMatrixSize = sizeof(glm::mat4) * kMaxLightShadowMatrices;
    m_shadowPass.res.lightShadowMatrixBuffers.assign(kMaxFramesInFlight, GpuBuffer{});
    m_shadowPass.res.lightShadowMatrixMapped.assign(kMaxFramesInFlight, nullptr);
    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        if (!CreateBuffer(lightShadowMatrixSize, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          m_shadowPass.res.lightShadowMatrixBuffers[i])) {
            return false;
        }
        if (vk::vkMapMemory(m_context.Device(), m_shadowPass.res.lightShadowMatrixBuffers[i].memory, 0,
                            lightShadowMatrixSize, 0, &m_shadowPass.res.lightShadowMatrixMapped[i]) != VK_SUCCESS) {
            return false;
        }
        auto* matrices = static_cast<glm::mat4*>(m_shadowPass.res.lightShadowMatrixMapped[i]);
        for (uint32_t m = 0; m < kMaxLightShadowMatrices; ++m) {
            matrices[m] = glm::mat4(1.0f);
        }
    }

    // Clustered 光源与簇数据（每帧槽一份，CPU 每帧写入）。
    const VkDeviceSize lightSize = sizeof(GpuLight) * kMaxLights;
    const VkDeviceSize clusterCountSize = sizeof(uint32_t) * kClusterCount;
    const VkDeviceSize clusterIndexSize =
        sizeof(uint32_t) * kClusterCount * kMaxLightsPerCluster;
    m_lightBuffers.assign(kMaxFramesInFlight, GpuBuffer{});
    m_lightMapped.assign(kMaxFramesInFlight, nullptr);
    m_clusterCountBuffers.assign(kMaxFramesInFlight, GpuBuffer{});
    m_clusterCountMapped.assign(kMaxFramesInFlight, nullptr);
    m_clusterIndexBuffers.assign(kMaxFramesInFlight, GpuBuffer{});
    m_clusterIndexMapped.assign(kMaxFramesInFlight, nullptr);
    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        if (!CreateBuffer(lightSize, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          m_lightBuffers[i], true) ||
            !CreateBuffer(clusterCountSize, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          m_clusterCountBuffers[i], true) ||
            !CreateBuffer(clusterIndexSize, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          m_clusterIndexBuffers[i], true)) {
            return false;
        }
        if (vk::vkMapMemory(m_context.Device(), m_lightBuffers[i].memory, 0, lightSize, 0,
                            &m_lightMapped[i]) != VK_SUCCESS ||
            vk::vkMapMemory(m_context.Device(), m_clusterCountBuffers[i].memory, 0, clusterCountSize, 0,
                            &m_clusterCountMapped[i]) != VK_SUCCESS ||
            vk::vkMapMemory(m_context.Device(), m_clusterIndexBuffers[i].memory, 0, clusterIndexSize, 0,
                            &m_clusterIndexMapped[i]) != VK_SUCCESS) {
            return false;
        }
    }
    return true;
}

void Renderer::DestroyMaterials() {
    VkDevice device = m_context.Device();
    if (device == VK_NULL_HANDLE) {
        return;
    }
    for (GpuMaterial& material : m_materials) {
        auto destroyTexture = [device](GpuTexture& texture) {
            gpu::DestroyGpuTexture(device, texture);
        };
        destroyTexture(material.baseColor);
        destroyTexture(material.metallicRoughness);
        destroyTexture(material.normal);
    }
    m_materials.clear();
}

void Renderer::DestroyMeshes() {
    VkDevice device = m_context.Device();
    if (device == VK_NULL_HANDLE) {
        return;
    }
    for (GpuMesh& mesh : m_meshes) {
        gpu::DestroyGpuBuffer(device, mesh.vertexBuffer);
        gpu::DestroyGpuBuffer(device, mesh.indexBuffer);
    }
    m_meshes.clear();
    m_meshLods.clear();
    m_drawInstances.clear();
    m_visibleInstances.clear();
}

void Renderer::DestroySceneUniformBuffers() {
    VkDevice device = m_context.Device();
    if (device == VK_NULL_HANDLE) {
        return;
    }
    for (size_t i = 0; i < m_sceneUniformBuffers.size(); ++i) {
        if (m_sceneUniformMapped[i] != nullptr) {
            vk::vkUnmapMemory(device, m_sceneUniformBuffers[i].memory);
        }
        gpu::DestroyGpuBuffer(device, m_sceneUniformBuffers[i]);
    }
    m_sceneUniformBuffers.clear();
    m_sceneUniformMapped.clear();

    for (size_t i = 0; i < m_reflectionUniformBuffers.size(); ++i) {
        if (i < m_reflectionUniformMapped.size() && m_reflectionUniformMapped[i] != nullptr) {
            vk::vkUnmapMemory(device, m_reflectionUniformBuffers[i].memory);
        }
        gpu::DestroyGpuBuffer(device, m_reflectionUniformBuffers[i]);
    }
    m_reflectionUniformBuffers.clear();
    m_reflectionUniformMapped.clear();

    for (size_t i = 0; i < m_instanceBuffers.size(); ++i) {
        if (m_instanceMapped[i] != nullptr) {
            vk::vkUnmapMemory(device, m_instanceBuffers[i].memory);
        }
        gpu::DestroyGpuBuffer(device, m_instanceBuffers[i]);
    }
    m_instanceBuffers.clear();
    m_instanceMapped.clear();

    for (size_t i = 0; i < m_shadowPass.res.shadowInstanceBuffers.size(); ++i) {
        if (m_shadowPass.res.shadowInstanceMapped[i] != nullptr) {
            vk::vkUnmapMemory(device, m_shadowPass.res.shadowInstanceBuffers[i].memory);
        }
        gpu::DestroyGpuBuffer(device, m_shadowPass.res.shadowInstanceBuffers[i]);
    }
    m_shadowPass.res.shadowInstanceBuffers.clear();
    m_shadowPass.res.shadowInstanceMapped.clear();

    for (size_t i = 0; i < m_shadowPass.res.lightShadowMatrixBuffers.size(); ++i) {
        if (m_shadowPass.res.lightShadowMatrixMapped[i] != nullptr) {
            vk::vkUnmapMemory(device, m_shadowPass.res.lightShadowMatrixBuffers[i].memory);
        }
        gpu::DestroyGpuBuffer(device, m_shadowPass.res.lightShadowMatrixBuffers[i]);
    }
    m_shadowPass.res.lightShadowMatrixBuffers.clear();
    m_shadowPass.res.lightShadowMatrixMapped.clear();

    std::vector<GpuBuffer>* lightBufferLists[] = {&m_lightBuffers, &m_clusterCountBuffers,
                                                  &m_clusterIndexBuffers};
    std::vector<void*>* lightMappedLists[] = {&m_lightMapped, &m_clusterCountMapped,
                                              &m_clusterIndexMapped};
    for (uint32_t list = 0; list < 3; ++list) {
        std::vector<GpuBuffer>& buffers = *lightBufferLists[list];
        std::vector<void*>& mapped = *lightMappedLists[list];
        for (size_t i = 0; i < buffers.size(); ++i) {
            if (mapped[i] != nullptr) {
                vk::vkUnmapMemory(device, buffers[i].memory);
            }
            gpu::DestroyGpuBuffer(device, buffers[i]);
        }
        buffers.clear();
        mapped.clear();
    }
}

} // namespace vke
