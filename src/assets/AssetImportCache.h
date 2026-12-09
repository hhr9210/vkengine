#pragma once

#include "assets/AssetDatabase.h"
#include "scene/Types.h"

#include <cstdint>
#include <filesystem>

namespace vke {

// 资产导入缓存：把源文件解析后的运行时数据（模型网格 / 解码纹理）落盘，
// 下次加载同版本资产时直接读取，跳过 glTF/Assimp 解析与图片解码。
// 缓存键 = GUID + 源文件版本（大小 + 修改时间）。
class AssetImportCache {
public:
    bool Initialize(const std::filesystem::path& cacheRoot);

    bool LoadModel(AssetGuid guid, const AssetRevision& revision, ModelData& out);
    bool SaveModel(AssetGuid guid, const AssetRevision& revision, const ModelData& model);

    bool LoadTexture(AssetGuid guid, const AssetRevision& revision, TextureData& out);
    bool SaveTexture(AssetGuid guid, const AssetRevision& revision, const TextureData& texture);

    // 删除过期版本（同一 GUID 在同一类别下只保留当前 revision）。
    void Prune(const char* kind, AssetGuid guid, const AssetRevision& keep);

private:
    std::filesystem::path EntryPath(const char* kind, AssetGuid guid,
                                    const AssetRevision& revision) const;

    std::filesystem::path m_root;
};

} // namespace vke
