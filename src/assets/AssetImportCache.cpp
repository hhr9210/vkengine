#include "assets/AssetImportCache.h"

#include "core/Log.h"

#include <cstdio>
#include <fstream>
#include <type_traits>
#include <utility>
#include <vector>

namespace vke {
namespace {

constexpr uint32_t kModelMagic = 0x4D454B56;   // "VKEM"
constexpr uint32_t kTextureMagic = 0x54454B56; // "VKET"
constexpr uint32_t kModelVersion = 1;
constexpr uint32_t kTextureVersion = 1;
// 防御损坏/恶意缓存导致的超大分配。
constexpr uint32_t kMaxElements = 4u * 1024u * 1024u;
constexpr uint32_t kMaxTextureBytes = 512u * 1024u * 1024u;

static_assert(std::is_trivially_copyable<ModelVertex>::value,
              "模型顶点必须是可直接写入缓存的 POD 类型");

template <typename T>
bool WritePod(std::ostream& stream, const T& value) {
    stream.write(reinterpret_cast<const char*>(&value), sizeof(T));
    return stream.good();
}

template <typename T>
bool ReadPod(std::istream& stream, T& value) {
    stream.read(reinterpret_cast<char*>(&value), sizeof(T));
    return stream.good();
}

bool WriteString(std::ostream& stream, const std::string& value) {
    const uint32_t size = static_cast<uint32_t>(value.size());
    if (!WritePod(stream, size)) {
        return false;
    }
    stream.write(value.data(), size);
    return stream.good();
}

bool ReadString(std::istream& stream, std::string& value) {
    uint32_t size = 0;
    if (!ReadPod(stream, size) || size > kMaxElements) {
        return false;
    }
    value.resize(size);
    if (size > 0) {
        stream.read(value.data(), size);
    }
    return stream.good();
}

bool WriteTexture(std::ostream& stream, const TextureData& texture) {
    const uint32_t dataSize = static_cast<uint32_t>(texture.rgba.size());
    if (!WritePod(stream, texture.width) || !WritePod(stream, texture.height) ||
        !WritePod(stream, dataSize)) {
        return false;
    }
    if (dataSize > 0) {
        stream.write(reinterpret_cast<const char*>(texture.rgba.data()), dataSize);
    }
    return stream.good();
}

bool ReadTexture(std::istream& stream, TextureData& texture) {
    uint32_t dataSize = 0;
    if (!ReadPod(stream, texture.width) || !ReadPod(stream, texture.height) ||
        !ReadPod(stream, dataSize)) {
        return false;
    }
    if (dataSize > kMaxTextureBytes ||
        (texture.width > 0 && texture.height > 0 &&
         static_cast<uint64_t>(texture.width) * texture.height * 4 > kMaxTextureBytes)) {
        return false;
    }
    texture.rgba.resize(dataSize);
    if (dataSize > 0) {
        stream.read(reinterpret_cast<char*>(texture.rgba.data()), dataSize);
    }
    return stream.good();
}

bool WriteMaterial(std::ostream& stream, const MaterialData& material) {
    if (!WriteString(stream, material.name) ||
        !WritePod(stream, material.baseColorFactor) ||
        !WritePod(stream, material.emissiveFactor) || !WritePod(stream, material.metallic) ||
        !WritePod(stream, material.roughness) || !WritePod(stream, material.shadingModel) ||
        !WritePod(stream, material.clearcoatRoughness) ||
        !WritePod(stream, material.anisotropy) ||
        !WritePod(stream, material.anisotropyAngle) ||
        !WritePod(stream, material.sheenStrength) || !WritePod(stream, material.sheenColor) ||
        !WritePod(stream, material.sssStrength) || !WritePod(stream, material.alphaMode) ||
        !WritePod(stream, material.alphaCutoff) || !WritePod(stream, material.doubleSided) ||
        !WritePod(stream, material.outlineThickness) || !WritePod(stream, material.outlineColor) ||
        !WritePod(stream, material.heightScale) ||
        !WritePod(stream, material.planarReflection)) {
        return false;
    }
    return WriteTexture(stream, material.baseColorTexture) &&
           WriteTexture(stream, material.metallicRoughnessTexture) &&
           WriteTexture(stream, material.normalTexture);
}

bool ReadMaterial(std::istream& stream, MaterialData& material) {
    if (!ReadString(stream, material.name) ||
        !ReadPod(stream, material.baseColorFactor) ||
        !ReadPod(stream, material.emissiveFactor) || !ReadPod(stream, material.metallic) ||
        !ReadPod(stream, material.roughness) || !ReadPod(stream, material.shadingModel) ||
        !ReadPod(stream, material.clearcoatRoughness) ||
        !ReadPod(stream, material.anisotropy) ||
        !ReadPod(stream, material.anisotropyAngle) ||
        !ReadPod(stream, material.sheenStrength) || !ReadPod(stream, material.sheenColor) ||
        !ReadPod(stream, material.sssStrength) || !ReadPod(stream, material.alphaMode) ||
        !ReadPod(stream, material.alphaCutoff) || !ReadPod(stream, material.doubleSided) ||
        !ReadPod(stream, material.outlineThickness) || !ReadPod(stream, material.outlineColor) ||
        !ReadPod(stream, material.heightScale) ||
        !ReadPod(stream, material.planarReflection)) {
        return false;
    }
    return ReadTexture(stream, material.baseColorTexture) &&
           ReadTexture(stream, material.metallicRoughnessTexture) &&
           ReadTexture(stream, material.normalTexture);
}

} // namespace

bool AssetImportCache::Initialize(const std::filesystem::path& cacheRoot) {
    m_root = cacheRoot;
    std::error_code error;
    std::filesystem::create_directories(m_root, error);
    if (error) {
        VKE_ERROR("导入缓存目录创建失败: %s", m_root.generic_string().c_str());
        return false;
    }
    return true;
}

std::filesystem::path AssetImportCache::EntryPath(const char* kind, AssetGuid guid,
                                                  const AssetRevision& revision) const {
    char name[96] = {};
    std::snprintf(name, sizeof(name), "%s_%016llx_%llu_%llu.bin", kind,
                  static_cast<unsigned long long>(guid),
                  static_cast<unsigned long long>(revision.size),
                  static_cast<unsigned long long>(revision.modified));
    return m_root / name;
}

void AssetImportCache::Prune(const char* kind, AssetGuid guid,
                             const AssetRevision& keep) {
    const std::string prefix = std::string(kind) + "_" + GuidToString(guid) + "_";
    const std::filesystem::path keepPath = EntryPath(kind, guid, keep);
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator(m_root, error)) {
        if (error || !entry.is_regular_file()) {
            continue;
        }
        const std::string filename = entry.path().filename().string();
        if (filename.rfind(prefix, 0) == 0 && entry.path() != keepPath) {
            std::filesystem::remove(entry.path(), error);
            error.clear();
        }
    }
}

bool AssetImportCache::LoadModel(AssetGuid guid, const AssetRevision& revision,
                                 ModelData& out) {
    if (guid == kInvalidAssetGuid) {
        return false;
    }
    std::ifstream file(EntryPath("model", guid, revision), std::ios::in | std::ios::binary);
    if (!file.is_open()) {
        return false;
    }

    uint32_t magic = 0;
    uint32_t version = 0;
    uint32_t primitiveCount = 0;
    if (!ReadPod(file, magic) || magic != kModelMagic || !ReadPod(file, version) ||
        version != kModelVersion || !ReadPod(file, primitiveCount) ||
        primitiveCount > kMaxElements) {
        return false;
    }

    ModelData model;
    model.primitives.resize(primitiveCount);
    for (MeshPrimitive& primitive : model.primitives) {
        uint32_t vertexCount = 0;
        uint32_t indexCount = 0;
        if (!ReadPod(file, primitive.materialIndex) || !ReadPod(file, vertexCount) ||
            !ReadPod(file, indexCount) || vertexCount > kMaxElements ||
            indexCount > kMaxElements) {
            return false;
        }
        primitive.vertices.resize(vertexCount);
        if (vertexCount > 0) {
            file.read(reinterpret_cast<char*>(primitive.vertices.data()),
                      static_cast<std::streamsize>(vertexCount * sizeof(ModelVertex)));
        }
        primitive.indices.resize(indexCount);
        if (indexCount > 0) {
            file.read(reinterpret_cast<char*>(primitive.indices.data()),
                      static_cast<std::streamsize>(indexCount * sizeof(uint32_t)));
        }
        if (!file.good()) {
            return false;
        }
    }

    uint32_t materialCount = 0;
    if (!ReadPod(file, materialCount) || materialCount > kMaxElements) {
        return false;
    }
    model.materials.resize(materialCount);
    for (MaterialData& material : model.materials) {
        if (!ReadMaterial(file, material)) {
            return false;
        }
    }

    uint32_t instanceCount = 0;
    if (!ReadPod(file, instanceCount) || instanceCount > kMaxElements) {
        return false;
    }
    model.instances.resize(instanceCount);
    for (MeshInstance& instance : model.instances) {
        if (!ReadPod(file, instance.transform) ||
            !ReadPod(file, instance.primitiveIndex) || !ReadPod(file, instance.decal) ||
            !ReadString(file, instance.name)) {
            return false;
        }
    }

    if (model.primitives.empty()) {
        return false;
    }
    out = std::move(model);
    return true;
}

bool AssetImportCache::SaveModel(AssetGuid guid, const AssetRevision& revision,
                                 const ModelData& model) {
    if (guid == kInvalidAssetGuid) {
        return false;
    }
    const std::filesystem::path path = EntryPath("model", guid, revision);
    std::ofstream file(path, std::ios::out | std::ios::trunc | std::ios::binary);
    if (!file.is_open()) {
        return false;
    }

    bool ok = WritePod(file, kModelMagic) && WritePod(file, kModelVersion) &&
              WritePod(file, static_cast<uint32_t>(model.primitives.size()));
    for (const MeshPrimitive& primitive : model.primitives) {
        if (!ok) {
            break;
        }
        const uint32_t vertexCount = static_cast<uint32_t>(primitive.vertices.size());
        const uint32_t indexCount = static_cast<uint32_t>(primitive.indices.size());
        ok = WritePod(file, primitive.materialIndex) && WritePod(file, vertexCount) &&
             WritePod(file, indexCount);
        if (ok && vertexCount > 0) {
            file.write(reinterpret_cast<const char*>(primitive.vertices.data()),
                       static_cast<std::streamsize>(vertexCount * sizeof(ModelVertex)));
            ok = file.good();
        }
        if (ok && indexCount > 0) {
            file.write(reinterpret_cast<const char*>(primitive.indices.data()),
                       static_cast<std::streamsize>(indexCount * sizeof(uint32_t)));
            ok = file.good();
        }
    }
    if (ok) {
        ok = WritePod(file, static_cast<uint32_t>(model.materials.size()));
    }
    for (const MaterialData& material : model.materials) {
        if (!ok) {
            break;
        }
        ok = WriteMaterial(file, material);
    }
    if (ok) {
        ok = WritePod(file, static_cast<uint32_t>(model.instances.size()));
    }
    for (const MeshInstance& instance : model.instances) {
        if (!ok) {
            break;
        }
        ok = WritePod(file, instance.transform) && WritePod(file, instance.primitiveIndex) &&
             WritePod(file, instance.decal) && WriteString(file, instance.name);
    }
    file.close();
    if (!ok) {
        std::error_code error;
        std::filesystem::remove(path, error);
        return false;
    }
    Prune("model", guid, revision);
    return true;
}

bool AssetImportCache::LoadTexture(AssetGuid guid, const AssetRevision& revision,
                                   TextureData& out) {
    if (guid == kInvalidAssetGuid) {
        return false;
    }
    std::ifstream file(EntryPath("texture", guid, revision), std::ios::in | std::ios::binary);
    if (!file.is_open()) {
        return false;
    }
    uint32_t magic = 0;
    uint32_t version = 0;
    if (!ReadPod(file, magic) || magic != kTextureMagic || !ReadPod(file, version) ||
        version != kTextureVersion) {
        return false;
    }
    TextureData texture;
    if (!ReadTexture(file, texture) || !texture.Valid()) {
        return false;
    }
    out = std::move(texture);
    return true;
}

bool AssetImportCache::SaveTexture(AssetGuid guid, const AssetRevision& revision,
                                   const TextureData& texture) {
    if (guid == kInvalidAssetGuid || !texture.Valid()) {
        return false;
    }
    const std::filesystem::path path = EntryPath("texture", guid, revision);
    std::ofstream file(path, std::ios::out | std::ios::trunc | std::ios::binary);
    if (!file.is_open()) {
        return false;
    }
    const bool ok = WritePod(file, kTextureMagic) && WritePod(file, kTextureVersion) &&
                    WriteTexture(file, texture);
    file.close();
    if (!ok) {
        std::error_code error;
        std::filesystem::remove(path, error);
        return false;
    }
    Prune("texture", guid, revision);
    return true;
}

} // namespace vke
