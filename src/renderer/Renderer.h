#pragma once

#include "assets/AssetDatabase.h"
#include "assets/AssetImportCache.h"
#include "renderer/Swapchain.h"
#include "renderer/VulkanContext.h"
#include "renderer/gpu/GpuTypes.h"
#include "renderer/passes/DeferredPass.h"
#include "renderer/passes/PostChain.h"
#include "renderer/passes/ScenePass.h"
#include "renderer/passes/ShadowPass.h"
#include "renderer/rt/AccelerationStructure.h"
#include "renderer/rt/RayTracingPass.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <variant>
#include <vector>

namespace vke {

class Camera;
class Window;
struct FrameContext;

// 前向渲染器：PBR + 阴影 + HDR 色调映射 + MSAA + 调试 UI。
class Renderer {
public:
    static constexpr uint32_t kMaxFramesInFlight = kFrameSlots;
    static constexpr uint32_t kShadowSize = 2048;
    static constexpr uint32_t kCascadeCount = kShadowCascadeCount;
    // 实例化绘制的最大实例数（每帧一份实例矩阵存储缓冲）。
    static constexpr uint32_t kMaxInstances = 4096;
    // GPU-driven 渲染：合批组上限（网格 + 材质组合），间接命令与计数按此分配。
    static constexpr uint32_t kMaxGpuDrawGroups = 1024;
    // 虚拟纹理：64px 页、每帧最多上传 8 页（先接入一个 albedo 材质槽）。
    static constexpr uint32_t kVirtualTileSize = 64;
    static constexpr uint32_t kVirtualMaxUploadsPerFrame = 8;
    // Bindless 材质：一个固定大小的贴图数组，每个材质占 3 个连续槽位
    // （基础色 / 金属粗糙度 / 法线），材质参数走存储缓冲索引。
    static constexpr uint32_t kMaterialTextureSlots = 1024;
    // 每个材质在贴图数组中占用的连续槽位数（基础色 / 金属粗糙度 / 法线）。
    static constexpr uint32_t kMaterialTextureCount = 3;
    static constexpr uint32_t kMaxBindlessMaterials =
        kMaterialTextureSlots / kMaterialTextureCount;
    // Clustered 光照：最多 32 个点光/聚光，16x9x24 个簇，每簇最多 32 个光源。
    static constexpr uint32_t kMaxLights = 32;
    static constexpr uint32_t kClusterX = 16;
    static constexpr uint32_t kClusterY = 9;
    static constexpr uint32_t kClusterZ = 24;
    static constexpr uint32_t kClusterCount = kClusterX * kClusterY * kClusterZ;
    static constexpr uint32_t kMaxLightsPerCluster = 32;
    // 聚光/点光阴影：聚光占 1 层、点光占 6 层，合计 4 + 2*6 = 16 层。
    static constexpr uint32_t kLightShadowSize = 1024;
    static constexpr uint32_t kMaxShadowSpotLights = 4;
    static constexpr uint32_t kMaxShadowPointLights = 2;
    static constexpr uint32_t kMaxLightShadowLayers =
        kMaxShadowSpotLights + kMaxShadowPointLights * 6;
    // 每个光源面最多保存 6 个投影矩阵（聚光只用第 0 个）。
    static constexpr uint32_t kMaxLightShadowMatrices = kMaxLightShadowLayers * 6;
    // 单层光照阴影最多绘制的投射者数量。
    static constexpr uint32_t kMaxLightShadowInstances = 256;
    // 自动曝光的亮度统计分辨率。
    static constexpr uint32_t kLuminanceSize = 64;
    static constexpr VkFormat kHdrFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
    // 空物体 / 摄像机等无网格节点的占位网格索引（渲染与剔除时跳过）。
    static constexpr uint32_t kInvalidMesh = 0xFFFFFFFFu;

    struct DebugSettings {
        bool wireframe = false;
        bool shadows = true;
        float exposure = 1.0f;
        // 方向光总开关（与光照强度分开，便于快速关闭太阳光）。
        bool sunEnabled = true;
        float lightIntensity = 3.0f;
        float iblIntensity = 0.45f;
        float shadowSoftness = 1.0f;
        // PCSS 光源尺寸系数：越大半影越宽。
        float shadowLightSize = 1.0f;
        // 聚光/点光阴影。
        bool lightShadows = true;
        bool bloom = true;
        // 视口地面网格。
        bool grid = true;
        // 级联阴影视锥的最远距离（米）。
        float shadowDistance = 60.0f;
        float bloomIntensity = 0.5f;
        float bloomThreshold = 1.0f;
        bool ssao = true;
        float ssaoStrength = 1.0f;
        float ssaoRadius = 0.6f;
        bool frustumCulling = true;
        // 网格 LOD：按投影屏幕尺寸在原始 / 简化网格间切换。
        bool lod = true;
        // LOD 偏置：大于 1 倾向更高精度（更晚降级），小于 1 更早降级。
        float lodBias = 1.0f;
        // 遮挡剔除：上一帧低分辨率深度回读后在 CPU 做保守测试（仅相机静止时生效）。
        bool occlusionCulling = true;
        // GPU-driven 渲染：实例常驻 GPU 缓冲，compute 做视锥剔除并生成间接绘制命令。
        // 关闭后回退到 CPU 剔除 + 逐组实例化绘制。
        bool gpuDriven = true;
        // 虚拟纹理：albedo 走图集 + 页表 + 反馈的分页采样，关闭后回退普通贴图采样。
        bool virtualTextures = true;
        // Clustered 光照：用 compute shader 在 GPU 上完成光源-簇相交测试。
        bool gpuClusterAssignment = true;
        // 使用独立 compute 队列与图形队列并行（硬件无独立队列时自动回退）。
        bool asyncCompute = true;
        glm::vec3 lightDirection{-0.45f, -1.0f, -0.35f};
        glm::vec3 lightColor{1.0f, 0.97f, 0.92f};
        int debugMode = 0; // 0 着色 / 1 反照率 / 2 法线 / 3 粗糙度 / 4 金属度
        // 后期 RT 调试视图：0 关闭 / 1 HDR / 2 Bloom / 3 SSAO / 4 SSR / 5 SSGI
        int debugView = 0;
        // 非真实感渲染（NPR）：卡通色阶与屏幕空间描边。
        int toonBands = 3;
        // NPR 描边由 Toon 材质自动启用，粗细/颜色在材质中配置。
        bool outline = false;
        float outlineStrength = 1.0f;
        int aaMode = 0;      // 0 关闭 / 1 FXAA / 2 TAA
        int tonemapMode = 2; // 0 Reinhard / 1 ACES / 2 AgX
        // 色调映射后的调色参数。
        float colorContrast = 1.0f;
        float colorSaturation = 1.0f;
        float colorTemperature = 0.0f; // -1 偏冷 / +1 偏暖
        float vignette = 0.0f;         // 暗角强度
        bool msaa = true;    // 关闭后使用 1x 采样，显著降低 HDR 带宽
        // 混合延迟：不透明走 G-Buffer + 延迟光照，透明仍前向叠加。开启时强制关闭 MSAA。
        bool deferred = false;
        // 加权混合 OIT：透明物体不再逐个距离排序，而是累积后统一合成。
        // 需要 1x 采样，MSAA 开启时自动回退到距离排序。
        bool oit = false;

        // 自动曝光：基于场景平均亮度平滑调整曝光。
        bool autoExposure = true;
        float exposureCompensation = 0.0f; // 曝光补偿（EV）
        float adaptationSpeed = 2.5f;      // 适应速度（每秒）
        // HDR 环境贴图（等距柱状 .hdr）。路径为空或加载失败时使用程序化天空。
        std::string environmentPath;
        bool environmentLoaded = false;

        // 纹理压缩：对之后加载的贴图启用 BC1/BC3（需硬件支持）。
        bool textureCompression = true;

        // 景深（需要关闭 MSAA 才能采样深度）。
        bool dof = false;
        float dofFocusDistance = 6.0f; // 对焦距离（米）
        float dofRange = 4.0f;         // 清晰范围
        float dofAperture = 0.5f;      // 模糊半径强度

        // 相机运动模糊（需要关闭 MSAA 才能采样深度）。
        bool motionBlur = false;
        float motionShutter = 0.5f; // 快门时间（0~1）

        // 屏幕空间反射。
        bool ssr = false;
        float ssrIntensity = 0.6f;

        // 屏幕空间全局光照（GGI：一次弹射的间接漫反射）。
        bool ssgi = false;
        float ssgiIntensity = 0.8f;
        float ssgiRadius = 6.0f; // 世界空间最大追踪距离（米）

        // 平面反射：以水平镜面（y = planarReflectionPlaneY）反射整个场景。
        // 只有材质勾选「Planar Reflection」的表面才会采样反射结果。
        bool planarReflection = true;
        float planarReflectionIntensity = 0.9f;
        float planarReflectionPlaneY = -0.5f; // 镜面所在高度（世界坐标）

        // 实验性：用光追管线渲染视口（需要光追设备扩展与 TLAS）。
        bool rayTracing = false;
        // 光追模式：0 Beauty / 1 Path Tracing / 2 Volume / 3 Whitted。
        int rayTracingMode = 0;
    };

    // 摄像机组件。
    struct CameraComponent {
        float fov = 60.0f;
        float nearZ = 0.1f;
        float farZ = 1000.0f;
        bool isMain = false;
    };

    // 基础变换组件（每个场景对象都有）。
    struct Transform {
        glm::vec3 position{0.0f};
        glm::vec3 rotation{0.0f}; // 欧拉角（度）
        glm::vec3 scale{1.0f};
    };

    // 可选组件：后续扩展 MeshRenderer / Light / AudioSource 等。
    using SceneComponent = std::variant<CameraComponent>;

    // 场景对象（Transform + 可选组件列表）。
    struct SceneObjectDesc {
        std::string name;
        Transform transform;
        std::vector<SceneComponent> components;
        uint32_t meshIndex = 0;
        uint32_t materialIndex = 0;
        bool visible = true;
        int parent = -1; // 父对象索引，-1 表示根节点
        // 节点类型：0 普通网格物体 / 1 空物体（摄像机由组件判断）。
        int kind = 0;
        // 贴花对象：不参与普通网格/阴影绘制，由延迟贴花通道投影到场景表面。
        bool decal = false;

        // 局部 TRS 矩阵（相对父级）。
        glm::mat4 Transform() const;

        // 组件访问。
        CameraComponent* GetCamera();
        const CameraComponent* GetCamera() const;
        bool IsCamera() const { return GetCamera() != nullptr; }
    };

    // 点光/聚光（Clustered Forward）。方向光仍由 DebugSettings 单独控制并投射阴影。
    struct LightDesc {
        int type = 1; // 1 点光，2 聚光
        glm::vec3 position{0.0f};
        glm::vec3 direction{0.0f, -1.0f, 0.0f};
        glm::vec3 color{1.0f};
        float intensity = 20.0f;
        float range = 12.0f;
        float innerConeDeg = 15.0f;
        float outerConeDeg = 30.0f;
        // 编辑器可见性开关：关闭后不参与光照与阴影。
        bool enabled = true;
    };

    // 材质参数与顶点/网格数据统一定义在 scene/Types.h（vke::MaterialDesc 等）。
    Renderer() = default;
    ~Renderer();

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    bool Init(Window& window, const std::filesystem::path& assetDir, bool enableValidation);
    void Shutdown();

    void OnResize(uint32_t width, uint32_t height);
    void DrawFrame(const Camera& camera, float timeSeconds);
    void WaitIdle();
    // 请求在第 30 帧把最终画面写成 PPM（用于截图回归对比）。
    void SetCapturePath(const std::filesystem::path& path);

    // 在构建 ImGui 界面前调用。
    void BeginUIFrame();

    DebugSettings& Settings() { return m_settings; }
    // 启动时探测到的 GPU 能力（Compute / 光追）。
    const GpuCapabilities& Capabilities() const { return m_context.Capabilities(); }
    // 实验性加速结构状态（未启用时计数为 0）。
    bool RayTracingEnabled() const { return m_accelerationStructure.Enabled(); }
    uint32_t BlasCount() const { return m_accelerationStructure.BlasCount(); }
    uint32_t TlasInstanceCount() const { return m_accelerationStructure.TlasInstanceCount(); }
    // 光追预览管线是否创建成功（着色器 / SBT / 描述符就绪）。
    bool RayTracingPipelineReady() const { return m_rayTracingPass.PipelineReady(); }
    // 指定光追模式是否可用（着色器缺失时返回 false）。
    bool RayTracingModeAvailable(int mode) const { return m_rayTracingPass.ModeAvailable(mode); }
    // 路径追踪当前已累积的样本数（相机移动时清零）。
    uint32_t PathTraceSampleCount() const { return m_ptSampleCount; }
    VkSampleCountFlagBits SampleCount() const { return m_sampleCount; }
    float GpuFrameMs() const { return m_gpuFrameMs; }

    // GPU 各通道耗时（毫秒），顺序与 GpuPass 一致。
    enum GpuPass {
        kGpuPassShadow = 0,
        kGpuPassScene,
        kGpuPassSsr,
        kGpuPassSsgi,
        kGpuPassSsao,
        kGpuPassBloom,
        kGpuPassTonemap,
        kGpuPassAa,
        kGpuPassUi,
        kGpuPassCount
    };
    float GpuPassMs(uint32_t pass) const {
        return pass < static_cast<uint32_t>(kGpuPassCount) ? m_passTimesMs[pass] : 0.0f;
    }
    uint32_t InstanceCount() const { return static_cast<uint32_t>(m_drawInstances.size()); }
    uint32_t MaterialCount() const { return static_cast<uint32_t>(m_materials.size()); }
    uint32_t VisibleInstanceCount() const { return m_visibleInstanceCount; }
    // 本帧被低分辨率深度测试判定为遮挡的实例数（仅用于调试面板）。
    uint32_t OccludedInstanceCount() const { return m_occlusionCulledCount; }
    uint32_t DrawCallCount() const { return m_drawCallCount; }
    uint32_t TriangleCount() const { return m_triangleCount; }
    // 本帧是否由 GPU compute 完成聚簇光源分配。
    bool GpuClusterActive() const { return m_clusterGpuActive; }
    // GPU-driven 剔除管线是否可用（着色器缺失时为 false，回退 CPU 剔除）。
    bool GpuDrivenReady() const { return m_cullPipeline != VK_NULL_HANDLE; }
    // 虚拟纹理是否已接入某个 albedo 材质槽。
    bool VirtualTextureActive() const { return m_vt.valid && m_vt.gpuReady; }
    // 虚拟纹理覆盖的材质下标（-1 表示未启用）。
    uint32_t VirtualTextureMaterial() const { return m_vt.valid ? m_vt.materialIndex : 0xFFFFFFFFu; }
    // 已常驻页数 / 总页数（用于调试面板）。
    uint32_t VirtualTextureResidentPages() const { return m_vt.residentPages; }
    uint32_t VirtualTexturePageCount() const { return m_vt.tilesX * m_vt.tilesY; }
    // 本帧聚簇是否在独立 compute 队列上并行执行。
    bool AsyncComputeActive() const { return m_asyncComputeActive; }

    // 编辑器接口
    const std::filesystem::path& AssetDir() const { return m_assetDir; }
    AssetDatabase& Assets() { return m_assets; }
    const AssetDatabase& Assets() const { return m_assets; }
    size_t SceneObjectCount() const { return m_drawInstances.size(); }
    SceneObjectDesc* SceneObjectAt(size_t index);
    // 沿 parent 链组合出的世界矩阵；索引非法或成环时返回单位矩阵 / 截断。
    glm::mat4 WorldTransform(size_t index) const;
    // 按 Y*X*Z 顺序把四元数分解为欧拉角（度），与 SceneObjectDesc::Transform() 互逆。
    static glm::vec3 EulerDegreesYXZ(const glm::quat& orientation);
    // 按世界矩阵写回局部 TRS（内部换算 parent 空间）；父级矩阵不可逆时返回 false。
    bool SetWorldTransform(size_t index, const glm::mat4& world);
    // 设置父级（-1 为根）。拒绝越界、自指以及会让目标成为自己后代的请求。
    bool SetParent(size_t index, int parent);
    uint32_t MeshTriangleCount(uint32_t meshIndex) const;
    float MeshBoundsRadius(uint32_t meshIndex) const;
    glm::vec3 MeshBoundsCenter(uint32_t meshIndex) const;
    glm::vec3 MeshBoundsMin(uint32_t meshIndex) const;
    glm::vec3 MeshBoundsMax(uint32_t meshIndex) const;
    MaterialDesc GetMaterial(size_t index) const;
    void SetMaterial(size_t index, const MaterialDesc& material);
    // 材质名称（用于编辑器材质列表）。
    std::string MaterialName(size_t index) const;
    void SetMaterialName(size_t index, const std::string& name);
    // 为材质绑定图片贴图：slot 0 baseColor(sRGB) / 1 metallicRoughness / 2 normal。
    bool SetMaterialTexture(size_t materialIndex, int slot, const std::filesystem::path& path);
    // 当前绑定的贴图文件路径（模型自带贴图为空）。
    std::string MaterialTexturePath(size_t materialIndex, int slot) const;
    // 材质贴图槽对应的资产 GUID（0 表示沿用模型自带贴图）。
    AssetGuid MaterialTextureGuid(size_t materialIndex, int slot) const;
    std::vector<LightDesc>& Lights() { return m_lights; }
    std::vector<LightDesc> SnapshotLights() const { return m_lights; }
    void RestoreLights(const std::vector<LightDesc>& lights) { m_lights = lights; }

    // 对象生命周期（编辑器用）。Duplicate 返回新对象索引，失败返回 -1。
    int AddSceneObject();
    // 创建无网格节点（空物体 / 摄像机占位）。kind：1 空物体 / 2 摄像机。
    int AddEmptySceneObject(const std::string& name, int kind = 1);
    // 创建贴花对象：用体积盒把材质反照率投影到场景表面（延迟模式生效）。
    int AddDecalSceneObject(const std::string& name);
    // 主摄像机：场景最多一台。index < 0 表示取消主摄像机。
    int MainCameraIndex() const;
    void SetMainCamera(int index);
    // 按场景摄像机节点的世界变换与组件构建渲染相机。
    Camera BuildCameraForObject(int index, float aspect) const;
    // 创建程序化基本几何体：0 立方体 / 1 球体 / 2 平面。
    int AddPrimitiveObject(int type);
    int DuplicateSceneObject(size_t index);
    // 删除对象，其子对象改挂到被删对象的父级；索引整体前移。
    bool RemoveSceneObject(size_t index);
    // 追加模型文件中的网格/材质/实例（不替换当前场景）。
    bool AppendModelFromFile(const std::filesystem::path& path);
    // 完整实例列表快照与恢复，用于编辑器撤销。
    std::vector<SceneObjectDesc> SnapshotSceneObjects() const { return m_drawInstances; }
    void RestoreSceneObjects(const std::vector<SceneObjectDesc>& objects);

    // 暂停时跳过场景与后处理通道，仅绘制 UI（视口保留最后一帧）。
    void SetRenderPaused(bool paused) { m_renderPaused = paused; }
    bool RenderPaused() const { return m_renderPaused; }

    // 离屏场景视口：尺寸变化后下一帧重建渲染目标。
    void SetViewportExtent(uint32_t width, uint32_t height);
    VkExtent2D ViewportExtent() const { return m_viewportExtent; }
    VkDescriptorSet ViewportTextureId() const {
        // 光追预览优先展示 RT 输出。
        if (m_settings.rayTracing && m_rtTextureIds.size() == kMaxFramesInFlight &&
            m_rtTextureIds[m_frameIndex] != VK_NULL_HANDLE) {
            return m_rtTextureIds[m_frameIndex];
        }
        // TAA 使用乒乓目标：展示本帧刚写入的那一张。
        const PostChain::Resources& post = m_postChain.res;
        if (m_settings.aaMode == 2 && post.postTextureIds.size() == kMaxFramesInFlight) {
            if (post.taaWriteToHistory[m_frameIndex] &&
                post.aaHistoryTextureIds.size() == kMaxFramesInFlight) {
                return post.aaHistoryTextureIds[m_frameIndex];
            }
            return post.postTextureIds[m_frameIndex];
        }
        // FXAA 展示后处理输出。
        if (m_settings.aaMode == 1 && post.postTextureIds.size() == kMaxFramesInFlight) {
            return post.postTextureIds[m_frameIndex];
        }
        return post.viewportTextureIds.empty() ? VK_NULL_HANDLE
                                               : post.viewportTextureIds[m_frameIndex];
    }

    // 资源浏览器缩略图：加载图片并返回 ImGui 纹理描述符（空表示失败）。
    VkDescriptorSet LoadAssetPreview(const std::filesystem::path& path, uint32_t& outWidth,
                                     uint32_t& outHeight);

    // 从文件加载模型并替换当前场景（支持 gltf/glb/obj/fbx）。
    bool LoadModelFromFile(const std::filesystem::path& path);
    // 异步版本：后台线程解析模型，完成后在渲染线程替换场景并执行回调。
    // 已在进行中时仍会排队；旧请求的结果若被新请求取代则不会应用。
    bool LoadModelFromFileAsync(const std::filesystem::path& path,
                                std::function<void(bool)> onComplete = {});
    // 是否有模型加载任务尚未完成（用于编辑器显示加载状态）。
    bool ModelLoadInFlight() const { return m_assetPendingId.load() != 0; }

    // 从等距柱状 HDR 文件（.hdr）重建辐照度与预过滤镜面 IBL。
    bool LoadEnvironmentMap(const std::filesystem::path& path);
    bool TextureCompressionSupported() const { return m_textureCompressionSupported; }

    // 场景序列化：保存当前模型路径、实例 TRS 与材质参数。
    bool SaveScene(const std::filesystem::path& path);
    bool LoadScene(const std::filesystem::path& path);

    // GPU 侧压缩顶点：position 12B + 八面体法线 4B + half2 UV 4B + RGBA8 颜色 4B。
    // 光追着色器会按 vertexStride 直接读取，position 必须保持在偏移 0。
    struct GpuVertex {
        glm::vec3 position{0.0f};
        uint32_t packedNormal = 0; // 八面体编码，两个 int16
        uint32_t packedUV = 0;     // 两个 half
        uint32_t packedColor = 0xFFFFFFFFu;
    };
    static_assert(sizeof(GpuVertex) == 24, "GpuVertex 必须保持 24 字节紧凑布局");

private:
    // 通道实现需要访问共享的场景/资源状态，按阶段逐步收紧封装。
    friend class ShadowPass;
    friend class ScenePass;
    friend class DeferredPass;
    friend class PostChain;

    // 异步模型加载：请求由工作线程解析，结果回到主线程上传。
    struct ModelLoadRequest {
        uint64_t id = 0;
        std::filesystem::path path;
        AssetGuid guid = kInvalidAssetGuid;
        AssetRevision revision;
        std::function<void(bool)> callback;
    };

    struct ModelLoadResult {
        uint64_t id = 0;
        std::filesystem::path path;
        ModelData model;
        bool success = false;
        std::function<void(bool)> callback;
    };

    struct GpuMaterial {
        GpuTexture baseColor;
        GpuTexture metallicRoughness;
        GpuTexture normal;
        MaterialDesc params;
        int alphaMode = 0;
        bool doubleSided = false;
        // 编辑器替换贴图时记录文件路径与资产 GUID，便于场景序列化与热重载。
        std::string texturePaths[3];
        AssetGuid textureGuids[3] = {};
        std::string name;
    };

    struct GpuMesh {
        GpuBuffer vertexBuffer;
        GpuBuffer indexBuffer;
        uint32_t vertexCount = 0;
        uint32_t indexCount = 0;
        glm::vec3 boundsCenter{0.0f};
        float boundsRadius = 0.0f;
        glm::vec3 boundsMin{0.0f};
        glm::vec3 boundsMax{0.0f};
    };

    struct EditorTexture {
        GpuTexture texture;
        VkDescriptorSet imguiId = VK_NULL_HANDLE;
        uint32_t width = 0;
        uint32_t height = 0;
    };

    struct MaterialUniform {
        glm::vec4 baseColorFactor{1.0f};
        glm::vec4 params{1.0f}; // x metallic, y roughness, z normal scale
        glm::vec4 emissiveFactor{0.0f};
        glm::vec4 materialExtra{0.0f}; // x alpha mode, y cutoff, z double sided, w shading model
        // x clearcoat roughness, y anisotropy, z anisotropy angle(rad), w sheen strength
        glm::vec4 specialParams{0.06f, 0.0f, 0.0f, 1.0f};
        glm::vec4 sheenColor{1.0f}; // rgb sheen color, a sss strength
        glm::vec4 outlineParams{1.5f, 0.0f, 0.0f, 0.0f}; // x Toon 描边粗细
        glm::vec4 outlineColor{0.05f, 0.05f, 0.07f, 0.0f}; // rgb Toon 描边颜色
        glm::vec4 heightParams{0.0f}; // x 视差高度比例（0 关闭 POM）
    };

    struct SceneUniform {
        glm::mat4 viewProjection{1.0f};
        glm::mat4 lightViewProjection[kCascadeCount]{};
        glm::mat4 inverseViewProjection{1.0f};
        glm::vec4 cameraPosition{0.0f};
        glm::vec4 lightDirection{0.0f, -1.0f, 0.0f, 1.0f};
        glm::vec4 lightColor{1.0f};
        glm::vec4 params{0.0f};
        glm::vec4 cascadeSplits{0.0f};
        // TAA 重投影使用的上一帧视图投影矩阵。
        glm::mat4 prevViewProjection{1.0f};
        // Clustered 光照：视图矩阵与簇参数（x near, y far, z tanHalfFov, w aspect）。
        glm::mat4 view{1.0f};
        glm::vec4 clusterParams{0.0f};
        // NPR：x 卡通色阶数。
        glm::vec4 nprParams{3.0f, 0.0f, 0.0f, 0.0f};
        // 平面反射：x 镜面高度（远小于场景高度时关闭裁剪）、y 反射强度、
        // z/w 视口宽高（把 gl_FragCoord 归一化为采样 UV）。
        glm::vec4 reflectionParams{-1.0e9f, 0.0f, 1280.0f, 720.0f};
    };

    // GPU 光源数据：点光/聚光。
    struct GpuLight {
        glm::vec4 positionRange{0.0f};  // xyz 位置, w 半径
        glm::vec4 colorIntensity{0.0f}; // rgb*强度, w 类型（1 点光 / 2 聚光）
        glm::vec4 directionCos{0.0f};   // xyz 方向, w 外锥余弦
        // x 内锥余弦, y 阴影起始层（-1 表示无阴影）, z 面数（1/6）, w 保留
        glm::vec4 params{0.0f};
    };

    // 布局必须与着色器侧声明一致：common/material.glsl（MaterialUniform）、
    // common/scene.glsl（SceneUniform / GpuLight）。
    static_assert(sizeof(MaterialUniform) == 144, "MaterialUniform 必须为 9 个 vec4");
    static_assert(sizeof(SceneUniform) == 576, "SceneUniform 布局需与 scene.glsl 一致");
    static_assert(sizeof(GpuLight) == 64, "GpuLight 必须为 4 个 vec4");

    // 阴影通道推入常量：mode.x 0 表示级联（mode.y 为级联索引），
    // 1 表示聚光/点光阴影（mode.y 为矩阵索引）；materialIndex 为 Bindless 材质索引。
    struct ShadowPushConstants {
        glm::ivec4 mode{0};
        uint32_t materialIndex = 0;
    };

    // 延迟贴花：模型矩阵 + Bindless 材质索引（逆矩阵在着色器内计算，
    // 避免推入常量超过 128 字节的通用上限）。
    struct DecalPushConstants {
        glm::mat4 model{1.0f};
        uint32_t materialIndex = 0;
    };

    // 网格通道推入常量：Bindless 材质索引 + 虚拟纹理开关与页网格尺寸。
    struct MaterialPushConstants {
        uint32_t materialIndex = 0;
        uint32_t vtEnabled = 0;
        uint32_t vtTilesX = 1;
        uint32_t vtTilesY = 1;
    };

    // GPU 剔除输入：每个待剔除实例一份（世界矩阵 + 包围球 + 合批组索引）。
    struct GpuCullInstance {
        glm::mat4 model{1.0f};
        glm::vec4 sphere{0.0f}; // xyz 世界包围球心，w 半径
        glm::uvec4 info{0};     // x 合批组索引
    };

    // 虚拟纹理状态：CPU 源像素 + 物理图集 / 页表 / 反馈缓冲。
    struct VirtualTextureState {
        bool valid = false;    // 找到合适的源纹理
        bool gpuReady = false; // GPU 资源与描述符已就绪
        bool dirty = false;    // 源数据变化，需要重建 GPU 资源
        uint32_t materialIndex = 0;
        uint32_t sourceWidth = 0;
        uint32_t sourceHeight = 0;
        uint32_t tilesX = 1;
        uint32_t tilesY = 1;
        uint32_t residentPages = 0;
        uint64_t bestArea = 0;
        std::vector<uint8_t> sourceRgba;    // 源贴图 RGBA8（CPU 保留，供分页上传）
        std::vector<uint32_t> pageTable;    // 0xFFFFFFFF 表示缺失，否则为物理页号
        GpuTexture atlas;                   // 物理图集（RGBA8 sRGB）
        VkImage pageTableImage = VK_NULL_HANDLE;
        VkDeviceMemory pageTableMemory = VK_NULL_HANDLE;
        VkImageView pageTableView = VK_NULL_HANDLE;
        VkSampler atlasSampler = VK_NULL_HANDLE;
        VkSampler pageTableSampler = VK_NULL_HANDLE;
        // 每帧槽一份反馈缓冲：片段着色器把缺失页标记为 1。
        std::vector<GpuBuffer> feedbackBuffers;
        std::vector<void*> feedbackMapped;
        GpuBuffer tileStaging;
        void* tileStagingMapped = nullptr;
        GpuBuffer pageTableStaging;
        void* pageTableStagingMapped = nullptr;
    };

    // GPU 剔除推入常量：6 个视锥平面 + 计数/阶段 + 输出基址（共 128 字节）。
    struct GpuCullPushConstants {
        glm::vec4 planes[6]{};
        glm::uvec4 counts{0}; // x 实例数, y 组数, z 启用视锥剔除, w 阶段
        glm::uvec4 misc{0};   // x 输出实例基址
    };
    static_assert(sizeof(GpuCullPushConstants) == 128, "GPU 剔除推入常量需保持 128 字节");

    // 聚簇 compute 推入常量：视图矩阵 + 簇划分参数 + 光源数量。
    struct ClusterPushConstants {
        glm::mat4 view{1.0f};
        glm::vec4 clusterParams{0.0f}; // x near, y far, z tanHalfFov, w aspect
        glm::ivec4 lightInfo{0};       // x 参与分配的光源数量
    };

    struct BloomPushConstants {
        glm::vec2 direction{1.0f, 0.0f};
        float threshold = 1.0f;
        float padding = 0.0f;
    };

    struct TonemapPushConstants {
        float exposure = 1.0f;
        float bloomIntensity = 0.5f;
        float aoStrength = 1.0f;
        float tonemapMode = 2.0f; // 0 Reinhard / 1 ACES / 2 AgX
        // 景深
        float focusDistance = 6.0f;
        float dofRange = 4.0f;
        float dofAperture = 0.5f;
        float dofEnabled = 0.0f;
        // 运动模糊
        float shutter = 0.5f;
        float motionBlurEnabled = 0.0f;
        // 屏幕空间反射
        float reflectionStrength = 0.0f;
        float ssrEnabled = 0.0f;
        float nearZ = 0.1f;
        float farZ = 100.0f;
        // 调色
        float colorContrast = 1.0f;
        float colorSaturation = 1.0f;
        float colorTemperature = 0.0f;
        float vignette = 0.0f;
        // 屏幕空间全局光照强度。
        float ssgiStrength = 0.0f;
        // 屏幕空间皮肤次表面散射开关（仅延迟模式有 G-Buffer 材质掩码时开启）。
        float sssEnabled = 0.0f;
        // 屏幕空间描边（NPR）。
        float outlineStrength = 1.0f;
        float outlineEnabled = 0.0f;
        float debugView = 0.0f; // 0 正常 / 1 HDR / 2 Bloom / 3 SSAO / 4 SSR / 5 SSGI
    };

    struct SsaoPushConstants {
        glm::vec4 params; // x radius, y bias, z strength, w unused
        // x = 1 时改从 G-Buffer 读取世界空间法线（延迟模式）。
        glm::vec4 flags;
        // xy = 当前 SSAO 渲染目标分辨率（半分辨率）。
        glm::vec4 aoInfo{0.0f};
    };

    struct SsrPushConstants {
        float strength = 0.0f;    // 0 关闭
        float maxDistance = 30.0f;
        float thickness = 0.35f;
        // 1 时从 G-Buffer 读取法线与粗糙度（延迟模式）。
        float useGBufferNormal = 0.0f;
    };

    struct SsgiPushConstants {
        float strength = 0.0f;    // 0 关闭
        float maxDistance = 6.0f; // 世界空间最大追踪距离
        float thickness = 0.35f;
        // 1 时从 G-Buffer 读取法线与反照率（延迟模式）。
        float useGBuffer = 0.0f;
    };

    // FXAA / TAA 通用推入常量。
    struct AaPushConstants {
        float invWidth = 0.0f;
        float invHeight = 0.0f;
        float reset = 0.0f;     // TAA：1 表示丢弃历史
        float blend = 0.9f;     // TAA：历史帧权重
        float reproject = 0.0f; // TAA：1 表示启用深度重投影
    };

    // 初始化
    bool CreateRenderPasses();
    bool CreateSceneRenderPass();
    // 遮挡剔除深度预通道：只有深度附件，结束时转为传输源布局。
    bool CreateOcclusionRenderPass();
    bool CreateDeferredRenderPasses();
    // 延迟贴花：管线、深度描述符与绘制记录。
    bool CreateDecalPipeline();
    bool CreateDecalDescriptors();
    void RecordDecals(VkCommandBuffer commandBuffer, uint32_t frameIndex);
    bool CreateShadowResources();
    bool CreateLuminanceResources();
    void DestroyLuminanceResources();
    bool CreateShadowInstanceDescriptors();
    bool CreateSceneResources();
    // OIT 输入附件描述符（每帧槽一份，引用当前累积 / 透射率纹理）。
    bool CreateOitDescriptors();
    // 遮挡剔除深度目标与回读缓冲（尺寸随视口）。
    bool CreateOcclusionResources();
    // G-Buffer 纹理 / 三通道帧缓冲 / 光照描述符（仅在延迟模式激活时创建）。
    bool CreateDeferredResources();
    bool CreateDeferredDescriptors();
    bool CreateTonemapFramebuffers();
    bool CreateAaResources();
    bool CreateAaDescriptors();
    bool CreateUiFramebuffers();
    bool CreateViewportTextureIds();
    void DestroyViewportTextureIds();
    bool CreateBloomResources();
    bool CreateBloomDescriptors();
    bool CreateSsaoResources();
    bool CreateSsaoDescriptors();
    bool CreateSsrResources();
    bool CreateSsrDescriptors();
    bool CreateSsgiResources();
    bool CreateSsgiDescriptors();
    void DestroySsgiResources();
    // 平面反射：半分辨率反射颜色 + 深度附件、镜像相机描述符与反射管线。
    bool CreatePlanarReflectionResources();
    void DestroyPlanarReflectionResources();
    bool CreatePlanarReflectionDescriptors();
    bool CreateDescriptorSetLayouts();
    bool CreatePipelineLayouts();
    bool CreatePipelines();
    // 管线缓存：首次运行后落盘，后续启动复用驱动编译结果，减少首帧卡顿。
    bool CreatePipelineCache();
    void SavePipelineCache();
    bool CreateSamplers();
    bool LoadModel();
    // 解析模型（优先命中导入缓存），不触碰 GPU，可在后台线程执行。
    bool LoadModelDataFromFile(const std::filesystem::path& path, AssetGuid guid,
                               const AssetRevision& revision, ModelData& out);
    // 主线程：用解析结果替换场景资源。
    bool ApplyLoadedModel(const std::filesystem::path& path, ModelData&& model);
    // 异步加载工作线程与主线程回收。
    void StartAssetWorker();
    void StopAssetWorker();
    void AssetWorkerLoop();
    void PumpAssetLoads();
    // 场景 JSON 的材质/灯光/对象应用（模型已就绪），LoadScene 与异步回调共用。
    bool ApplySceneFile(const std::filesystem::path& path);
    // 把已解析的模型数据上传为 GPU 资源并生成场景实例（需先清空旧资源）。
    bool ApplyModel(ModelData& model);
    bool CreateMaterialResources();
    // Bindless 材质：一次性创建贴图数组 + 材质存储缓冲 + 描述符集。
    bool CreateBindlessMaterialResources();
    void DestroyBindlessMaterialResources();
    bool CreateSceneUniformBuffers();
    bool CreateSceneDescriptors();
    bool CreateTonemapDescriptors();
    bool CreateIblResources();
    bool CreateCubemapTexture(const uint16_t* data, uint32_t size, uint32_t mipLevels, VkFormat format,
                              GpuTexture& outTexture);
    bool CreateLutTexture(const uint16_t* data, uint32_t size, VkFormat format, GpuTexture& outTexture);
    void DestroyIblResources();
    bool CreateCommandPool();
    bool CreateCommandBuffers();
    bool CreateSyncObjects();
    bool CreateQueryPool();
    // GPU 聚簇：描述符 / compute 命令池 / 跨队列信号量 / 管线。
    bool CreateClusterComputeResources();
    bool CreateClusterPipeline();
    void DestroyClusterComputeResources();
    // 虚拟纹理：源像素 → 图集 / 页表 / 反馈缓冲，按需分页上传。
    bool CreateVirtualTextureResources();
    void DestroyVirtualTextureResources();
    bool RebuildVirtualTextureResources();
    void UpdateVirtualTextureDescriptors();
    void UpdateVirtualTextureStreaming(uint32_t frameIndex);
    // GPU-driven：实例输入 / 组计数 / 间接命令缓冲与剔除管线。
    bool CreateGpuDrivenResources();
    bool CreateGpuCullPipeline();
    void DestroyGpuDrivenResources();
    // 在命令缓冲中记录三阶段 GPU 剔除并插入同步屏障。
    void RecordGpuCull(VkCommandBuffer commandBuffer, uint32_t frameIndex, const Camera& camera,
                       uint32_t groupCount, uint32_t instanceCount);
    // 把光源-簇分配派发到指定命令缓冲（compute 绑定点）。
    void RecordClusterDispatch(VkCommandBuffer commandBuffer, uint32_t frameIndex,
                               const Camera& camera);
    // 在独立 compute 队列提交本帧聚簇任务；失败返回 false 由图形队列内派发兜底。
    bool SubmitClusterCompute(uint32_t frameIndex, const Camera& camera);
    bool InitImGui();

    // 每帧
    void UpdateSceneUniform(uint32_t frameIndex, const Camera& camera);
    void UpdateClusterData(uint32_t frameIndex, const Camera& camera);
    // 读取上一帧的平均亮度并平滑更新自动曝光值。
    void UpdateAutoExposure(float timeSeconds);
    void RecordCommandBuffer(const FrameContext& context, bool clearOnly);
    void RecreateSwapchain();
    void RecreateViewportResources();
    // 场景路径重建：同时处理 MSAA 级别与延迟/前向切换。
    void RecreateScenePath();
    void CheckShaderHotReload();
    // 贴图资产热重载：轮询登记过的贴图版本，变化时重建对应材质槽的纹理。
    void CheckAssetHotReload();
    void CullInstances(const Camera& camera);
    // 用上一帧的低分辨率深度做保守遮挡测试，过滤 m_visibleInstances。
    void ApplyOcclusionCulling(const Camera& camera, uint32_t frameIndex);
    // 上传一个网格图元（顶点 / 索引 / 包围体），供基础网格与 LOD 共用。
    bool UploadMeshPrimitive(const MeshPrimitive& primitive, GpuMesh& outMesh);
    // 为网格生成两级简化 LOD 并追加到 m_meshes，记录到 m_meshLods。
    void GenerateMeshLods(const MeshPrimitive& primitive, uint32_t baseMeshIndex);
    // 按单个级联的光锥剔除阴影投射者。
    void CullShadowCasters(const glm::mat4& lightViewProjection, std::vector<uint32_t>& out) const;
    void UpdateMaterialUniform(size_t index);
    // 按当前网格 / 实例重建 BLAS 与 TLAS（仅在标脏时调用）。
    void RebuildAccelerationStructures();
    // 网格缓冲用途：启用光追时附加设备地址用途，供 BLAS 引用。
    VkBufferUsageFlags MeshBufferUsage(VkBufferUsageFlags usage) const;
    // 光追输出图像的 ImGui 纹理句柄。
    bool CreateRtTextureIds();
    void DestroyRtTextureIds();

    // 工具
    VkSampleCountFlagBits ChooseSampleCount(bool enableMsaa) const;
    bool CreateBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags properties,
                      GpuBuffer& outBuffer, bool shareWithCompute = false);
    bool UploadBuffer(const void* data, VkDeviceSize size, VkBufferUsageFlags usage, GpuBuffer& outBuffer);
    bool CreateImage(uint32_t width, uint32_t height, VkFormat format, VkImageUsageFlags usage,
                     VkSampleCountFlagBits samples, uint32_t mipLevels, VkImage& image, VkDeviceMemory& memory,
                     uint32_t arrayLayers = 1, VkImageCreateFlags flags = 0);
    bool CreateTexture(const TextureData& data, bool srgb, GpuTexture& outTexture);
    // 批量创建纹理：共用一块 staging 与一次命令提交，结果与 requests 一一对应。
    bool CreateTexturesBatch(const std::vector<TextureUploadRequest>& requests,
                             std::vector<GpuTexture>& outTextures);
    // 批量上传实现；compress 控制是否走 BC1/BC3 压缩路径。
    bool CreateTexturesBatchInternal(const std::vector<TextureUploadRequest>& requests,
                                     std::vector<GpuTexture>& outTextures, bool compress);
    // 环境贴图加载后刷新场景描述符中的辐照度/预过滤立方体贴图。
    void UpdateIblSceneDescriptors();
    VkImageView CreateImageView(VkImage image, VkFormat format, VkImageAspectFlags aspect,
                                VkImageViewType viewType = VK_IMAGE_VIEW_TYPE_2D, uint32_t baseLayer = 0,
                                uint32_t layerCount = 1, uint32_t mipLevels = 1);
    bool CreateGraphicsPipeline(const char* vertexShader, const char* fragmentShader, VkPipelineLayout layout,
                                VkRenderPass renderPass, VkSampleCountFlagBits samples,
                                const VkVertexInputBindingDescription* binding,
                                const VkVertexInputAttributeDescription* attributes, uint32_t attributeCount,
                                bool depthTest, bool depthWrite, bool cullBack, bool wireframe, bool depthBias,
                                bool alphaBlend, VkPipeline* outPipeline, bool additiveBlend = false,
                                uint32_t colorAttachmentCount = 1,
                                VkPrimitiveTopology topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
                                bool oitBlend = false, uint32_t subpass = 0);
    bool BeginSingleTimeCommands(VkCommandBuffer& outCommandBuffer);
    bool EndSingleTimeCommands(VkCommandBuffer commandBuffer);

    // 清理
    void DestroySceneResources();
    void DestroyOcclusionResources();
    void DestroyDeferredResources();
    void DestroyShadowResources();
    void DestroyTonemapFramebuffers();
    void DestroyAaResources();
    void DestroyUiFramebuffers();
    void DestroyAssetPreviews();
    void DestroyBloomResources();
    void DestroySsaoResources();
    void DestroySsrResources();
    void DestroyMaterials();
    void DestroyMeshes();
    void DestroySceneUniformBuffers();
    void DestroyDescriptors();
    void DestroyPipelines(bool destroyLayouts = true);
    void DestroySyncObjects();
    void ShutdownImGui();

    VulkanContext m_context;
    Swapchain m_swapchain;

    VkSampleCountFlagBits m_sampleCount = VK_SAMPLE_COUNT_1_BIT;
    // 用户请求的 MSAA 状态（与 m_sampleCount 分开，避免硬件不支持时反复重建）。
    bool m_msaaRequested = true;
    bool m_samplerAnisotropy = false;
    float m_maxAnisotropy = 1.0f;

    // 渲染通道
    VkRenderPass m_sceneRenderPass = VK_NULL_HANDLE;
    VkRenderPass m_tonemapRenderPass = VK_NULL_HANDLE;
    VkRenderPass m_shadowRenderPass = VK_NULL_HANDLE;
    VkRenderPass m_postRenderPass = VK_NULL_HANDLE;
    VkRenderPass m_uiRenderPass = VK_NULL_HANDLE;
    VkRenderPass m_luminanceRenderPass = VK_NULL_HANDLE;
    // 混合延迟：G-Buffer、全屏光照、透明叠加三个通道。
    VkRenderPass m_gbufferRenderPass = VK_NULL_HANDLE;
    VkRenderPass m_deferredLightRenderPass = VK_NULL_HANDLE;
    VkRenderPass m_deferredOverlayRenderPass = VK_NULL_HANDLE;
    // 平面反射通道：半分辨率 HDR + 深度，结束布局转为可采样。
    VkRenderPass m_reflectionRenderPass = VK_NULL_HANDLE;
    // 加权混合 OIT：subpass 0 累积透明，subpass 1 合成到 HDR 解决纹理。
    VkRenderPass m_oitRenderPass = VK_NULL_HANDLE;
    VkPipeline m_reflectionPipeline = VK_NULL_HANDLE;
    // 反射通道的天空盒：镜像相机看到的天空也参与倒影。
    VkPipeline m_reflectionSkyPipeline = VK_NULL_HANDLE;
    // 延迟贴花：读场景深度，把贴花反照率混合回 G-Buffer 颜色附件。
    VkRenderPass m_decalRenderPass = VK_NULL_HANDLE;
    VkPipeline m_decalPipeline = VK_NULL_HANDLE;
    VkPipelineLayout m_decalPipelineLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout m_decalSetLayout = VK_NULL_HANDLE; // set 2：场景深度
    // OIT 合成：set 0 为累积 / 透射率两个 subpass input。
    VkDescriptorSetLayout m_oitSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool m_oitPool = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> m_oitInputSets;
    VkPipelineLayout m_oitPipelineLayout = VK_NULL_HANDLE;
    VkDescriptorPool m_decalPool = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> m_decalSets;
    std::vector<VkFramebuffer> m_decalFramebuffers;
    // 遮挡剔除用的低分辨率深度预通道（无颜色附件）。
    VkRenderPass m_occlusionRenderPass = VK_NULL_HANDLE;

    // 描述符
    VkDescriptorSetLayout m_sceneSetLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout m_materialSetLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout m_tonemapSetLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout m_postSetLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout m_ssaoSetLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout m_ssrSetLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout m_ssgiSetLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout m_aaSetLayout = VK_NULL_HANDLE;
    // 延迟光照采样 G-Buffer：反照率、法线、自发光、深度。
    VkDescriptorSetLayout m_gbufferSetLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_meshPipelineLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_skyPipelineLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_shadowPipelineLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_tonemapPipelineLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_bloomPipelineLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_ssaoPipelineLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_ssrPipelineLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_ssgiPipelineLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_aaPipelineLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_deferredPipelineLayout = VK_NULL_HANDLE;

    VkDescriptorPool m_scenePool = VK_NULL_HANDLE;
    // Bindless 材质：一个全局描述符集（贴图数组 + 材质存储缓冲），所有绘制共享。
    VkDescriptorPool m_bindlessPool = VK_NULL_HANDLE;
    VkDescriptorSet m_bindlessMaterialSet = VK_NULL_HANDLE;
    GpuBuffer m_bindlessMaterialBuffer;
    void* m_bindlessMaterialMapped = nullptr;
    // 未使用的贴图槽统一填白，避免着色器索引到未写入的描述符。
    GpuTexture m_bindlessWhiteTexture;
    VkDescriptorPool m_tonemapPool = VK_NULL_HANDLE;
    VkDescriptorPool m_postPool = VK_NULL_HANDLE;
    VkDescriptorPool m_ssaoPool = VK_NULL_HANDLE;
    VkDescriptorPool m_ssrPool = VK_NULL_HANDLE;
    VkDescriptorPool m_ssgiPool = VK_NULL_HANDLE;
    // 平面反射：镜像相机场景描述符池（与主场景布局相同）。
    VkDescriptorPool m_reflectionPool = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> m_reflectionSceneSets;
    VkDescriptorPool m_aaPool = VK_NULL_HANDLE;
    VkDescriptorPool m_gbufferPool = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> m_sceneSets;
    std::vector<VkDescriptorSet> m_tonemapSets;
    std::vector<VkDescriptorSet> m_brightInputSets;
    std::vector<VkDescriptorSet> m_bloomDown1InputSets; // 采样半分辨率亮部
    std::vector<VkDescriptorSet> m_bloomDown2InputSets; // 采样四分之一分辨率
    std::vector<VkDescriptorSet> m_bloomUp1InputSets;   // 采样八分之一分辨率
    std::vector<VkDescriptorSet> m_ssaoSets;
    std::vector<VkDescriptorSet> m_ssrSets;
    std::vector<VkDescriptorSet> m_ssgiSets;
    std::vector<VkDescriptorSet> m_aaSets;
    std::vector<VkDescriptorSet> m_gbufferSets;

    // 管线
    VkPipeline m_meshPipeline = VK_NULL_HANDLE;
    // 跨会话复用的管线缓存（磁盘位于 .vke_cache/pipeline.cache）。
    VkPipelineCache m_pipelineCache = VK_NULL_HANDLE;
    std::filesystem::path m_pipelineCachePath;
    VkPipeline m_meshDoubleSidedPipeline = VK_NULL_HANDLE;
    VkPipeline m_transparentPipeline = VK_NULL_HANDLE;
    VkPipeline m_wireframePipeline = VK_NULL_HANDLE;
    VkPipeline m_skyPipeline = VK_NULL_HANDLE;
    VkPipeline m_shadowPipeline = VK_NULL_HANDLE;
    VkPipeline m_tonemapPipeline = VK_NULL_HANDLE;
    VkPipeline m_brightPipeline = VK_NULL_HANDLE;
    VkPipeline m_bloomDownPipeline = VK_NULL_HANDLE;
    VkPipeline m_bloomUpPipeline = VK_NULL_HANDLE;
    VkPipeline m_ssaoPipeline = VK_NULL_HANDLE;
    VkPipeline m_ssaoBlurPipeline = VK_NULL_HANDLE;
    VkPipeline m_ssrPipeline = VK_NULL_HANDLE;
    VkPipeline m_ssgiPipeline = VK_NULL_HANDLE;
    VkPipeline m_fxaaPipeline = VK_NULL_HANDLE;
    VkPipeline m_taaPipeline = VK_NULL_HANDLE;
    VkPipeline m_luminancePipeline = VK_NULL_HANDLE;
    VkPipeline m_gbufferPipeline = VK_NULL_HANDLE;
    VkPipeline m_gbufferDoubleSidedPipeline = VK_NULL_HANDLE;
    VkPipeline m_deferredLightPipeline = VK_NULL_HANDLE;
    VkPipeline m_deferredTransparentPipeline = VK_NULL_HANDLE;
    // 地面网格：前向场景通道与延迟透明叠加通道各一份。
    VkPipeline m_gridPipeline = VK_NULL_HANDLE;
    VkPipeline m_deferredGridPipeline = VK_NULL_HANDLE;
    // 遮挡剔除深度预通道管线（复用网格管线布局，仅写深度）。
    VkPipeline m_occlusionPipeline = VK_NULL_HANDLE;
    // OIT：透明累积管线与全屏合成管线。
    VkPipeline m_oitPipeline = VK_NULL_HANDLE;
    VkPipeline m_oitResolvePipeline = VK_NULL_HANDLE;

    std::vector<VkFramebuffer> m_uiFramebuffers;
    VkExtent2D m_viewportExtent{1280, 720};
    // 面板尺寸变化先挂起，等下一帧资源重建成功后再切换，避免同帧“新视口 + 旧附件”。
    VkExtent2D m_pendingViewportExtent{1280, 720};
    bool m_viewportDirty = false;
    // 暂停渲染：只录制 UI 通道。
    bool m_renderPaused = false;
    // 窗口尺寸变化标记：DrawFrame 开头据此立即重建交换链。
    bool m_resizePending = false;
    // 交换链重建后的首帧只清屏，规避部分驱动在新交换链上首帧绘制异常。
    uint32_t m_postResizeWarmupFrames = 0;
    // 上一帧是否刚重建过交换链，用于区分“连续拖动缩放”和“单次缩放”。
    bool m_recreatedLastFrame = false;

    // 通过视锥 / 遮挡 / LOD 选择后的可见实例：对象索引 + 实际使用的网格索引。
    struct VisibleInstance {
        uint32_t objectIndex = 0;
        uint32_t meshIndex = 0;
    };

    // 场景数据
    std::vector<GpuMesh> m_meshes;
    std::vector<GpuMaterial> m_materials;
    std::vector<MaterialData> m_pendingMaterials;
    std::vector<SceneObjectDesc> m_drawInstances;
    // 每个基础网格对应的 3 级 LOD 网格索引（LOD0 为原始网格）。
    std::vector<std::array<uint32_t, 3>> m_meshLods;
    // 程序化基本几何体的网格索引缓存（立方体 / 球体 / 平面）。
    std::array<uint32_t, 3> m_primitiveMeshCache = {kInvalidMesh, kInvalidMesh, kInvalidMesh};
    std::vector<VisibleInstance> m_visibleInstances;
    // 实验性 BLAS/TLAS 加速结构（仅光追扩展启用时工作）。
    AccelerationStructure m_accelerationStructure;
    bool m_asDirty = false;
    // 网格几何变化时才需要重建 BLAS；仅实例变换变化只需重建 TLAS。
    bool m_blasDirty = true;
    // 实验性光追预览管线与每帧输出纹理。
    RayTracingPass m_rayTracingPass;
    std::vector<VkDescriptorSet> m_rtTextureIds;
    // 路径追踪渐进累积状态：相机或场景变化时清零。
    uint32_t m_ptSampleCount = 0;
    int m_rtLastMode = -1;
    glm::mat4 m_rtLastInverseVP{0.0f};
    uint32_t m_visibleInstanceCount = 0;
    // 遮挡剔除资源：每帧槽一张低分辨率深度图 + 主机可见回读缓冲。
    std::vector<VkImage> m_occlusionDepthImages;
    std::vector<VkDeviceMemory> m_occlusionDepthMemories;
    std::vector<VkImageView> m_occlusionDepthViews;
    std::vector<VkFramebuffer> m_occlusionFramebuffers;
    std::vector<GpuBuffer> m_occlusionReadbackBuffers;
    std::vector<void*> m_occlusionReadbackMapped;
    // 记录该帧槽深度时使用的视图投影矩阵，用于判断相机是否静止。
    std::vector<glm::mat4> m_occlusionSlotViewProjection;
    bool m_occlusionDataValid[kMaxFramesInFlight] = {false, false};
    uint32_t m_occlusionWidth = 0;
    uint32_t m_occlusionHeight = 0;
    uint32_t m_occlusionCulledCount = 0;
    uint32_t m_drawCallCount = 0;
    uint32_t m_triangleCount = 0;
    VkSampler m_textureSampler = VK_NULL_HANDLE;
    VkSampler m_hdrSampler = VK_NULL_HANDLE;
    VkSampler m_cubeSampler = VK_NULL_HANDLE;
    VkSampler m_lutSampler = VK_NULL_HANDLE;
    VkSampler m_postSampler = VK_NULL_HANDLE;
    VkSampler m_depthSampler = VK_NULL_HANDLE;
    std::unordered_map<std::string, EditorTexture> m_assetPreviews;

    VkRenderPass m_bloomUpRenderPass = VK_NULL_HANDLE;

    // 预过滤 IBL 资源
    GpuTexture m_irradianceTexture;
    GpuTexture m_prefilteredTexture;
    GpuTexture m_brdfTexture;
    float m_prefilterMaxLod = 0.0f;

    std::vector<GpuBuffer> m_sceneUniformBuffers;
    std::vector<void*> m_sceneUniformMapped;
    // 平面反射专用场景 UBO：只替换镜像视图投影与相机位置，其余光照数据与主相机一致。
    std::vector<GpuBuffer> m_reflectionUniformBuffers;
    std::vector<void*> m_reflectionUniformMapped;
    // 平面反射渲染目标（半分辨率）。
    std::vector<GpuTexture> m_planarReflectionTextures;
    std::vector<VkImage> m_planarReflectionDepthImages;
    std::vector<VkDeviceMemory> m_planarReflectionDepthMemories;
    std::vector<VkImageView> m_planarReflectionDepthViews;
    std::vector<VkFramebuffer> m_planarReflectionFramebuffers;
    // 每帧实例矩阵存储缓冲（SSBO，按 gl_InstanceIndex 索引）。
    std::vector<GpuBuffer> m_instanceBuffers;
    std::vector<void*> m_instanceMapped;
    // Clustered 光照缓冲（每帧槽一份）。
    std::vector<LightDesc> m_lights;
    std::vector<GpuBuffer> m_lightBuffers;
    std::vector<void*> m_lightMapped;
    std::vector<GpuBuffer> m_clusterCountBuffers;
    std::vector<void*> m_clusterCountMapped;
    std::vector<GpuBuffer> m_clusterIndexBuffers;
    std::vector<void*> m_clusterIndexMapped;
    // GPU 聚簇：compute 管线、描述符与专用命令资源。
    VkDescriptorSetLayout m_clusterSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool m_clusterPool = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> m_clusterSets;
    VkPipelineLayout m_clusterPipelineLayout = VK_NULL_HANDLE;
    VkPipeline m_clusterPipeline = VK_NULL_HANDLE;
    VkCommandPool m_computeCommandPool = VK_NULL_HANDLE;
    std::vector<VkCommandBuffer> m_computeCommandBuffers;
    // compute → graphics 的跨队列信号量（每帧槽一个）。
    std::vector<VkSemaphore> m_computeFinished;
    bool m_clusterGpuActive = false;
    bool m_asyncComputeActive = false;
    // GPU-driven 剔除：实例输入、每组合批计数、间接绘制命令，每帧槽一份。
    std::vector<GpuBuffer> m_gpuInstanceInputBuffers;
    std::vector<void*> m_gpuInstanceInputMapped;
    std::vector<GpuBuffer> m_gpuGroupCountBuffers;
    std::vector<GpuBuffer> m_gpuIndirectBuffers;
    std::vector<void*> m_gpuIndirectMapped;
    VkDescriptorSetLayout m_cullSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool m_cullPool = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> m_cullSets;
    VkPipelineLayout m_cullPipelineLayout = VK_NULL_HANDLE;
    VkPipeline m_cullPipeline = VK_NULL_HANDLE;
    // 虚拟纹理状态（源数据在材质创建时选定）。
    VirtualTextureState m_vt;
    VkDescriptorSetLayout m_shadowInstanceSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool m_shadowInstancePool = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> m_shadowInstanceSets;
    // 阴影与场景主通道（各自持有剔除/合批缓存）。
    ShadowPass m_shadowPass;
    ScenePass m_scenePass;
    DeferredPass m_deferredPass;
    PostChain m_postChain;
    // 当前是否处于混合延迟路径（G-Buffer 资源已建立）。
    bool m_deferredActive = false;

    // 命令与同步
    VkCommandPool m_commandPool = VK_NULL_HANDLE;
    std::vector<VkCommandBuffer> m_commandBuffers;
    std::vector<VkSemaphore> m_imageAvailable;
    std::vector<VkSemaphore> m_renderFinished;
    std::vector<VkFence> m_inFlightFences;
    VkQueryPool m_queryPool = VK_NULL_HANDLE;

    // ImGui
    bool m_imguiInitialized = false;
    HWND m_hwnd = nullptr;

    std::filesystem::path m_assetDir;
    // 资产数据库：GUID 与路径的稳定映射，场景/材质通过 GUID 引用资产。
    AssetDatabase m_assets;
    // 导入缓存：源文件解析结果（模型/纹理）的磁盘缓存，按 GUID + 版本命中。
    AssetImportCache m_importCache;
    // 异步资产加载线程状态。
    std::thread m_assetThread;
    std::mutex m_assetMutex;
    std::condition_variable m_assetCv;
    std::deque<ModelLoadRequest> m_assetRequests;
    std::vector<ModelLoadResult> m_assetResults;
    bool m_assetStop = false;
    std::atomic<uint64_t> m_assetNextId{1};
    std::atomic<uint64_t> m_assetPendingId{0};
    // 上次资产热重载轮询时间（秒），避免每帧 stat 文件。
    double m_lastAssetCheckTime = 0.0;
    // 当前场景对应的模型文件路径（场景序列化时记录，用于重新加载）。
    std::filesystem::path m_loadedModelPath;
    // 当前 HDR 环境贴图路径（空表示程序化天空）。
    std::filesystem::path m_loadedEnvironmentPath;
    bool m_textureCompressionSupported = false;
    DebugSettings m_settings;
    VkFormat m_swapchainFormat = VK_FORMAT_UNDEFINED;
    VkPhysicalDeviceMemoryProperties m_memoryProperties{};

    uint32_t m_frameIndex = 0;
    // 截图回归：在指定帧把交换链图像回读到主机并写成 PPM。
    std::filesystem::path m_capturePath;
    bool m_capturePending = false;
    uint64_t m_frameCounter = 0;
    GpuBuffer m_captureBuffer;
    VkDeviceSize m_captureBufferSize = 0;
    uint32_t m_width = 0;
    uint32_t m_height = 0;
    float m_gpuFrameMs = 0.0f;
    // 每帧写入 kGpuPassCount + 1 个时间戳（起始 + 每个通道结束）。
    static constexpr uint32_t kTimestampCount = static_cast<uint32_t>(kGpuPassCount) + 1;
    float m_passTimesMs[kGpuPassCount] = {};

    bool m_pipelinesReady = false;

    // 着色器热重载
    std::vector<std::filesystem::file_time_type> m_shaderTimestamps;
    bool m_shaderTimestampsValid = false;
    std::chrono::steady_clock::time_point m_lastShaderCheck{};
};

} // namespace vke
