cmake_minimum_required(VERSION 3.20)
project(vkengine LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Vulkan 头文件与 glm 随仓库提供，不依赖系统安装的 Vulkan SDK
set(VULKAN_HEADERS_INCLUDE "${CMAKE_CURRENT_SOURCE_DIR}/third_party/Vulkan-Headers/include")
set(GLM_INCLUDE "${CMAKE_CURRENT_SOURCE_DIR}/third_party/glm")
set(STB_INCLUDE "${CMAKE_CURRENT_SOURCE_DIR}/third_party/stb")
set(CGLTF_INCLUDE "${CMAKE_CURRENT_SOURCE_DIR}/third_party/cgltf")
set(IMGUI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui")
set(IMGUIZMO_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/imguizmo")
set(JSON_INCLUDE "${CMAKE_CURRENT_SOURCE_DIR}/third_party/json")
set(ASSIMP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/assimp")

# Assimp：只编译 OBJ / FBX 导入器，关闭工具、样例、测试与导出器，控制体积与构建时间。
set(ASSIMP_BUILD_ALL_IMPORTERS_BY_DEFAULT OFF CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_OBJ_IMPORTER ON CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_FBX_IMPORTER ON CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_ALL_EXPORTERS_BY_DEFAULT OFF CACHE BOOL "" FORCE)
set(ASSIMP_NO_EXPORT ON CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_ASSIMP_TOOLS OFF CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_SAMPLES OFF CACHE BOOL "" FORCE)
set(ASSIMP_INSTALL OFF CACHE BOOL "" FORCE)
set(ASSIMP_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_ZLIB ON CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
add_subdirectory("${ASSIMP_DIR}" EXCLUDE_FROM_ALL)

set(IMGUI_SOURCES
    "${IMGUI_DIR}/imgui.cpp"
    "${IMGUI_DIR}/imgui_draw.cpp"
    "${IMGUI_DIR}/imgui_tables.cpp"
    "${IMGUI_DIR}/imgui_widgets.cpp"
    "${IMGUI_DIR}/backends/imgui_impl_win32.cpp"
    "${IMGUI_DIR}/backends/imgui_impl_vulkan.cpp"
)

add_executable(vkengine
    src/main.cpp
    src/app/Application.cpp
    src/core/Camera.cpp
    src/core/Log.cpp
    src/core/Window.cpp
    src/editor/EditorUI.cpp
    src/editor/EditorUICommon.cpp
    src/editor/EditorSelection.cpp
    src/editor/panels/HierarchyPanel.cpp
    src/editor/panels/ViewportPanel.cpp
    src/editor/panels/InspectorPanel.cpp
    src/editor/panels/RenderSettingsPanel.cpp
    src/editor/panels/AssetBrowserPanel.cpp
    src/editor/panels/ConsoleDebugPanel.cpp
    src/assets/AssetDatabase.cpp
    src/assets/AssetImportCache.cpp
    src/renderer/VulkanFunctions.cpp
    src/renderer/VulkanContext.cpp
    src/renderer/Swapchain.cpp
    src/renderer/Renderer.cpp
    src/renderer/RendererScene.cpp
    src/renderer/RendererGpu.cpp
    src/renderer/RendererUi.cpp
    src/renderer/gpu/GpuImageUtils.cpp
    src/renderer/gpu/TextureUpload.cpp
    src/renderer/frame/FrameUniforms.cpp
    src/renderer/ibl/EnvironmentResources.cpp
    src/renderer/pipelines/PipelineSetup.cpp
    src/renderer/scene/SceneAssets.cpp
    src/renderer/scene/AsyncAssetLoad.cpp
    src/renderer/scene/SceneIO.cpp
    src/renderer/passes/RenderPassSetup.cpp
    src/renderer/passes/ShadowPass.cpp
    src/renderer/passes/ShadowResources.cpp
    src/renderer/passes/ScenePass.cpp
    src/renderer/passes/SceneResources.cpp
    src/renderer/passes/DeferredPass.cpp
    src/renderer/passes/PostChain.cpp
    src/renderer/passes/PostResources.cpp
    src/renderer/rt/AccelerationStructure.cpp
    src/renderer/rt/RayTracingPass.cpp
    src/renderer/loader/ModelLoader.cpp
    src/renderer/loader/AssimpLoader.cpp
    src/renderer/ibl/IblGenerator.cpp
    ${IMGUI_SOURCES}
    ${IMGUIZMO_DIR}/ImGuizmo.cpp
)

# ---- 着色器编译：纳入构建图，按源文件时间戳增量编译 ----
# 仓库不携带编译产物：优先使用系统中由 Vulkan SDK 提供的 glslangValidator。
set(SHADER_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src/shaders")
set(SHADER_OUTPUT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/assets/shaders")
find_program(GLSLANG_EXECUTABLE NAMES glslangValidator glslang)
if (NOT GLSLANG_EXECUTABLE)
    # 本地开发便利：允许自行放置 tools/glslang/bin/glslang.exe（该目录不入库）。
    set(GLSLANG_EXECUTABLE "${CMAKE_CURRENT_SOURCE_DIR}/tools/glslang/bin/glslang.exe")
endif ()
file(MAKE_DIRECTORY "${SHADER_OUTPUT_DIR}")
if (EXISTS "${GLSLANG_EXECUTABLE}")
    file(GLOB SHADER_SOURCES CONFIGURE_DEPENDS
        "${SHADER_SOURCE_DIR}/*.vert"
        "${SHADER_SOURCE_DIR}/*.frag"
        "${SHADER_SOURCE_DIR}/*.comp"
        "${SHADER_SOURCE_DIR}/*.rgen"
        "${SHADER_SOURCE_DIR}/*.rmiss"
        "${SHADER_SOURCE_DIR}/*.rchit"
        "${SHADER_SOURCE_DIR}/*.rahit"
        "${SHADER_SOURCE_DIR}/*.rint"
        "${SHADER_SOURCE_DIR}/*.rcall"
    )
    # 共享 GLSL 模块：任一改动都会触发使用它们的着色器重编译。
    file(GLOB SHADER_INCLUDES CONFIGURE_DEPENDS "${SHADER_SOURCE_DIR}/common/*.glsl")
    set(SHADER_OUTPUTS)
    foreach (SHADER_SOURCE ${SHADER_SOURCES})
        get_filename_component(SHADER_NAME "${SHADER_SOURCE}" NAME)
        get_filename_component(SHADER_EXT "${SHADER_SOURCE}" EXT)
        # 基础光栅着色器保持 vulkan1.0，compute / 光追需要 SPIR-V 1.5（vulkan1.2）。
        if (SHADER_EXT STREQUAL ".vert" OR SHADER_EXT STREQUAL ".frag")
            set(SHADER_TARGET_ENV "vulkan1.0")
        else ()
            set(SHADER_TARGET_ENV "vulkan1.2")
        endif ()
        set(SHADER_OUTPUT "${SHADER_OUTPUT_DIR}/${SHADER_NAME}.spv")
        add_custom_command(
            OUTPUT "${SHADER_OUTPUT}"
            COMMAND "${GLSLANG_EXECUTABLE}" -V --target-env ${SHADER_TARGET_ENV}
                    -I"${SHADER_SOURCE_DIR}"
                    "${SHADER_SOURCE}" -o "${SHADER_OUTPUT}"
            DEPENDS "${SHADER_SOURCE}" ${SHADER_INCLUDES}
            COMMENT "Compiling shader ${SHADER_NAME}"
            VERBATIM
        )
        list(APPEND SHADER_OUTPUTS "${SHADER_OUTPUT}")
    endforeach ()
    # OIT 变体：同一份 mesh.frag 用 -DVKE_OIT=1 编译成双颜色附件版本。
    set(OIT_SHADER_SOURCE "${SHADER_SOURCE_DIR}/mesh.frag")
    set(OIT_SHADER_OUTPUT "${SHADER_OUTPUT_DIR}/mesh_oit.frag.spv")
    add_custom_command(
        OUTPUT "${OIT_SHADER_OUTPUT}"
        COMMAND "${GLSLANG_EXECUTABLE}" -V --target-env vulkan1.0
                -I"${SHADER_SOURCE_DIR}" -DVKE_OIT=1
                "${OIT_SHADER_SOURCE}" -o "${OIT_SHADER_OUTPUT}"
        DEPENDS "${OIT_SHADER_SOURCE}" ${SHADER_INCLUDES}
        COMMENT "Compiling shader mesh.frag (OIT variant)"
        VERBATIM
    )
    list(APPEND SHADER_OUTPUTS "${OIT_SHADER_OUTPUT}")
    add_custom_target(shaders ALL DEPENDS ${SHADER_OUTPUTS})
    add_dependencies(vkengine shaders)
else ()
    message(WARNING "未找到 glslangValidator/glslang，跳过着色器编译（安装 Vulkan SDK，或自行放置 tools/glslang/bin/glslang.exe）")
endif ()

target_include_directories(vkengine PRIVATE src "${VULKAN_HEADERS_INCLUDE}" "${GLM_INCLUDE}"
    "${STB_INCLUDE}" "${CGLTF_INCLUDE}" "${IMGUI_DIR}" "${IMGUI_DIR}/backends"
    "${IMGUIZMO_DIR}" "${JSON_INCLUDE}")
target_compile_definitions(vkengine PRIVATE
    VK_NO_PROTOTYPES
    VK_USE_PLATFORM_WIN32_KHR
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
)

if (MSVC)
    target_compile_options(vkengine PRIVATE /utf-8 /W4)
    set_source_files_properties(${IMGUI_SOURCES} PROPERTIES COMPILE_OPTIONS "/W0")
    set_source_files_properties("${IMGUIZMO_DIR}/ImGuizmo.cpp" PROPERTIES COMPILE_OPTIONS "/W0")
endif()

target_link_libraries(vkengine PRIVATE user32 dwmapi assimp::assimp)

set_target_properties(vkengine PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# 将着色器产物部署到可执行文件同级的 assets 目录
add_custom_command(TARGET vkengine POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/assets"
        "$<TARGET_FILE_DIR:vkengine>/assets"
)
