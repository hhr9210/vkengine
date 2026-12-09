#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

namespace vke {

// 资产唯一标识：0 表示无效。使用随机 64 位值，持久化后保持稳定。
using AssetGuid = uint64_t;
constexpr AssetGuid kInvalidAssetGuid = 0;

std::string GuidToString(AssetGuid guid);
AssetGuid GuidFromString(const std::string& text);

// 资产版本：源文件大小 + 最后写入时间。任一变化即视为需要重新导入。
struct AssetRevision {
    uint64_t size = 0;
    uint64_t modified = 0;

    bool operator==(const AssetRevision& other) const {
        return size == other.size && modified == other.modified;
    }
    bool operator!=(const AssetRevision& other) const { return !(*this == other); }
};

struct AssetRecord {
    AssetGuid guid = kInvalidAssetGuid;
    std::string path;   // 相对资产根目录的正斜杠小写路径
    std::string type;   // model / texture / scene / other
    AssetRevision revision;
};

// 资产数据库：维护 GUID 与资产路径的双向映射，并持久化到资产根目录。
// 场景、材质等引用资产时保存 GUID，路径变化不再打断引用。
class AssetDatabase {
public:
    bool Initialize(const std::filesystem::path& assetRoot);

    const std::filesystem::path& Root() const { return m_root; }
    size_t Count() const { return m_records.size(); }
    bool Dirty() const { return m_dirty; }

    // 登记资产：已存在则刷新版本并返回原 GUID，否则分配新 GUID。
    AssetGuid Ensure(const std::filesystem::path& path);
    // 只查询，不创建。
    AssetGuid Find(const std::filesystem::path& path) const;
    // GUID 对应的相对路径；未找到返回空路径。
    std::filesystem::path Resolve(AssetGuid guid) const;
    const AssetRecord* Record(AssetGuid guid) const;
    const std::vector<AssetRecord>& Records() const { return m_ordered; }

    // 资产根 + 相对路径，得到可直接打开的文件路径。
    std::filesystem::path AbsolutePath(const AssetRecord& record) const;
    // 规范化：相对资产根、正斜杠、小写。资产根之外的路径保留绝对形式。
    std::filesystem::path Normalize(const std::filesystem::path& path) const;

    // 重新读取源文件版本；返回 true 表示版本发生变化（热重载信号）。
    bool RefreshRevision(AssetGuid guid);
    // 把 GUID 绑定到新路径（重命名/移动时沿用原 GUID）。
    bool Relocate(AssetGuid guid, const std::filesystem::path& path);

    bool Save();

private:
    AssetGuid AllocateGuid() const;
    static std::string GuessType(const std::filesystem::path& path);
    static AssetRevision ReadRevision(const std::filesystem::path& absolutePath);

    std::filesystem::path m_root;
    std::filesystem::path m_dbPath;
    std::unordered_map<AssetGuid, AssetRecord> m_records;
    std::unordered_map<std::string, AssetGuid> m_pathToGuid;
    // 稳定顺序，便于持久化与遍历（热重载按导入顺序处理）。
    std::vector<AssetRecord> m_ordered;
    bool m_dirty = false;
};

} // namespace vke
