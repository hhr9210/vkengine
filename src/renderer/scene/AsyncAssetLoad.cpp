#include "renderer/Renderer.h"

#include "core/Log.h"

#include <utility>

namespace vke {

// 异步模型加载：工作线程只做 CPU 解析（含导入缓存读写），
// Vulkan 资源创建与场景替换全部回到主线程执行。

bool Renderer::LoadModelFromFileAsync(const std::filesystem::path& path,
                                      std::function<void(bool)> onComplete) {
    const AssetGuid guid = m_assets.Ensure(path);
    const AssetRecord* record = m_assets.Record(guid);
    if (record == nullptr) {
        VKE_ERROR("异步加载无法登记资产: %s", path.generic_string().c_str());
        return false;
    }

    ModelLoadRequest request;
    request.id = m_assetNextId.fetch_add(1);
    request.path = path;
    request.guid = guid;
    request.revision = record->revision;
    request.callback = std::move(onComplete);
    const uint64_t requestId = request.id;

    {
        std::lock_guard<std::mutex> lock(m_assetMutex);
        if (m_assetStop) {
            return false;
        }
        m_assetRequests.push_back(std::move(request));
    }
    // 最新请求 ID 决定哪个结果会被应用；旧结果自动丢弃。
    m_assetPendingId.store(requestId);
    m_assetCv.notify_one();
    VKE_LOG("开始异步加载模型: %s", path.generic_string().c_str());
    return true;
}

void Renderer::StartAssetWorker() {
    if (m_assetThread.joinable()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(m_assetMutex);
        m_assetStop = false;
    }
    m_assetThread = std::thread(&Renderer::AssetWorkerLoop, this);
}

void Renderer::StopAssetWorker() {
    {
        std::lock_guard<std::mutex> lock(m_assetMutex);
        m_assetStop = true;
        m_assetRequests.clear();
    }
    m_assetCv.notify_all();
    if (m_assetThread.joinable()) {
        m_assetThread.join();
    }
    std::lock_guard<std::mutex> lock(m_assetMutex);
    m_assetResults.clear();
    m_assetPendingId.store(0);
}

void Renderer::AssetWorkerLoop() {
    for (;;) {
        ModelLoadRequest request;
        {
            std::unique_lock<std::mutex> lock(m_assetMutex);
            m_assetCv.wait(lock, [this] { return m_assetStop || !m_assetRequests.empty(); });
            if (m_assetStop && m_assetRequests.empty()) {
                return;
            }
            request = std::move(m_assetRequests.front());
            m_assetRequests.pop_front();
        }

        ModelLoadResult result;
        result.id = request.id;
        result.path = request.path;
        result.callback = std::move(request.callback);
        result.success = LoadModelDataFromFile(request.path, request.guid, request.revision,
                                               result.model);
        {
            std::lock_guard<std::mutex> lock(m_assetMutex);
            m_assetResults.push_back(std::move(result));
        }
    }
}

void Renderer::PumpAssetLoads() {
    std::vector<ModelLoadResult> results;
    {
        std::lock_guard<std::mutex> lock(m_assetMutex);
        results.swap(m_assetResults);
    }
    for (ModelLoadResult& result : results) {
        if (result.id != m_assetPendingId.load()) {
            // 已被更新的请求取代：不应用，仅通知调用方未生效。
            if (result.callback) {
                result.callback(false);
            }
            continue;
        }

        bool applied = false;
        if (result.success) {
            applied = ApplyLoadedModel(result.path, std::move(result.model));
        }
        m_assetPendingId.store(0);
        if (!applied) {
            VKE_ERROR("异步模型加载失败: %s", result.path.generic_string().c_str());
        }
        if (result.callback) {
            result.callback(applied);
        }
    }
}

void Renderer::CheckAssetHotReload() {
    // 只轮询贴图：模型/场景重载会覆盖编辑器状态，暂不在热重载范围内。
    std::vector<AssetGuid> changed;
    for (const AssetRecord& record : m_assets.Records()) {
        if (record.type != "texture") {
            continue;
        }
        if (m_assets.RefreshRevision(record.guid)) {
            changed.push_back(record.guid);
        }
    }
    if (changed.empty()) {
        return;
    }

    for (AssetGuid guid : changed) {
        const AssetRecord* record = m_assets.Record(guid);
        if (record == nullptr) {
            continue;
        }
        const std::filesystem::path path = m_assets.AbsolutePath(*record);
        for (size_t materialIndex = 0; materialIndex < m_materials.size(); ++materialIndex) {
            for (int slot = 0; slot < 3; ++slot) {
                if (m_materials[materialIndex].textureGuids[slot] != guid) {
                    continue;
                }
                if (SetMaterialTexture(materialIndex, slot, path)) {
                    VKE_LOG("热重载贴图: %s（材质 %zu / 槽 %d）", path.filename().string().c_str(),
                            materialIndex, slot);
                }
            }
        }
    }
    m_assets.Save();
}

} // namespace vke
