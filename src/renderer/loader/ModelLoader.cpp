#include "renderer/loader/ModelLoader.h"

#include "core/Log.h"

#define CGLTF_IMPLEMENTATION
#include <cgltf.h>

#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <string>
#include <utility>

namespace vke {
namespace {

constexpr uint32_t kCheckerSize = 64;

void GenerateCheckerTexture(TextureData& out) {
    out.width = kCheckerSize;
    out.height = kCheckerSize;
    out.rgba.resize(static_cast<size_t>(kCheckerSize) * kCheckerSize * 4);

    for (uint32_t y = 0; y < kCheckerSize; ++y) {
        for (uint32_t x = 0; x < kCheckerSize; ++x) {
            const bool border = x < 4 || y < 4 || x >= kCheckerSize - 4 || y >= kCheckerSize - 4;
            const bool light = ((x / 8) + (y / 8)) % 2 == 0;
            uint8_t r = light ? 225 : 200;
            uint8_t g = light ? 225 : 90;
            uint8_t b = light ? 215 : 55;
            if (border) {
                r = 45;
                g = 55;
                b = 75;
            }
            const size_t offset = (static_cast<size_t>(y) * kCheckerSize + x) * 4;
            out.rgba[offset + 0] = r;
            out.rgba[offset + 1] = g;
            out.rgba[offset + 2] = b;
            out.rgba[offset + 3] = 255;
        }
    }
}

void GenerateGroundTexture(TextureData& out) {
    out.width = kCheckerSize;
    out.height = kCheckerSize;
    out.rgba.resize(static_cast<size_t>(kCheckerSize) * kCheckerSize * 4);
    for (uint32_t y = 0; y < kCheckerSize; ++y) {
        for (uint32_t x = 0; x < kCheckerSize; ++x) {
            const bool light = ((x / 16) + (y / 16)) % 2 == 0;
            const uint8_t v = light ? 150 : 95;
            const size_t offset = (static_cast<size_t>(y) * kCheckerSize + x) * 4;
            out.rgba[offset + 0] = v;
            out.rgba[offset + 1] = v;
            out.rgba[offset + 2] = static_cast<uint8_t>(v + 10);
            out.rgba[offset + 3] = 255;
        }
    }
}

void CreateFlatNormal(TextureData& out) {
    out.width = 1;
    out.height = 1;
    out.rgba = {128, 128, 255, 255};
}

void CreateWhiteTexture(TextureData& out) {
    out.width = 1;
    out.height = 1;
    out.rgba = {255, 255, 255, 255};
}

void GenerateCutoutTexture(TextureData& out) {
    const uint32_t size = 128;
    out.width = size;
    out.height = size;
    out.rgba.resize(static_cast<size_t>(size) * size * 4);
    for (uint32_t y = 0; y < size; ++y) {
        for (uint32_t x = 0; x < size; ++x) {
            const bool hole = ((x / 16) + (y / 16)) % 2 == 0;
            const size_t offset = (static_cast<size_t>(y) * size + x) * 4;
            out.rgba[offset + 0] = 245;
            out.rgba[offset + 1] = 210;
            out.rgba[offset + 2] = 140;
            out.rgba[offset + 3] = hole ? 0 : 255;
        }
    }
}

// 视差遮挡贴图用：法线贴图 RGB 保持平坦，A 通道存凹陷深度（0 表面，越大越深）。
// 砖块之间留 2 像素宽的凹槽，让 POM 在掠射角下产生可见的缝深。
void GenerateGroundHeightNormal(TextureData& out) {
    const uint32_t size = 64;
    out.width = size;
    out.height = size;
    out.rgba.resize(static_cast<size_t>(size) * size * 4);
    for (uint32_t y = 0; y < size; ++y) {
        for (uint32_t x = 0; x < size; ++x) {
            const uint32_t gx = x % 16;
            const uint32_t gy = y % 16;
            const uint8_t height = (gx < 2 || gy < 2) ? 230 : 31;
            const size_t offset = (static_cast<size_t>(y) * size + x) * 4;
            out.rgba[offset + 0] = 128;
            out.rgba[offset + 1] = 128;
            out.rgba[offset + 2] = 255;
            out.rgba[offset + 3] = height;
        }
    }
}

// 程序化警示贴花：橙底 + 白色内外环 + 中心十字，圆盘外 alpha 为 0。
void GenerateDecalTexture(TextureData& out) {
    const uint32_t size = 64;
    out.width = size;
    out.height = size;
    out.rgba.resize(static_cast<size_t>(size) * size * 4);
    const float center = 31.5f;
    for (uint32_t y = 0; y < size; ++y) {
        for (uint32_t x = 0; x < size; ++x) {
            const float dx = static_cast<float>(x) - center;
            const float dy = static_cast<float>(y) - center;
            const float distance = std::sqrt(dx * dx + dy * dy);

            // 圆盘外淡出 2 像素，避免硬边锯齿。
            float alpha = 0.0f;
            if (distance <= 26.0f) {
                alpha = 1.0f;
            } else if (distance < 28.0f) {
                alpha = (28.0f - distance) * 0.5f;
            }

            uint8_t r = 232;
            uint8_t g = 126;
            uint8_t b = 28;
            const bool outerRing = distance >= 22.5f && distance <= 25.0f;
            const bool innerRing = distance >= 13.5f && distance <= 16.0f;
            const bool cross = (std::fabs(dx) < 1.6f && std::fabs(dy) < 12.0f) ||
                               (std::fabs(dy) < 1.6f && std::fabs(dx) < 12.0f);
            if (outerRing || innerRing || cross) {
                r = 250;
                g = 248;
                b = 240;
            }

            const size_t offset = (static_cast<size_t>(y) * size + x) * 4;
            out.rgba[offset + 0] = r;
            out.rgba[offset + 1] = g;
            out.rgba[offset + 2] = b;
            out.rgba[offset + 3] = static_cast<uint8_t>(alpha * 255.0f);
        }
    }
}

TextureData DecodeImage(const cgltf_image* image, const std::filesystem::path& modelPath) {
    TextureData result;
    int width = 0;
    int height = 0;
    int channels = 0;
    stbi_uc* pixels = nullptr;

    if (image->buffer_view != nullptr) {
        const cgltf_buffer_view* view = image->buffer_view;
        const auto* bytes = static_cast<const stbi_uc*>(view->buffer->data) + view->offset;
        pixels = stbi_load_from_memory(bytes, static_cast<int>(view->size), &width, &height, &channels, 4);
    } else if (image->uri != nullptr && std::string(image->uri).rfind("data:", 0) != 0) {
        const std::filesystem::path imagePath = modelPath.parent_path() / image->uri;
        const std::string pathString = imagePath.string();
        pixels = stbi_load(pathString.c_str(), &width, &height, &channels, 4);
    }

    if (pixels == nullptr || width <= 0 || height <= 0) {
        if (pixels != nullptr) {
            stbi_image_free(pixels);
        }
        return result;
    }

    result.width = static_cast<uint32_t>(width);
    result.height = static_cast<uint32_t>(height);
    result.rgba.assign(pixels, pixels + static_cast<size_t>(width) * height * 4);
    stbi_image_free(pixels);
    return result;
}

const cgltf_accessor* FindAccessor(const cgltf_primitive& primitive, cgltf_attribute_type type,
                                   cgltf_int index = 0) {
    for (cgltf_size i = 0; i < primitive.attributes_count; ++i) {
        const cgltf_attribute& attribute = primitive.attributes[i];
        if (attribute.type == type && attribute.index == index) {
            return attribute.data;
        }
    }
    return nullptr;
}

glm::vec3 ReadVec3(const cgltf_accessor* accessor, cgltf_size index) {
    float values[3] = {0.0f, 0.0f, 0.0f};
    cgltf_accessor_read_float(accessor, index, values, 3);
    return glm::vec3(values[0], values[1], values[2]);
}

glm::vec2 ReadVec2(const cgltf_accessor* accessor, cgltf_size index) {
    float values[2] = {0.0f, 0.0f};
    cgltf_accessor_read_float(accessor, index, values, 2);
    return glm::vec2(values[0], values[1]);
}

// COLOR_0 可能是 vec3 或 vec4，按分量数读取，缺失的 alpha 补 1。
glm::vec4 ReadVec4Color(const cgltf_accessor* accessor, cgltf_size index) {
    if (accessor->type == cgltf_type_vec4) {
        float values[4] = {1.0f, 1.0f, 1.0f, 1.0f};
        cgltf_accessor_read_float(accessor, index, values, 4);
        return glm::vec4(values[0], values[1], values[2], values[3]);
    }
    const glm::vec3 rgb = ReadVec3(accessor, index);
    return glm::vec4(rgb, 1.0f);
}

void ComputeNormals(MeshPrimitive& primitive) {
    for (ModelVertex& vertex : primitive.vertices) {
        vertex.normal = glm::vec3(0.0f);
    }
    for (size_t i = 0; i + 2 < primitive.indices.size(); i += 3) {
        const uint32_t i0 = primitive.indices[i];
        const uint32_t i1 = primitive.indices[i + 1];
        const uint32_t i2 = primitive.indices[i + 2];
        if (i0 >= primitive.vertices.size() || i1 >= primitive.vertices.size() ||
            i2 >= primitive.vertices.size()) {
            continue;
        }
        const glm::vec3 edge1 = primitive.vertices[i1].position - primitive.vertices[i0].position;
        const glm::vec3 edge2 = primitive.vertices[i2].position - primitive.vertices[i0].position;
        const glm::vec3 faceNormal = glm::cross(edge1, edge2);
        primitive.vertices[i0].normal += faceNormal;
        primitive.vertices[i1].normal += faceNormal;
        primitive.vertices[i2].normal += faceNormal;
    }
    for (ModelVertex& vertex : primitive.vertices) {
        const float length = glm::length(vertex.normal);
        vertex.normal = length > 0.0f ? vertex.normal / length : glm::vec3(0.0f, 1.0f, 0.0f);
    }
}

glm::mat4 NodeLocalMatrix(const cgltf_node* node) {
    cgltf_float values[16] = {};
    cgltf_node_transform_local(node, values);
    glm::mat4 matrix(1.0f);
    std::memcpy(&matrix[0][0], values, sizeof(values));
    return matrix;
}

void TraverseNode(const cgltf_node* node, const glm::mat4& parent, ModelData& out, const cgltf_data* data,
                  const std::vector<uint32_t>& meshFirstPrimitive,
                  const std::vector<uint32_t>& meshPrimitiveCount) {
    const glm::mat4 world = parent * NodeLocalMatrix(node);

    if (node->mesh != nullptr) {
        const size_t meshIndex = static_cast<size_t>(node->mesh - data->meshes);
        const uint32_t first = meshFirstPrimitive[meshIndex];
        const uint32_t count = meshPrimitiveCount[meshIndex];
        const std::string nodeName = node->name != nullptr ? node->name : "Node";
        for (uint32_t p = 0; p < count; ++p) {
            MeshInstance instance;
            instance.transform = world;
            instance.primitiveIndex = first + p;
            instance.name = count > 1 ? nodeName + " " + std::to_string(p + 1) : nodeName;
            out.instances.push_back(std::move(instance));
        }
    }

    for (cgltf_size i = 0; i < node->children_count; ++i) {
        TraverseNode(node->children[i], world, out, data, meshFirstPrimitive, meshPrimitiveCount);
    }
}

MeshPrimitive BuildCubePrimitive() {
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

} // namespace

bool LoadGltfModel(const std::filesystem::path& path, ModelData& out) {
    out = ModelData{};

    std::string pathString = path.string();

    cgltf_options options{};
    cgltf_data* data = nullptr;
    if (cgltf_parse_file(&options, pathString.c_str(), &data) != cgltf_result_success) {
        VKE_LOG("解析 glTF 失败: %s", pathString.c_str());
        return false;
    }
    if (cgltf_load_buffers(&options, data, pathString.c_str()) != cgltf_result_success) {
        VKE_LOG("加载 glTF 缓冲失败: %s", pathString.c_str());
        cgltf_free(data);
        return false;
    }

    // 材质与贴图（同一图片只解码一次）
    std::map<const cgltf_image*, TextureData> imageCache;
    auto loadTexture = [&](const cgltf_texture_view& view) {
        TextureData texture;
        if (view.texture == nullptr || view.texture->image == nullptr) {
            return texture;
        }
        const cgltf_image* image = view.texture->image;
        auto it = imageCache.find(image);
        if (it != imageCache.end()) {
            return it->second;
        }
        texture = DecodeImage(image, path);
        imageCache[image] = texture;
        return texture;
    };

    if (data->materials_count == 0) {
        MaterialData material;
        GenerateCheckerTexture(material.baseColorTexture);
        CreateWhiteTexture(material.metallicRoughnessTexture);
        CreateFlatNormal(material.normalTexture);
        material.metallic = 0.0f;
        material.roughness = 0.6f;
        out.materials.push_back(material);
    } else {
        for (cgltf_size i = 0; i < data->materials_count; ++i) {
            const cgltf_material& source = data->materials[i];
            MaterialData material;
            if (source.name != nullptr) {
                material.name = source.name;
            }
            const float* factor = source.pbr_metallic_roughness.base_color_factor;
            material.baseColorFactor = glm::vec4(factor[0], factor[1], factor[2], factor[3]);
            material.metallic = source.pbr_metallic_roughness.metallic_factor;
            material.roughness = source.pbr_metallic_roughness.roughness_factor;
            material.emissiveFactor = glm::vec3(source.emissive_factor[0], source.emissive_factor[1],
                                                source.emissive_factor[2]);
            material.alphaMode = source.alpha_mode == cgltf_alpha_mode_mask
                                     ? 1
                                     : (source.alpha_mode == cgltf_alpha_mode_blend ? 2 : 0);
            material.alphaCutoff = source.alpha_cutoff > 0.0f ? source.alpha_cutoff : 0.5f;
            material.doubleSided = source.double_sided == 1;

            material.baseColorTexture = loadTexture(source.pbr_metallic_roughness.base_color_texture);
            if (!material.baseColorTexture.Valid()) {
                GenerateCheckerTexture(material.baseColorTexture);
            }
            material.metallicRoughnessTexture =
                loadTexture(source.pbr_metallic_roughness.metallic_roughness_texture);
            if (!material.metallicRoughnessTexture.Valid()) {
                CreateWhiteTexture(material.metallicRoughnessTexture);
            }
            material.normalTexture = loadTexture(source.normal_texture);
            if (!material.normalTexture.Valid()) {
                CreateFlatNormal(material.normalTexture);
            }
            out.materials.push_back(std::move(material));
        }
    }

    // 展平网格图元，并记录每个网格的起始图元下标。
    std::vector<uint32_t> meshFirstPrimitive(data->meshes_count, 0);
    std::vector<uint32_t> meshPrimitiveCount(data->meshes_count, 0);
    for (cgltf_size mi = 0; mi < data->meshes_count; ++mi) {
        meshFirstPrimitive[mi] = static_cast<uint32_t>(out.primitives.size());
        const cgltf_mesh& mesh = data->meshes[mi];
        for (cgltf_size pi = 0; pi < mesh.primitives_count; ++pi) {
            const cgltf_primitive& source = mesh.primitives[pi];
            if (source.type != cgltf_primitive_type_triangles) {
                continue;
            }
            const cgltf_accessor* positions = FindAccessor(source, cgltf_attribute_type_position);
            if (positions == nullptr) {
                continue;
            }

            MeshPrimitive primitive;
            const cgltf_accessor* normals = FindAccessor(source, cgltf_attribute_type_normal);
            const cgltf_accessor* texcoords = FindAccessor(source, cgltf_attribute_type_texcoord);
            const cgltf_accessor* colors = FindAccessor(source, cgltf_attribute_type_color);

            const size_t materialIndex = source.material != nullptr
                                             ? static_cast<size_t>(source.material - data->materials)
                                             : 0;
            primitive.materialIndex = static_cast<uint32_t>(
                std::min(materialIndex, out.materials.empty() ? size_t(0) : out.materials.size() - 1));

            primitive.vertices.resize(positions->count);
            for (cgltf_size i = 0; i < positions->count; ++i) {
                ModelVertex& vertex = primitive.vertices[i];
                vertex.position = ReadVec3(positions, i);
                vertex.normal = normals != nullptr ? ReadVec3(normals, i) : glm::vec3(0.0f, 1.0f, 0.0f);
                vertex.uv = texcoords != nullptr ? ReadVec2(texcoords, i) : glm::vec2(0.0f);
                vertex.color = colors != nullptr ? ReadVec4Color(colors, i) : glm::vec4(1.0f);
            }

            if (source.indices != nullptr) {
                primitive.indices.resize(source.indices->count);
                for (cgltf_size i = 0; i < source.indices->count; ++i) {
                    primitive.indices[i] =
                        static_cast<uint32_t>(cgltf_accessor_read_index(source.indices, i));
                }
            } else {
                primitive.indices.resize(primitive.vertices.size());
                for (size_t i = 0; i < primitive.indices.size(); ++i) {
                    primitive.indices[i] = static_cast<uint32_t>(i);
                }
            }

            if (normals == nullptr) {
                ComputeNormals(primitive);
            }
            out.primitives.push_back(std::move(primitive));
            ++meshPrimitiveCount[mi];
        }
    }

    if (out.primitives.empty()) {
        VKE_LOG("glTF 中没有可用的三角网格: %s", pathString.c_str());
        cgltf_free(data);
        return false;
    }

    const cgltf_scene* scene = data->scene != nullptr ? data->scene
                                                      : (data->scenes_count > 0 ? &data->scenes[0] : nullptr);
    if (scene != nullptr) {
        for (cgltf_size i = 0; i < scene->nodes_count; ++i) {
            TraverseNode(scene->nodes[i], glm::mat4(1.0f), out, data, meshFirstPrimitive, meshPrimitiveCount);
        }
    }
    if (out.instances.empty()) {
        MeshInstance instance;
        instance.name = "Object";
        out.instances.push_back(std::move(instance));
    }

    VKE_LOG("glTF 加载完成: %s（%zu 图元 / %zu 材质 / %zu 实例）", pathString.c_str(), out.primitives.size(),
            out.materials.size(), out.instances.size());

    cgltf_free(data);
    return true;
}

bool IsModelFileExtension(const std::string& lowerExtension) {
    return lowerExtension == ".gltf" || lowerExtension == ".glb" || lowerExtension == ".obj" ||
           lowerExtension == ".fbx";
}

bool LoadModelFile(const std::filesystem::path& path, ModelData& out) {
    std::string extension = path.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    if (extension == ".gltf" || extension == ".glb") {
        return LoadGltfModel(path, out);
    }
    if (extension == ".obj" || extension == ".fbx") {
        return LoadAssimpModel(path, out);
    }
    VKE_ERROR("不支持的模型格式: %s", path.generic_string().c_str());
    return false;
}

void FillDefaultImportedTextures(MaterialData& material) {
    if (!material.baseColorTexture.Valid()) {
        CreateWhiteTexture(material.baseColorTexture);
    }
    if (!material.metallicRoughnessTexture.Valid()) {
        CreateWhiteTexture(material.metallicRoughnessTexture);
    }
    if (!material.normalTexture.Valid()) {
        CreateFlatNormal(material.normalTexture);
    }
}

void AppendDemoScene(ModelData& model) {
    if (model.primitives.empty()) {
        return;
    }

    const uint32_t boxPrimitive = model.instances.empty() ? 0 : model.instances.front().primitiveIndex;
    model.instances.clear();

    // glTF 自带材质作为基础白模。
    if (!model.materials.empty()) {
        model.materials[0].name = "基础白模";
    }

    struct BoxTransform {
        glm::vec3 position;
        float rotationDegrees;
        float scale;
    };
    const BoxTransform boxes[] = {
        {{-3.2f, 0.0f, 0.2f}, 15.0f, 1.0f},
        {{-1.0f, 0.0f, -0.5f}, -25.0f, 0.8f},
        {{1.2f, 0.0f, 0.4f}, 40.0f, 1.15f},
        {{3.3f, 0.0f, -0.1f}, -10.0f, 0.95f},
    };
    for (size_t i = 0; i < sizeof(boxes) / sizeof(boxes[0]); ++i) {
        const BoxTransform& box = boxes[i];
        glm::mat4 transform = glm::translate(glm::mat4(1.0f), box.position);
        transform = glm::rotate(transform, glm::radians(box.rotationDegrees), glm::vec3(0.0f, 1.0f, 0.0f));
        transform = glm::scale(transform, glm::vec3(box.scale));
        MeshInstance instance{transform, boxPrimitive};
        instance.name = "Cube " + std::to_string(i + 1);
        model.instances.push_back(std::move(instance));
    }

    // 追加一个“带独立材质的立方体”：复制基础盒网格并挂到新材质上。
    auto addMaterialCube = [&](const char* name, MaterialData material, const glm::vec3& position,
                               float rotationDegrees, float scale) {
        const uint32_t materialIndex = static_cast<uint32_t>(model.materials.size());
        model.materials.push_back(std::move(material));
        MeshPrimitive box = model.primitives[boxPrimitive];
        box.materialIndex = materialIndex;
        const uint32_t primitiveIndex = static_cast<uint32_t>(model.primitives.size());
        model.primitives.push_back(std::move(box));

        glm::mat4 transform = glm::translate(glm::mat4(1.0f), position);
        transform = glm::rotate(transform, glm::radians(rotationDegrees), glm::vec3(0.0f, 1.0f, 0.0f));
        transform = glm::scale(transform, glm::vec3(scale));
        MeshInstance instance{transform, primitiveIndex};
        instance.name = name;
        model.instances.push_back(std::move(instance));
    };

    // 着色模型展示立方体：清漆 / 布料 / 皮肤 / 各向异性金属 / 卡通。
    {
        MaterialData clearcoat;
        GenerateCheckerTexture(clearcoat.baseColorTexture);
        CreateWhiteTexture(clearcoat.metallicRoughnessTexture);
        CreateFlatNormal(clearcoat.normalTexture);
        clearcoat.name = "清漆蓝";
        clearcoat.baseColorFactor = glm::vec4(0.10f, 0.28f, 0.78f, 1.0f);
        clearcoat.metallic = 0.0f;
        clearcoat.roughness = 0.28f;
        clearcoat.shadingModel = 1;
        clearcoat.clearcoatRoughness = 0.05f;
        addMaterialCube("Clearcoat Cube", std::move(clearcoat), glm::vec3(-4.2f, 0.0f, -2.6f), 0.0f, 0.85f);
    }
    {
        MaterialData cloth;
        GenerateCheckerTexture(cloth.baseColorTexture);
        CreateWhiteTexture(cloth.metallicRoughnessTexture);
        CreateFlatNormal(cloth.normalTexture);
        cloth.name = "布料红";
        cloth.baseColorFactor = glm::vec4(0.62f, 0.10f, 0.12f, 1.0f);
        cloth.metallic = 0.0f;
        cloth.roughness = 0.85f;
        cloth.shadingModel = 2;
        cloth.sheenColor = glm::vec3(1.0f, 0.55f, 0.55f);
        cloth.sheenStrength = 1.0f;
        addMaterialCube("Cloth Cube", std::move(cloth), glm::vec3(-2.1f, 0.0f, -2.6f), -15.0f, 0.85f);
    }
    {
        MaterialData skin;
        GenerateCheckerTexture(skin.baseColorTexture);
        CreateWhiteTexture(skin.metallicRoughnessTexture);
        CreateFlatNormal(skin.normalTexture);
        skin.name = "皮肤";
        skin.baseColorFactor = glm::vec4(0.86f, 0.63f, 0.52f, 1.0f);
        skin.metallic = 0.0f;
        skin.roughness = 0.55f;
        skin.shadingModel = 3;
        skin.sssStrength = 1.0f;
        addMaterialCube("Skin Cube", std::move(skin), glm::vec3(0.0f, 0.0f, -2.6f), 10.0f, 0.85f);
    }
    {
        MaterialData metal;
        GenerateCheckerTexture(metal.baseColorTexture);
        CreateWhiteTexture(metal.metallicRoughnessTexture);
        CreateFlatNormal(metal.normalTexture);
        metal.name = "拉丝金属";
        metal.baseColorFactor = glm::vec4(0.76f, 0.77f, 0.79f, 1.0f);
        metal.metallic = 1.0f;
        metal.roughness = 0.30f;
        metal.anisotropy = 0.8f;
        metal.anisotropyAngle = 0.0f;
        addMaterialCube("Brushed Metal Cube", std::move(metal), glm::vec3(2.1f, 0.0f, -2.6f), 25.0f, 0.85f);
    }
    {
        MaterialData toon;
        GenerateCheckerTexture(toon.baseColorTexture);
        CreateWhiteTexture(toon.metallicRoughnessTexture);
        CreateFlatNormal(toon.normalTexture);
        toon.name = "卡通黄";
        toon.baseColorFactor = glm::vec4(0.95f, 0.76f, 0.16f, 1.0f);
        toon.metallic = 0.0f;
        toon.roughness = 0.60f;
        toon.shadingModel = 4;
        toon.outlineThickness = 1.5f;
        toon.outlineColor = glm::vec3(0.05f, 0.05f, 0.07f);
        addMaterialCube("Toon Cube", std::move(toon), glm::vec3(4.2f, 0.0f, -2.6f), -10.0f, 0.85f);
    }

    // 地面：棋盘色 + 砖缝高度，开启视差遮挡（POM）。
    MaterialData groundMaterial;
    GenerateGroundTexture(groundMaterial.baseColorTexture);
    CreateWhiteTexture(groundMaterial.metallicRoughnessTexture);
    GenerateGroundHeightNormal(groundMaterial.normalTexture);
    groundMaterial.name = "地面";
    groundMaterial.metallic = 0.0f;
    // 粗糙度降低让倒影更清晰，供平面反射演示。
    groundMaterial.roughness = 0.22f;
    groundMaterial.heightScale = 0.04f;
    groundMaterial.planarReflection = true;

    MeshPrimitive ground;
    ground.materialIndex = static_cast<uint32_t>(model.materials.size());
    const float extent = 14.0f;
    const float y = -0.5f;
    const glm::vec3 corners[4] = {
        {-extent, y, extent}, {extent, y, extent}, {extent, y, -extent}, {-extent, y, -extent}};
    const glm::vec2 uvs[4] = {{0.0f, 0.0f}, {28.0f, 0.0f}, {28.0f, 28.0f}, {0.0f, 28.0f}};
    for (int i = 0; i < 4; ++i) {
        ModelVertex vertex{};
        vertex.position = corners[i];
        vertex.normal = glm::vec3(0.0f, 1.0f, 0.0f);
        vertex.uv = uvs[i];
        vertex.color = glm::vec4(1.0f);
        ground.vertices.push_back(vertex);
    }
    ground.indices = {0, 1, 2, 0, 2, 3};

    model.materials.push_back(std::move(groundMaterial));
    model.primitives.push_back(std::move(ground));
    {
        MeshInstance instance{glm::mat4(1.0f), static_cast<uint32_t>(model.primitives.size() - 1)};
        instance.name = "Ground";
        model.instances.push_back(std::move(instance));
    }

    // 自发光立方体
    MaterialData emissive;
    GenerateCheckerTexture(emissive.baseColorTexture);
    CreateWhiteTexture(emissive.metallicRoughnessTexture);
    CreateFlatNormal(emissive.normalTexture);
    emissive.name = "自发光橙";
    emissive.baseColorFactor = glm::vec4(0.08f, 0.06f, 0.05f, 1.0f);
    emissive.metallic = 0.1f;
    emissive.roughness = 0.35f;
    emissive.emissiveFactor = glm::vec3(2.8f, 1.1f, 0.35f);
    const uint32_t emissiveMaterial = static_cast<uint32_t>(model.materials.size());
    model.materials.push_back(std::move(emissive));
    MeshPrimitive emissiveBox = model.primitives[boxPrimitive];
    emissiveBox.materialIndex = emissiveMaterial;
    model.primitives.push_back(std::move(emissiveBox));
    glm::mat4 emissiveTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.4f, 1.7f, -3.2f));
    emissiveTransform = glm::rotate(emissiveTransform, glm::radians(25.0f), glm::vec3(0.0f, 1.0f, 0.0f));
    emissiveTransform = glm::scale(emissiveTransform, glm::vec3(0.55f));
    {
        MeshInstance instance{emissiveTransform, static_cast<uint32_t>(model.primitives.size() - 1)};
        instance.name = "Emissive Cube";
        model.instances.push_back(std::move(instance));
    }

    // 半透明立方体
    MaterialData glass;
    GenerateCheckerTexture(glass.baseColorTexture);
    CreateWhiteTexture(glass.metallicRoughnessTexture);
    CreateFlatNormal(glass.normalTexture);
    glass.name = "玻璃";
    glass.baseColorFactor = glm::vec4(0.25f, 0.65f, 1.0f, 0.35f);
    glass.metallic = 0.0f;
    glass.roughness = 0.08f;
    glass.alphaMode = 2;
    glass.doubleSided = true;
    const uint32_t glassMaterial = static_cast<uint32_t>(model.materials.size());
    model.materials.push_back(std::move(glass));
    MeshPrimitive glassBox = model.primitives[boxPrimitive];
    glassBox.materialIndex = glassMaterial;
    model.primitives.push_back(std::move(glassBox));
    glm::mat4 glassTransform = glm::translate(glm::mat4(1.0f), glm::vec3(4.8f, 0.3f, 1.4f));
    glassTransform = glm::scale(glassTransform, glm::vec3(0.9f));
    {
        MeshInstance instance{glassTransform, static_cast<uint32_t>(model.primitives.size() - 1)};
        instance.name = "Glass Cube";
        model.instances.push_back(std::move(instance));
    }

    // Alpha Mask 镂空平面
    MaterialData cutout;
    GenerateCutoutTexture(cutout.baseColorTexture);
    CreateWhiteTexture(cutout.metallicRoughnessTexture);
    CreateFlatNormal(cutout.normalTexture);
    cutout.name = "镂空面板";
    cutout.baseColorFactor = glm::vec4(0.95f, 0.8f, 0.5f, 1.0f);
    cutout.metallic = 0.0f;
    cutout.roughness = 0.7f;
    cutout.alphaMode = 1;
    cutout.alphaCutoff = 0.5f;
    cutout.doubleSided = true;
    const uint32_t cutoutMaterial = static_cast<uint32_t>(model.materials.size());
    model.materials.push_back(std::move(cutout));

    MeshPrimitive quad;
    quad.materialIndex = cutoutMaterial;
    const glm::vec3 quadCorners[4] = {
        {-1.5f, -1.0f, 0.0f}, {1.5f, -1.0f, 0.0f}, {1.5f, 1.0f, 0.0f}, {-1.5f, 1.0f, 0.0f}};
    const glm::vec2 quadUVs[4] = {{0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}};
    for (int i = 0; i < 4; ++i) {
        ModelVertex vertex{};
        vertex.position = quadCorners[i];
        vertex.normal = glm::vec3(0.0f, 0.0f, 1.0f);
        vertex.uv = quadUVs[i];
        vertex.color = glm::vec4(1.0f);
        quad.vertices.push_back(vertex);
    }
    quad.indices = {0, 1, 2, 0, 2, 3};
    model.primitives.push_back(std::move(quad));
    glm::mat4 quadTransform = glm::translate(glm::mat4(1.0f), glm::vec3(2.4f, 1.6f, -2.2f));
    quadTransform = glm::rotate(quadTransform, glm::radians(-18.0f), glm::vec3(0.0f, 1.0f, 0.0f));
    {
        MeshInstance instance{quadTransform, static_cast<uint32_t>(model.primitives.size() - 1)};
        instance.name = "Cutout Panel";
        model.instances.push_back(std::move(instance));
    }

    // 延迟贴花：用一个扁平的体积盒投影到地面上。
    MaterialData decal;
    GenerateDecalTexture(decal.baseColorTexture);
    CreateWhiteTexture(decal.metallicRoughnessTexture);
    CreateFlatNormal(decal.normalTexture);
    decal.name = "贴花警示";
    decal.baseColorFactor = glm::vec4(1.0f);
    decal.metallic = 0.0f;
    decal.roughness = 0.55f;
    decal.alphaMode = 2;
    const uint32_t decalMaterial = static_cast<uint32_t>(model.materials.size());
    model.materials.push_back(std::move(decal));
    MeshPrimitive decalBox = model.primitives[boxPrimitive];
    decalBox.materialIndex = decalMaterial;
    model.primitives.push_back(std::move(decalBox));
    glm::mat4 decalTransform = glm::translate(glm::mat4(1.0f), glm::vec3(2.2f, -0.35f, 1.4f));
    decalTransform = glm::rotate(decalTransform, glm::radians(90.0f), glm::vec3(1.0f, 0.0f, 0.0f));
    decalTransform = glm::scale(decalTransform, glm::vec3(3.4f, 3.4f, 1.0f));
    {
        MeshInstance instance{decalTransform, static_cast<uint32_t>(model.primitives.size() - 1)};
        instance.name = "地面贴花";
        instance.decal = true;
        model.instances.push_back(std::move(instance));
    }
}

void BuildDefaultScene(ModelData& model) {
    model = ModelData{};

    MaterialData material;
    GenerateCheckerTexture(material.baseColorTexture);
    CreateWhiteTexture(material.metallicRoughnessTexture);
    CreateFlatNormal(material.normalTexture);
    material.name = "基础白模";
    material.metallic = 0.15f;
    material.roughness = 0.55f;

    MeshPrimitive cube = BuildCubePrimitive();
    cube.materialIndex = 0;

    model.materials.push_back(std::move(material));
    model.primitives.push_back(std::move(cube));
    {
        MeshInstance instance;
        instance.name = "Cube";
        model.instances.push_back(std::move(instance));
    }
    AppendDemoScene(model);
}

} // namespace vke
