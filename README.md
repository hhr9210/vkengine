# vkengine

一个 C++17 / Vulkan 实时渲染引擎，包含前向与混合延迟两条渲染路径、完整的 PBR/IBL 光照栈、实验性光追预览，以及基于 ImGui 的场景编辑器。

运行时依赖全部以源码形式随仓库提供（Vulkan-Headers、GLM、Assimp、ImGui、stb、cgltf、ImGuizmo）；着色器编译需要 glslang（见「构建」一节），仓库不提交任何二进制产物。

## 特性

- **渲染路径**：前向渲染；混合延迟（G-Buffer + 延迟光照，透明物体前向叠加）
- **透明**：加权混合 OIT（WBOIT），透明物体无需逐物体排序；需要 1x 采样，MSAA 开启时自动回退距离排序
- **光照**：PBR、IBL、方向光级联阴影（PCSS）、聚光/点光阴影、Clustered 光照（compute 分配）
- **全局效果**：SSAO、SSR、SSGI、平面反射、延迟贴花、虚拟纹理
- **几何**：GPU-driven 视锥剔除 + 间接绘制、实例化、网格 LOD、遮挡剔除（低分辨率深度回读）
- **后处理**：Bloom、自动曝光、AgX/ACES/Reinhard 色调映射、FXAA/TAA、景深、运动模糊、调色
- **NPR**：卡通色阶 + 屏幕空间描边
- **实验性光追**：Beauty / Path Tracing / Volume / Whitted（需要支持光追扩展的设备）
- **编辑器**：ImGui 面板、场景树与组件、材质编辑、资产预览、着色器热重载
- **工程化**：GUID 资产数据库、异步导入缓存与资产工作线程、批量纹理上传、截图回归

## 目录结构

```
vkengine/
├─ src/
│  ├─ main.cpp              命令行解析与入口
│  ├─ app/                  应用层：窗口、相机、主循环（Application）
│  ├─ core/                 相机、窗口、日志等基础设施
│  ├─ assets/               资产数据库（GUID）与导入缓存
│  ├─ scene/                场景中立数据类型（材质/网格描述）
│  ├─ editor/               ImGui 编辑器与各面板
│  ├─ shaders/              GLSL 源码
│  │  └─ common/            共享模块（scene / pbr / shadow / cluster / lighting / material）
│  └─ renderer/             渲染器
│     ├─ Renderer*.cpp      初始化、帧循环、场景操作、GPU 工具、UI 桥接
│     ├─ frame/             每帧上下文与 uniform 填充
│     ├─ passes/            阴影、G-Buffer、延迟光照、后处理、资源管理
│     ├─ pipelines/         管线布局与创建
│     ├─ gpu/               图像/缓冲工具、纹理批量上传
│     ├─ ibl/               环境贴图与 IBL 生成
│     ├─ loader/            模型加载（Assimp / cgltf）
│     ├─ rt/                加速结构与光追通道
│     └─ scene/             场景资源、资产与场景读写
├─ assets/                  运行时资产
│  ├─ models/ textures/     模型与贴图
│  ├─ fonts/                编辑器字体
│  └─ shaders/              glslang 编译产物（.spv，构建时生成，不入库）
├─ tests/
│  ├─ baseline/             截图回归基线
│  └─ compare_capture.ps1   PPM 对比脚本（带容差）
├─ tools/glslang/           着色器编译器（本地自备，不入库）
├─ third_party/             Assimp / GLM / Vulkan-Headers / ImGui / stb / cgltf / ImGuizmo
├─ CMakeLists.txt
└─ build.bat                一键配置并构建
```

构建时 `src/shaders/*.{vert,frag,comp,rgen,...}` 由 glslang 编译到 `assets/shaders/*.spv`，并增量跟踪 `common/*.glsl` 依赖。

## 构建

要求：Windows 10/11、Visual Studio 2019+（MSVC）、CMake ≥ 3.20、Ninja、支持 Vulkan 的显卡驱动，以及 `glslangValidator`（安装 Vulkan SDK 即自带，或在 `tools/glslang/bin/glslang.exe` 自备一份）。

```powershell
.\build.bat
.\build\bin\vkengine.exe
```

## 运行参数

| 参数 | 说明 |
| --- | --- |
| `--frames N` | 渲染 N 帧后退出（0 表示不限制） |
| `--model PATH` | 启动时加载模型（gltf/glb/obj/fbx） |
| `--scene PATH` | 启动时加载场景文件 |
| `--env PATH` | 加载 HDR 环境贴图（等距柱状 .hdr） |
| `--deferred` | 启用混合延迟渲染 |
| `--oit` | 启用加权混合 OIT（需要 1x 采样，会同步关闭 MSAA） |
| `--ssgi` | 启用屏幕空间全局光照 |
| `--outline` | 启用 NPR 屏幕空间描边 |
| `--toon-bands N` | 卡通着色色阶数 |
| `--rt` / `--rt-mode N` | 启用光追预览 / 选择模式（0 Beauty、1 Path Tracing、2 Volume、3 Whitted） |
| `--validation` | 启用 Vulkan 校验层（需已安装 Vulkan SDK） |
| `--capture PATH` | 第 30 帧保存画面为 PPM |
| `--help` | 查看帮助 |

## 截图回归

```powershell
# 生成（或更新）基线
.\build\bin\vkengine.exe --frames 60 --deferred --capture tests\baseline\deferred.ppm

# 采集新画面并与基线对比（差异像素占比超阈值时返回非 0）
.\build\bin\vkengine.exe --frames 60 --deferred --capture tests\baseline\tmp.ppm
powershell -ExecutionPolicy Bypass -File tests\compare_capture.ps1 `
    -Reference tests\baseline\deferred.ppm -Actual tests\baseline\tmp.ppm
```

## 仓库说明

- `build/`、运行时缓存 `.vke_cache/`、日志与编辑器布局文件不入库。
- 仓库只提交源码：构建产物（`build/`、`assets/shaders/*.spv`）与 glslang 可执行文件均不入库。
- 第三方库仅保留构建必需的文件（例如 GLM 的文档/测试、Vulkan-Headers 的 registry、Assimp 的测试模型与 port 已排除）；克隆后配合 Vulkan SDK 即可构建。
