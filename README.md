# ZZZ-Ellen-DesktopPet

基于 C++20、Slang 与 Direct3D 12 的《绝区零》**艾莲·乔（Ellen Joe）** Windows 原生 3D 桌面宠物。

桌宠默认以透明窗口运行在 Windows 桌面上，轮廓之外的点击直接穿透到底层窗口。支持**校服 / 女仆装**两套服装、站立与坐下休息的连续过渡、透明模式拎起与弹簧骨骼物理、可选的**圆形教室背景**、52 条中文事件语音与口型同步，以及流式 AI 对话、情绪朗读与本地麦克风语音输入。

> **资源获取**：为保持 Git 仓库轻量，模型、贴图与语音等二进制资产通过本仓库的 **GitHub Releases** 分发。运行前请下载 `ellen-assets.zip` 并解压到仓库根目录（生成 `assets/ellen/`）；如需修改或重新导出模型，可另行下载 Blender 源工程 `ellen-blender-scenes.zip`。

## 主要特性

- **原生 D3D12 卡通渲染**：使用 Slang 编写着色器，通过 Slang RHI（D3D12）渲染卡通分段阴影、脸部 SDF 光照图、金属与丝袜 MatCap、边缘光及描边。
- **桌面透明合成与精准点穿**：基于 DirectComposition 预乘 Alpha 合成，逐帧生成透明命中掩码，透明区域自动点击穿透，支持托盘一键「鼠标穿透（锁定操作）」。
- **统一站坐过渡与物理**：同一套骨架与连续动画时钟完成 **站立 ↔ 双脚着地坐稳 ↔ 翘腿吃棒棒糖** 的平滑插值（支持中途任意时刻无瞬移折返）；拖动拎起时启用 VRM 0.x 尾巴与裙摆弹簧骨骼和碰撞体解算。
- **可选圆形教室背景**：独立开关，不打断当前服装与站坐进度。开启后实时渲染教室、随风摆动的薄纱窗帘、窗外天空与 2048×2048 太阳阴影，并通过 GPU 后处理实现圆形边缘柔和模糊与透明渐隐。
- **事件语音与口型**：摸头、拎起、放下及站姿待机切换均可触发事件语音，XAudio2 实时播放并驱动 `A/I/U/E/O` 嘴部形态键。
- **AI 对话、TTS 与本地 STT**：内置 Dear ImGui 对话面板，支持 DeepSeek API 与 Codex 后端、角色设定与长期记忆、对话内指令换装/切动作；可选 GPT-SoVITS 情绪朗读（回退 Windows OneCore）和 `faster-whisper` 本地语音转写。

## 技术栈

- **运行时与界面**：C++20、Win32、DirectComposition、Dear ImGui、XAudio2
- **渲染与资产**：Slang、Slang RHI（D3D12）、tinygltf（GLB）
- **对话与语音服务**：Python 3、DeepSeek / Codex、GPT-SoVITS（可选）、faster-whisper（可选）
- **构建系统**：CMake 3.28+、MSVC（Visual Studio 2022）

## 资源目录结构

从 GitHub Releases 下载 `ellen-assets.zip` 并解压到仓库根目录（或可执行文件同级目录）后，目录结构如下：

```text
assets/
└── ellen/
    ├── models/
    │   ├── seated/          # School.glb, Maid.glb, Props.glb（纯坐姿回退模型）
    │   ├── standing/        # School.glb, Maid.glb（站姿待机与拎起弹簧骨骼模型）
    │   └── classroom/       # School.glb, Maid.glb, Classroom.glb, classroom.json, sky.png 等
    ├── textures/
    │   ├── shared/          # Female_Face_Lightmap.png, Eff_MatCap_019.png
    │   ├── school/          # EllenOnCampus_Body_{1,2,3}_{N,M,A}.png
    │   ├── maid/            # Ellen_Body_Map{1,2}_{N,M,A}.png
    │   └── stockings/       # MatCap.png, school/{A,M,N}.png, maid/{A,M,N}.png
    └── voices/              # catalog.json, mapping.json, Audio/*.wav（事件语音）
```

运行程序时会自动向上查找 `assets/`，也可以通过 `--assets <目录>` 显式指定；站姿与教室模型目录还可分别用 `--standing-assets <目录>` 和 `--classroom-assets <目录>` 单独覆盖。

## 构建与运行

### 环境要求

- Windows 10/11 x64
- Visual Studio 2022（包含「使用 C++ 的桌面开发」）
- CMake 3.28+
- Slang（可通过 Windows Vulkan SDK 安装，或传入 `-Dslang_DIR=<Slang CMake 路径>`）
- Python 3（仅在启用 AI 对话、TTS 或麦克风语音输入时需要）

### 编译与启动

CMake 会自动拉取固定版本的 `slang-rhi`、`tinygltf` 和 `Dear ImGui`：

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --target zzz-ellen-desktop-pet
.\build\Release\zzz-ellen-desktop-pet.exe
```

常用启动参数：

```powershell
# 默认透明桌宠启动（限制 60 FPS）
.\build\Release\zzz-ellen-desktop-pet.exe --fps 60

# 直接开启圆形教室背景并指定服装与姿势
.\build\Release\zzz-ellen-desktop-pet.exe --classroom --outfit school --fps 60
.\build\Release\zzz-ellen-desktop-pet.exe --classroom --outfit maid --pose seated --fps 60

# 指定自定义资源目录或独立配置目录
.\build\Release\zzz-ellen-desktop-pet.exe --assets .\assets --data-dir .\out\test-profile
```

### 打包独立运行目录

构建完成后，可将可执行文件、着色器、脚本、设定知识库与 `assets/ellen/` 一起安装到独立目录，整体复制到任意位置即可运行：

```powershell
cmake --install build --config Release --prefix out/runtime
.\out\runtime\zzz-ellen-desktop-pet.exe
```

如需指定外部资源路径打包，可在 CMake 配置时传入 `-DELLEN_ASSET_SOURCE=<资源目录>`。

## 桌面操作与配置

- **菜单与快捷键**：右击艾莲、按鼠标中键或按全局快捷键 `F1` 打开菜单，可换装、坐下休息/站起来、播放待机动作、开关教室背景、打开设置或退出。快捷键可在「设置」中修改。
- **站坐过渡与教室背景**：按 `Space`、`Enter`、`S` 切换站立与坐下休息；通过右键菜单、托盘菜单或「设置」随时开关「教室背景」（开启时按 `Esc` 也可关闭），不会重置服装与动作进度。
- **人物缩放**：鼠标悬停在艾莲上滚动滚轮，以 10% 为步长在 50%–150% 间缩放。
- **帧率与显示**：在「设置」中可配置 15–240 FPS 帧率上限（默认 30 FPS）以及右上角实时 FPS 开关。
- **系统托盘**：支持置顶和「鼠标穿透（锁定操作）」。开启穿透后所有点击落到下层窗口，右击托盘图标关闭穿透即可恢复。
- **配置目录**：原生设置默认保存在 `%LOCALAPPDATA%\ZZZ-Ellen-DesktopPet\ellen`（可通过 `--data-dir <目录>` 覆盖）。

## 事件语音

在艾莲头部附近绕圈或来回移动鼠标会触发摸头语音；拎起、放下及站姿待机切换也会按概率和冷却规则触发台词。语音播放期间驱动嘴部 `A/I/U/E/O` 形态键。

语音配置使用 `Voices/catalog.json` 和 `Voices/mapping.json`（优先读取用户配置目录，缺失时读取 `assets/ellen/voices/`）。自定义 WAV 可放入用户配置目录的 `Voices/Audio/` 下（支持 PCM 或 32 位浮点 WAV），JSON 修改约一秒后自动热加载。

## AI 对话、朗读与语音输入

在右键菜单选择「和艾莲聊天」打开对话面板，角色人设与世界观设定位于 [`knowledge/`](knowledge/README.md)。

### 配置聊天后端

可在设置界面切换后端，或在用户配置目录下编辑 `CodexChat/provider.json`：

```json
{
  "provider": "deepseek",
  "providers": {
    "deepseek": {
      "model": "deepseek-flash",
      "apiKeyEnv": "DEEPSEEK_API_KEY",
      "thinking": false
    }
  }
}
```

- **DeepSeek**：设置环境变量 `DEEPSEEK_API_KEY`，或在 Windows 凭据管理器中添加名为 `ZZZ-Ellen-DesktopPet/DeepSeek` 的普通凭据。
- **Codex**：将 `"provider"` 设为 `"codex"` 并使用本机已登录的 Codex CLI。
- **扩展后端**：在 [`tools/chat_backends.py`](tools/chat_backends.py) 实现 `ChatBackend` 并注册到 `BACKENDS` 即可接入其他模型服务。

### 语音朗读（TTS）

[`tools/tts_server.py`](tools/tts_server.py) 支持两种后端：

1. **Windows OneCore（开箱回退）**：无需额外权重，直接调用系统中文语音合成。
2. **GPT-SoVITS（可选，支持 5 种情绪路由）**：在用户配置目录的 `CodexChat/tts.json` 中配置 `pythonExecutable`、`gptSovitsRoot`、`gptSovitsConfig`、`emotionRefsPath`（或设置环境变量 `ELLEN_GPT_SOVITS_ROOT`、`ELLEN_GPT_SOVITS_CONFIG`、`ELLEN_EMOTION_REFS_JSON`），也可通过 `gptSovitsUrl` 连接外部 `api_v2.py`。

### 麦克风输入（STT）

按全局录音快捷键（默认 `Ctrl+Alt+V`）或点击面板「语音」开始/结束录音，支持后台自动发送、打开面板自动发送、转写后确认发送三种模式。

本地转写使用 [`tools/stt_server.py`](tools/stt_server.py) 与 `faster-whisper`：

```powershell
python -m pip install -r tools/requirements-stt.txt
```

可在用户配置目录的 `CodexChat/stt.json` 中配置 `pythonExecutable`、`model`（默认 `small`）、`downloadRoot` 及麦克风名称。

## 离屏渲染与自动化验证

```powershell
# 离屏渲染 PNG（支持 --outfit school|maid、--pose standing|seated|drag、--classroom、--render-time）
.\build\Release\zzz-ellen-desktop-pet.exe --outfit school --pose standing --render out\school-stand.png
.\build\Release\zzz-ellen-desktop-pet.exe --outfit maid --pose seated --classroom --render out\maid-classroom.png
.\build\Release\zzz-ellen-desktop-pet.exe --outfit maid --pose drag --render-time 0.75 --render out\maid-drag.png

# 自动化冒烟测试（窗口测试需要可见桌面）
.\build\Release\zzz-ellen-desktop-pet.exe --window-smoke
.\build\Release\zzz-ellen-desktop-pet.exe --classroom-smoke
.\build\Release\zzz-ellen-desktop-pet.exe --voice-smoke --outfit maid --pose standing
```

## 辅助工具

- **Blender 场景导出**：[`tools/export_classroom.py`](tools/export_classroom.py) 可从 `ellen-blender-scenes.zip` 中的 Blender 场景工程导出统一站坐与教室 GLB 资源到 `assets/ellen/models/classroom`（支持 `--blend`、`--maid-blend`、`--assets`、`--school-pmx`、`--maid-pmx` 参数）。

## 免责声明

本项目为非官方粉丝技术向开源桌宠项目，与《绝区零》（Zenless Zone Zero）及米哈游（miHoYo / HoYoverse）无任何隶属或合作关系。角色形象与设定版权归原作者所有，仅供学习与技术交流，请勿用于任何商业用途。
