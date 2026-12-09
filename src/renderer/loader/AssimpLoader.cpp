#include "renderer/loader/ModelLoader.h"

#include "core/Log.h"

#include <assimp/Importer.hpp>
#include <assimp/material.h>
#include <assimp/postprocess.h>
#include <assimp/scene.h>

#include <stb_image.h>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <vector>

namespace vke {
namespace {

// Assimp 的 aiMatrix4x4 是行主序，glm::mat4 构造参数是列，需要转置式构造。
glm::mat4 ToGlmMatrix(const aiMatrix4x4& matrix) {
    return glm::mat4(matrix.a1, matrix.b1, matrix.c1, matrix.d1, matrix.a2, matrix.b2, matrix.c2, matrix.d2,
                     matrix.a3, matrix.b3, matrix.c3, matrix.d3, matrix.a4, matrix.b4, matrix.c4, matrix.d4);
}

bool DecodeCompressedTexture(const aiTexture* texture, TextureData& out) {
    int width = 0;
    int height = 0;
    int channels = 0;
    stbi_uc* pixels = stbi_load_from_memory(reinterpret_cast<const stbi_uc*>(texture->pcData),
                                            static_cast<int>(texture->mWidth), &width, &height, &channels, 4);
    if (pixels == nullptr) {
        return false;
    }
    out.width = static_cast<uint32_t>(width);
    out.height = static_cast<uint32_t>(height);
    out.rgba.assign(pixels, pixels + static_cast<size_t>(width) * height * 4);
    stbi_image_free(pixels);
    return true;
}

bool DecodeRawTexture(const aiTexture* texture, TextureData& out) {
    if (texture->pcData == nullptr || texture->mWidth == 0 || texture->mHeight == 0) {
        return false;
    }
    out.width = texture->mWidth;
    out.height = texture->mHeight;
    out.rgba.resize(static_cast<size_t>(out.width) * out.height * 4);
    for (size_t i = 0; i < static_cast<size_t>(out.width) * out.height; ++i) {
        const aiTexel& texel = texture->pcData[i];
        out.rgba[i * 4 + 0] = texel.r;
        out.rgba[i * 4 + 1] = texel.g;
        out.rgba[i * 4 + 2] = texel.b;
        out.rgba[i * 4 + 3] = texel.a;
    }
    return true;
}

// 读取外部图片到内存后用 stb 解码，兼容中文/宽字符路径。
bool DecodeTextureFile(const std::filesystem::path& path, TextureData& out) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return false;
    }
    const std::streamsize size = file.tellg();
    if (size <= 0) {
        return false;
    }
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    file.seekg(0, std::ios::beg);
    if (!file.read(reinterpret_cast<char*>(bytes.data()), size)) {
        return false;
    }

    int width = 0;
    int height = 0;
    int channels = 0;
    stbi_uc* pixels = stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()), &width, &height,
                                            &channels, 4);
    if (pixels == nullptr) {
        return false;
    }
    out.width = static_cast<uint32_t>(width);
    out.height = static_cast<uint32_t>(height);
    out.rgba.assign(pixels, pixels + static_cast<size_t>(width) * height * 4);
    stbi_image_free(pixels);
    return true;
}

bool LoadMaterialTexture(const aiScene* scene, const aiMaterial* material, aiTextureType type,
                         const std::filesystem::path& baseDir, TextureData& out) {
    if (material->GetTextureCount(type) == 0) {
        return false;
    }

    aiString texturePath;
    if (material->GetTexture(type, 0, &texturePath) != AI_SUCCESS) {
        return false;
    }
    const std::string name = texturePath.C_Str();
    if (name.empty()) {
        return false;
    }

    // 形如 "*0" 表示内嵌在模型文件中的纹理。
    if (name.front() == '*') {
        const int index = std::atoi(name.c_str() + 1);
        if (index < 0 || static_cast<unsigned int>(index) >= scene->mNumTextures) {
            return false;
        }
        const aiTexture* texture = scene->mTextures[index];
        return texture->mHeight == 0 ? DecodeCompressedTexture(texture, out) : DecodeRawTexture(texture, out);
    }

    std::filesystem::path resolved(name);
    if (resolved.is_relative()) {
        resolved = baseDir / resolved;
    }
    if (!DecodeTextureFile(resolved, out)) {
        VKE_LOG("Assimp: 无法读取贴图 %s", resolved.generic_string().c_str());
        return false;
    }
    return true;
}

MaterialData ConvertMaterial(const aiScene* scene, const aiMaterial* material,
                             const std::filesystem::path& baseDir) {
    MaterialData out;

    // 优先使用文件内的材质名；缺失或为自动名时由渲染器按参数派生中文名。
    aiString materialName;
    if (material->Get(AI_MATKEY_NAME, materialName) == AI_SUCCESS && materialName.length > 0) {
        out.name = materialName.C_Str();
    }

    aiColor4D baseColor(1.0f, 1.0f, 1.0f, 1.0f);
    if (material->Get(AI_MATKEY_BASE_COLOR, baseColor) != AI_SUCCESS) {
        material->Get(AI_MATKEY_COLOR_DIFFUSE, baseColor);
    }
    out.baseColorFactor = glm::vec4(baseColor.r, baseColor.g, baseColor.b, baseColor.a);

    float opacity = 1.0f;
    if (material->Get(AI_MATKEY_OPACITY, opacity) == AI_SUCCESS) {
        out.baseColorFactor.a *= opacity;
    }

    aiColor3D emissive(0.0f, 0.0f, 0.0f);
    if (material->Get(AI_MATKEY_COLOR_EMISSIVE, emissive) == AI_SUCCESS) {
        out.emissiveFactor = glm::vec3(emissive.r, emissive.g, emissive.b);
    }

    // OBJ/FBX 普遍是 Phong 材质，缺省 metallic=0、roughness 由高光指数估算。
    float metallic = 0.0f;
    material->Get(AI_MATKEY_METALLIC_FACTOR, metallic);
    out.metallic = glm::clamp(metallic, 0.0f, 1.0f);

    float roughness = 0.0f;
    if (material->Get(AI_MATKEY_ROUGHNESS_FACTOR, roughness) != AI_SUCCESS) {
        float shininess = 0.0f;
        if (material->Get(AI_MATKEY_SHININESS, shininess) == AI_SUCCESS && shininess > 0.0f) {
            roughness = std::sqrt(2.0f / (shininess + 2.0f));
        } else {
            roughness = 0.7f;
        }
    }
    out.roughness = glm::clamp(roughness, 0.03f, 1.0f);

    bool doubleSided = false;
    if (material->Get(AI_MATKEY_TWOSIDED, doubleSided) == AI_SUCCESS) {
        out.doubleSided = doubleSided;
    }

    if (!LoadMaterialTexture(scene, material, aiTextureType_BASE_COLOR, baseDir, out.baseColorTexture)) {
        LoadMaterialTexture(scene, material, aiTextureType_DIFFUSE, baseDir, out.baseColorTexture);
    }
    LoadMaterialTexture(scene, material, aiTextureType_NORMALS, baseDir, out.normalTexture);

    if (out.baseColorFactor.a < 0.999f) {
        out.alphaMode = 2;
    }
    FillDefaultImportedTextures(out);
    return out;
}

float ComputeUnitScale(const aiScene* scene, const std::string& extension) {
    if (extension != ".fbx") {
        return 1.0f;
    }
    // FBX 常以厘米为单位；UnitScaleFactor 表示相对厘米的倍数。
    float factor = 1.0f;
    if (scene->mMetaData != nullptr && scene->mMetaData->HasKey("UnitScaleFactor")) {
        scene->mMetaData->Get(std::string("UnitScaleFactor"), factor);
    }
    if (!(factor > 0.0f)) {
        factor = 1.0f;
    }
    const float scale = factor * 0.01f;
    return glm::clamp(scale, 0.001f, 10.0f);
}

void TraverseNode(const aiScene* scene, const std::vector<uint32_t>& meshToPrimitive, const aiNode* node,
                  const glm::mat4& parent, float unitScale, ModelData& out) {
    const glm::mat4 world = parent * ToGlmMatrix(node->mTransformation);
    const glm::mat4 scaled = glm::scale(glm::mat4(1.0f), glm::vec3(unitScale)) * world;

    for (unsigned int i = 0; i < node->mNumMeshes; ++i) {
        const unsigned int meshIndex = node->mMeshes[i];
        if (meshIndex >= meshToPrimitive.size() || meshToPrimitive[meshIndex] == UINT32_MAX) {
            continue;
        }
        MeshInstance instance;
        instance.transform = scaled;
        instance.primitiveIndex = meshToPrimitive[meshIndex];
        instance.name = node->mName.length > 0 ? node->mName.C_Str() : "Node";
        if (node->mNumMeshes > 1) {
            const aiMesh* mesh = scene->mMeshes[meshIndex];
            if (mesh->mName.length > 0) {
                instance.name += " / ";
                instance.name += mesh->mName.C_Str();
            }
        }
        out.instances.push_back(std::move(instance));
    }

    for (unsigned int i = 0; i < node->mNumChildren; ++i) {
        TraverseNode(scene, meshToPrimitive, node->mChildren[i], world, unitScale, out);
    }
}

} // namespace

bool LoadAssimpModel(const std::filesystem::path& path, ModelData& out) {
    std::string extension = path.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    Assimp::Importer importer;
    const unsigned int flags = aiProcess_Triangulate | aiProcess_JoinIdenticalVertices |
                               aiProcess_GenNormals | aiProcess_FlipUVs | aiProcess_ValidateDataStructure |
                               aiProcess_FindInvalidData;
    const aiScene* scene = importer.ReadFile(path.string(), flags);
    if (scene == nullptr || (scene->mFlags & AI_SCENE_FLAGS_INCOMPLETE) != 0 || scene->mRootNode == nullptr) {
        VKE_ERROR("Assimp 导入失败: %s (%s)", path.generic_string().c_str(), importer.GetErrorString());
        return false;
    }

    const std::filesystem::path baseDir = path.parent_path();

    out.materials.reserve(scene->mNumMaterials);
    for (unsigned int i = 0; i < scene->mNumMaterials; ++i) {
        out.materials.push_back(ConvertMaterial(scene, scene->mMaterials[i], baseDir));
    }

    std::vector<uint32_t> meshToPrimitive(scene->mNumMeshes, UINT32_MAX);
    for (unsigned int i = 0; i < scene->mNumMeshes; ++i) {
        const aiMesh* mesh = scene->mMeshes[i];
        if (mesh->mNumVertices == 0) {
            continue;
        }

        MeshPrimitive primitive;
        primitive.materialIndex = mesh->mMaterialIndex < scene->mNumMaterials ? mesh->mMaterialIndex : 0;
        primitive.vertices.reserve(mesh->mNumVertices);
        for (unsigned int v = 0; v < mesh->mNumVertices; ++v) {
            ModelVertex vertex;
            vertex.position = glm::vec3(mesh->mVertices[v].x, mesh->mVertices[v].y, mesh->mVertices[v].z);
            vertex.normal = mesh->mNormals != nullptr
                                ? glm::vec3(mesh->mNormals[v].x, mesh->mNormals[v].y, mesh->mNormals[v].z)
                                : glm::vec3(0.0f, 1.0f, 0.0f);
            vertex.uv = mesh->mTextureCoords[0] != nullptr
                            ? glm::vec2(mesh->mTextureCoords[0][v].x, mesh->mTextureCoords[0][v].y)
                            : glm::vec2(0.0f);
            vertex.color = mesh->mColors[0] != nullptr
                               ? glm::vec4(mesh->mColors[0][v].r, mesh->mColors[0][v].g,
                                           mesh->mColors[0][v].b, mesh->mColors[0][v].a)
                               : glm::vec4(1.0f);
            primitive.vertices.push_back(vertex);
        }

        primitive.indices.reserve(static_cast<size_t>(mesh->mNumFaces) * 3);
        for (unsigned int f = 0; f < mesh->mNumFaces; ++f) {
            const aiFace& face = mesh->mFaces[f];
            for (unsigned int k = 0; k < face.mNumIndices; ++k) {
                primitive.indices.push_back(face.mIndices[k]);
            }
        }
        if (primitive.indices.empty()) {
            continue;
        }

        meshToPrimitive[i] = static_cast<uint32_t>(out.primitives.size());
        out.primitives.push_back(std::move(primitive));
    }

    if (out.primitives.empty()) {
        VKE_ERROR("Assimp: 模型中没有可用网格: %s", path.generic_string().c_str());
        return false;
    }

    const float unitScale = ComputeUnitScale(scene, extension);
    TraverseNode(scene, meshToPrimitive, scene->mRootNode, glm::mat4(1.0f), unitScale, out);

    if (out.instances.empty()) {
        // 没有节点引用网格时，退化为单一实例。
        MeshInstance instance;
        instance.primitiveIndex = 0;
        instance.name = path.stem().string();
        out.instances.push_back(std::move(instance));
    }

    VKE_LOG("Assimp 导入完成: %zu 图元 / %zu 材质 / %zu 实例, 单位缩放 %.3f",
            out.primitives.size(), out.materials.size(), out.instances.size(), unitScale);
    return true;
}

} // namespace vke
