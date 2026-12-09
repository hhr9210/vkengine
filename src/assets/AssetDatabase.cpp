#include "assets/AssetDatabase.h"

#include "core/Log.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <limits>
#include <random>
#include <system_error>

namespace vke {
namespace {

std::string ToLowerCopy(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

std::filesystem::path CanonicalOrNormal(const std::filesystem::path& path) {
    std::error_code error;
    std::filesystem::path canonical = std::filesystem::weakly_canonical(path, error);
    if (error) {
        return path.lexically_normal();
    }
    return canonical;
}

} // namespace

std::string GuidToString(AssetGuid guid) {
    char buffer[17] = {};
    std::snprintf(buffer, sizeof(buffer), "%016llx",
                  static_cast<unsigned long long>(guid));
    return std::string(buffer);
}

AssetGuid GuidFromString(const std::string& text) {
    if (text.empty()) {
        return kInvalidAssetGuid;
    }
    try {
        return static_cast<AssetGuid>(std::stoull(text, nullptr, 16));
    } catch (...) {
        return kInvalidAssetGuid;
    }
}

bool AssetDatabase::Initialize(const std::filesystem::path& assetRoot) {
    std::error_code error;
    std::filesystem::path absolute = std::filesystem::absolute(assetRoot, error);
    if (error) {
        absolute = assetRoot;
    }
    m_root = CanonicalOrNormal(absolute);
    m_dbPath = m_root / ".vke_assets.json";
    m_records.clear();
    m_pathToGuid.clear();
    m_ordered.clear();
    m_dirty = false;

    if (!std::filesystem::exists(m_dbPath)) {
        VKE_LOG("资产数据库: 首次使用，将在保存场景时写入 %s", m_dbPath.generic_string().c_str());
        return true;
    }

    std::ifstream file(m_dbPath, std::ios::in | std::ios::binary);
    if (!file.is_open()) {
        VKE_ERROR("资产数据库无法打开: %s", m_dbPath.generic_string().c_str());
        return false;
    }

    nlohmann::json root;
    try {
        file >> root;
    } catch (const std::exception& exception) {
        VKE_ERROR("资产数据库解析失败: %s (%s)", m_dbPath.generic_string().c_str(),
                  exception.what());
        return false;
    }

    if (root.contains("assets") && root["assets"].is_array()) {
        for (const auto& entry : root["assets"]) {
            AssetRecord record;
            record.guid = GuidFromString(entry.value("guid", std::string()));
            record.path = ToLowerCopy(entry.value("path", std::string()));
            record.type = entry.value("type", std::string());
            record.revision.size = entry.value("size", 0ULL);
            record.revision.modified = entry.value("modified", 0ULL);
            if (record.guid == kInvalidAssetGuid || record.path.empty() ||
                m_records.count(record.guid) != 0 || m_pathToGuid.count(record.path) != 0) {
                continue;
            }
            m_pathToGuid[record.path] = record.guid;
            m_records[record.guid] = record;
            m_ordered.push_back(std::move(record));
        }
    }
    VKE_LOG("资产数据库: 已加载 %zu 条记录 (%s)", m_records.size(),
            m_dbPath.generic_string().c_str());
    return true;
}

AssetGuid AssetDatabase::AllocateGuid() const {
    static std::mt19937_64 generator(std::random_device{}());
    std::uniform_int_distribution<uint64_t> distribution(
        1, std::numeric_limits<uint64_t>::max());
    AssetGuid guid = distribution(generator);
    while (m_records.count(guid) != 0) {
        guid = distribution(generator);
    }
    return guid;
}

std::string AssetDatabase::GuessType(const std::filesystem::path& path) {
    static const char* kModelExtensions[] = {".gltf", ".glb", ".obj", ".fbx",
                                             ".dae",  ".3ds", ".zip"};
    static const char* kTextureExtensions[] = {".png", ".jpg", ".jpeg", ".bmp",
                                               ".tga", ".hdr", ".ktx", ".dds"};
    const std::string extension = ToLowerCopy(path.extension().string());
    for (const char* value : kModelExtensions) {
        if (extension == value) {
            return "model";
        }
    }
    for (const char* value : kTextureExtensions) {
        if (extension == value) {
            return "texture";
        }
    }
    if (extension == ".json" || extension == ".scene") {
        return "scene";
    }
    return "other";
}

AssetRevision AssetDatabase::ReadRevision(const std::filesystem::path& absolutePath) {
    AssetRevision revision;
    std::error_code error;
    revision.size = static_cast<uint64_t>(std::filesystem::file_size(absolutePath, error));
    if (error) {
        revision.size = 0;
        error.clear();
    }
    const auto writeTime = std::filesystem::last_write_time(absolutePath, error);
    if (!error) {
        revision.modified = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::seconds>(writeTime.time_since_epoch())
                .count());
    }
    return revision;
}

std::filesystem::path AssetDatabase::Normalize(const std::filesystem::path& path) const {
    if (path.empty()) {
        return {};
    }
    std::filesystem::path absolute = path;
    if (!absolute.is_absolute()) {
        std::error_code error;
        absolute = std::filesystem::absolute(path, error);
        if (error) {
            absolute = path;
        }
    }
    absolute = CanonicalOrNormal(absolute);

    std::filesystem::path relative = absolute.lexically_relative(m_root);
    const bool outsideRoot = relative.empty() ||
                             (relative.begin() != relative.end() && *relative.begin() == "..");
    if (outsideRoot) {
        relative = absolute;
    }
    const std::string text = ToLowerCopy(relative.lexically_normal().generic_string());
    return std::filesystem::path(text);
}

AssetGuid AssetDatabase::Ensure(const std::filesystem::path& path) {
    const std::filesystem::path normalized = Normalize(path);
    if (normalized.empty()) {
        return kInvalidAssetGuid;
    }
    const std::string key = normalized.generic_string();
    const auto existing = m_pathToGuid.find(key);
    if (existing != m_pathToGuid.end()) {
        const AssetGuid guid = existing->second;
        const AssetRecord* record = Record(guid);
        if (record != nullptr) {
            const AssetRevision revision = ReadRevision(AbsolutePath(*record));
            if (revision != record->revision) {
                for (AssetRecord& item : m_ordered) {
                    if (item.guid == guid) {
                        item.revision = revision;
                        break;
                    }
                }
                m_records[guid].revision = revision;
                m_dirty = true;
            }
        }
        return guid;
    }

    AssetRecord record;
    record.guid = AllocateGuid();
    record.path = key;
    record.type = GuessType(normalized);
    record.revision = ReadRevision(AbsolutePath(record));
    m_pathToGuid[key] = record.guid;
    m_records[record.guid] = record;
    m_ordered.push_back(record);
    m_dirty = true;
    return record.guid;
}

AssetGuid AssetDatabase::Find(const std::filesystem::path& path) const {
    const std::filesystem::path normalized = Normalize(path);
    if (normalized.empty()) {
        return kInvalidAssetGuid;
    }
    const auto found = m_pathToGuid.find(normalized.generic_string());
    return found == m_pathToGuid.end() ? kInvalidAssetGuid : found->second;
}

std::filesystem::path AssetDatabase::Resolve(AssetGuid guid) const {
    const auto found = m_records.find(guid);
    return found == m_records.end() ? std::filesystem::path() : std::filesystem::path(found->second.path);
}

const AssetRecord* AssetDatabase::Record(AssetGuid guid) const {
    const auto found = m_records.find(guid);
    return found == m_records.end() ? nullptr : &found->second;
}

std::filesystem::path AssetDatabase::AbsolutePath(const AssetRecord& record) const {
    if (record.path.empty()) {
        return {};
    }
    const std::filesystem::path relative(record.path);
    if (relative.is_absolute()) {
        return relative;
    }
    return m_root / relative;
}

bool AssetDatabase::RefreshRevision(AssetGuid guid) {
    for (AssetRecord& record : m_ordered) {
        if (record.guid != guid) {
            continue;
        }
        const AssetRevision revision = ReadRevision(AbsolutePath(record));
        if (revision == record.revision) {
            return false;
        }
        record.revision = revision;
        m_records[guid].revision = revision;
        m_dirty = true;
        return true;
    }
    return false;
}

bool AssetDatabase::Relocate(AssetGuid guid, const std::filesystem::path& path) {
    const auto found = m_records.find(guid);
    if (found == m_records.end()) {
        return false;
    }
    const std::filesystem::path normalized = Normalize(path);
    if (normalized.empty()) {
        return false;
    }
    const std::string key = normalized.generic_string();
    const auto collision = m_pathToGuid.find(key);
    if (collision != m_pathToGuid.end() && collision->second != guid) {
        return false;
    }
    m_pathToGuid.erase(found->second.path);
    found->second.path = key;
    found->second.type = GuessType(normalized);
    m_pathToGuid[key] = guid;
    for (AssetRecord& record : m_ordered) {
        if (record.guid == guid) {
            record = found->second;
            record.revision = ReadRevision(AbsolutePath(record));
            found->second.revision = record.revision;
            break;
        }
    }
    m_dirty = true;
    return true;
}

bool AssetDatabase::Save() {
    if (!m_dirty) {
        return true;
    }
    std::error_code error;
    std::filesystem::create_directories(m_root, error);

    nlohmann::json root;
    root["version"] = 1;
    nlohmann::json assets = nlohmann::json::array();
    for (const AssetRecord& record : m_ordered) {
        nlohmann::json entry;
        entry["guid"] = GuidToString(record.guid);
        entry["path"] = record.path;
        entry["type"] = record.type;
        entry["size"] = record.revision.size;
        entry["modified"] = record.revision.modified;
        assets.push_back(std::move(entry));
    }
    root["assets"] = std::move(assets);

    // 先写临时文件再替换，避免写入中断损坏数据库。
    const std::filesystem::path temporary = m_dbPath.string() + ".tmp";
    {
        std::ofstream file(temporary, std::ios::out | std::ios::trunc | std::ios::binary);
        if (!file.is_open()) {
            VKE_ERROR("资产数据库写入失败: %s", temporary.generic_string().c_str());
            return false;
        }
        file << root.dump(2);
        if (!file.good()) {
            VKE_ERROR("资产数据库写入失败: %s", temporary.generic_string().c_str());
            return false;
        }
    }
    std::filesystem::rename(temporary, m_dbPath, error);
    if (error) {
        std::filesystem::remove(m_dbPath, error);
        error.clear();
        std::filesystem::rename(temporary, m_dbPath, error);
        if (error) {
            VKE_ERROR("资产数据库替换失败: %s", m_dbPath.generic_string().c_str());
            return false;
        }
    }
    m_dirty = false;
    return true;
}

} // namespace vke
