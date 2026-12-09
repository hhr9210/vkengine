#include "app/Application.h"

#include <cstdlib>
#include <cstring>

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    vke::AppOptions options;

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            options.maxFrames = static_cast<uint32_t>(std::atoi(argv[++i]));
        } else if (std::strcmp(argv[i], "--model") == 0 && i + 1 < argc) {
            options.modelPath = argv[++i];
        } else if (std::strcmp(argv[i], "--scene") == 0 && i + 1 < argc) {
            options.scenePath = argv[++i];
        } else if (std::strcmp(argv[i], "--env") == 0 && i + 1 < argc) {
            options.environmentPath = argv[++i];
        } else if (std::strcmp(argv[i], "--validation") == 0) {
            options.enableValidation = true;
        } else if (std::strcmp(argv[i], "--deferred") == 0) {
            options.deferred = true;
        } else if (std::strcmp(argv[i], "--rt") == 0) {
            options.rayTracing = true;
        } else if (std::strcmp(argv[i], "--ssgi") == 0) {
            options.ssgi = true;
        } else if (std::strcmp(argv[i], "--oit") == 0) {
            options.oit = true;
        } else if (std::strcmp(argv[i], "--outline") == 0) {
            options.outline = true;
        } else if (std::strcmp(argv[i], "--toon-bands") == 0 && i + 1 < argc) {
            options.toonBands = std::atoi(argv[++i]);
        } else if (std::strcmp(argv[i], "--rt-mode") == 0 && i + 1 < argc) {
            // 0 Beauty / 1 Path Tracing / 2 Volume / 3 Whitted，隐含开启光追预览。
            options.rayTracingMode = std::atoi(argv[++i]);
            options.rayTracing = true;
        } else if (std::strcmp(argv[i], "--capture") == 0 && i + 1 < argc) {
            options.capturePath = argv[++i];
        } else if (std::strcmp(argv[i], "--help") == 0) {
            std::printf("用法: vkengine [--frames N] [--model PATH] [--scene PATH] [--env PATH] [--capture PATH] [--validation] [--deferred] [--oit] [--ssgi] [--outline] [--toon-bands N] [--rt] [--rt-mode N]\n"
                        "  --frames N    渲染 N 帧后自动退出（0 表示不限制）\n"
                        "  --model PATH  启动时加载模型（gltf/glb/obj/fbx）\n"
                        "  --scene PATH  启动时加载场景文件（模型变化时异步加载）\n"
                        "  --env PATH    启动时加载 HDR 环境贴图（等距柱状 .hdr）\n"
                        "  --capture PATH 在第 30 帧保存画面（PPM，用于回归对比）\n"
                        "  --validation  启用 Vulkan 校验层（需要已安装 Vulkan SDK）\n"
                        "  --deferred    启动时启用混合延迟渲染\n"
                        "  --oit         启动时启用加权混合 OIT（自动关闭 MSAA）\n"
                        "  --ssgi        启动时启用屏幕空间全局光照\n"
                        "  --outline     启动时启用 NPR 屏幕空间描边\n"
                        "  --toon-bands N 卡通着色色阶数\n"
                        "  --rt          启动时启用光追预览\n"
                        "  --rt-mode N   光追模式：0 Beauty / 1 Path Tracing / 2 Volume / 3 Whitted\n");
            return 0;
        }
    }

    vke::Application app;
    if (!app.Init(options)) {
        return 1;
    }
    app.Run();
    app.Shutdown();
    return 0;
}
