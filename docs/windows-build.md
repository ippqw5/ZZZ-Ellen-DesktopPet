# Windows 开发指南

[项目首页](../README.md) · [Agent 与语音](windows-agent.md)

## 源码入口

| 路径 | 职责 |
| --- | --- |
| `src/main.cpp` | 命令行、运行资源查找、桌宠及离屏渲染入口 |
| `src/desktop/` | Win32 窗口、DirectComposition 合成、托盘、姿态状态机、ImGui 设置、配置与冒烟测试 |
| `src/characters/` | 角色规格、校服与女仆装定义、材质和资源路径 |
| `src/scene/` | GLB 加载、骨架与站坐过渡、口型形态键、VRM 0.x 弹簧骨骼 |
| `src/render/`、`shaders/` | 相机、Slang / D3D12 渲染、材质、自阴影、描边与透明命中掩码 |
| `src/voice/` | XAudio2 事件语音和口型、麦克风、VAD、STT/TTS 语音循环 |
| `src/agent/` | Agent 子进程、会话面板、本地控制与记忆 HTTP 服务 |
| `tools/`、`knowledge/` | Python Agent 宿主与适配器、MCP、语音服务、资源导出和共用设定 |
| `cmake/` | 依赖版本与 Windows 运行时打包规则 |
| `android/` | Android 应用、WebGL 渲染器、构建脚本和真机基准 |

渲染器通过 Slang RHI 使用 D3D12。2048×2048 自阴影和 3-MRT 4×MSAA GBuffer 经过全屏 Deferred Resolve、LUT 和屏幕空间深度边缘光，配合脸部 SDF 光照、金属与丝袜 MatCap。DirectComposition 将透明输出合成到桌面。

## 资源目录结构

从 GitHub Releases 下载 `ZZZ-Ellen-DesktopPet-win64.zip` 后，包内 `assets/` 目录结构如下。从源码构建时，可将整个目录复制到仓库根目录。

```text
assets/
└── ellen/
    ├── models/
    │   ├── seated/          # School.glb, Maid.glb, Props.glb（纯坐姿回退模型）
    │   ├── standing/        # School.glb, Maid.glb（站姿待机与拎起弹簧骨骼模型）
    │   ├── classroom/       # School.glb, Maid.glb（统一站坐过渡、座椅与棒棒糖模型）
    │   └── accessories/     # watermelon_helmet.glb（可选西瓜头盔配饰）
    ├── textures/
    │   ├── shared/          # Female_Face_Lightmap.png, Eff_MatCap_019.png
    │   ├── school/          # EllenOnCampus_Body_{1,2,3}_{N,M,A}.png
    │   ├── maid/            # Ellen_Body_Map{1,2}_{N,M,A}.png
    │   └── stockings/       # MatCap.png, school/{A,M,N}.png, maid/{A,M,N}.png
    └── voices/              # catalog.json, mapping.json, *.wav（52 条中文事件语音）
```

运行程序时会自动向上查找 `assets/`，也可以通过 `--assets <目录>` 显式指定。站姿与统一站坐模型目录还可分别用 `--standing-assets <目录>` 和 `--unified-assets <目录>` 单独覆盖。

## 构建与运行

### 环境要求

- Windows 10/11 x64
- Visual Studio 2022（包含「使用 C++ 的桌面开发」）
- CMake 3.28+
- Slang（可通过 Windows Vulkan SDK 安装，或传入 `-Dslang_DIR=<Slang CMake 路径>`）
- Python 3.10+（仅在使用 GPT-SoVITS 或麦克风转写时需要，可用 `tools/setup-python.ps1` 一键配置）

### 编译与启动

CMake 会自动拉取固定版本的 `slang-rhi`、`tinygltf` 和 `Dear ImGui`。

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --target zzz-ellen-desktop-pet
.\build\Release\zzz-ellen-desktop-pet.exe
```

可在启动时覆盖帧率、服装、姿势和配置目录。

```powershell
# 默认透明桌宠启动（限制 60 FPS）
.\build\Release\zzz-ellen-desktop-pet.exe --fps 60

# 启动时指定服装、初始姿势或佩戴西瓜头盔（可用 --no-watermelon-helmet 显式关闭）
.\build\Release\zzz-ellen-desktop-pet.exe --outfit school --fps 60
.\build\Release\zzz-ellen-desktop-pet.exe --outfit maid --pose seated --watermelon-helmet --fps 60

# 指定自定义资源目录或独立配置目录
.\build\Release\zzz-ellen-desktop-pet.exe --assets .\assets --data-dir .\out\test-profile
```

### 打包独立运行目录

构建完成后，可将可执行文件、着色器、脚本、设定知识库与 `assets/ellen/` 一起安装到独立目录，安装目录可直接运行。

```powershell
cmake --install build --config Release --prefix out/runtime
.\out\runtime\zzz-ellen-desktop-pet.exe
```

工作树可以复用已有的 `assets` 目录。`--assets` 控制运行时资源来源，`ELLEN_ASSET_SOURCE` 控制安装打包的资源来源，两者均指向含 `ellen/` 的目录。

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 "-DELLEN_ASSET_SOURCE=D:/path/to/assets"
cmake --build build --config Release --target zzz-ellen-desktop-pet
.\build\Release\zzz-ellen-desktop-pet.exe --assets 'D:/path/to/assets'
```

## 离屏渲染与自动化验证

```powershell
New-Item -ItemType Directory -Force out | Out-Null

# 离屏渲染 PNG（支持 --outfit school|maid、--pose standing|seated|drag、--watermelon-helmet、--render-time）
.\build\Release\zzz-ellen-desktop-pet.exe --outfit school --pose standing --render out\school-stand.png
.\build\Release\zzz-ellen-desktop-pet.exe --outfit school --pose standing --watermelon-helmet --render out\school-stand-helmet.png
.\build\Release\zzz-ellen-desktop-pet.exe --outfit maid --pose seated --render out\maid-seated.png
.\build\Release\zzz-ellen-desktop-pet.exe --outfit maid --pose drag --render-time 0.75 --render out\maid-drag.png

# 自动化冒烟测试（窗口测试需要可见桌面）
.\build\Release\zzz-ellen-desktop-pet.exe --window-smoke
.\build\Release\zzz-ellen-desktop-pet.exe --seat-smoke
.\build\Release\zzz-ellen-desktop-pet.exe --voice-smoke --outfit maid --pose standing
.\build\Release\zzz-ellen-desktop-pet.exe --agent-smoke
```

改动站坐、窗口或渲染时，用 `--outfit school|maid`、`--pose standing|seated`、`--ortho|--perspective` 覆盖相关组合。材质、阴影和透明边缘可用同机位 PNG 对照。`--data-dir` 可用于隔离配置。

## 辅助工具

- **Python 环境配置**。运行 `.\tools\setup-python.ps1` 或 `.\tools\setup-python.bat`。安装档位和便携包的用法见 [Agent 与语音](windows-agent.md)。
- **Blender 场景导出**。`tools/export_classroom.py` 可从 `ellen-blender-scenes.zip` 中的 Blender 场景工程导出统一站坐（角色、座椅与棒棒糖）GLB 资源到 `assets/ellen/models/classroom`（支持 `--blend`、`--maid-blend`、`--assets`、`--school-pmx`、`--maid-pmx` 参数）。
- **西瓜头盔配饰生成**。`tools/generate_watermelon_helmet.py`（依赖 Python `numpy` 与 `Pillow`）可程序化生成带斑驳瓜皮与哑光灰橡胶护边的开放式西瓜头盔 GLB，默认输出至 `assets/ellen/models/accessories/watermelon_helmet.glb`（支持 `--output`、`--save-texture`）。
