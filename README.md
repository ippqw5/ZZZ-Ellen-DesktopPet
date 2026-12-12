<div align="center">

<img src="media/ellen-icon.png" width="112" alt="ZZZ-Ellen-DesktopPet Icon" />

# ZZZ-Ellen-DesktopPet

**基于 C++20、Slang 与 Direct3D 12 的《绝区零》艾莲·乔（Ellen Joe）Windows 原生 3D 桌面宠物**

![Platform](https://img.shields.io/badge/Platform-Windows%20x64-1e2230?style=flat-square&logo=windows&logoColor=white)
![Language](https://img.shields.io/badge/C%2B%2B-20-1e2230?style=flat-square&logo=cplusplus&logoColor=white)
![Graphics](https://img.shields.io/badge/Renderer-Slang%20%C2%B7%20D3D12-E84072?style=flat-square)
![Agents](https://img.shields.io/badge/Agents-Codex%20%C2%B7%20DSH%20%C2%B7%20Antigravity%20%C2%B7%20ACP-3b82f6?style=flat-square)
![Voice](https://img.shields.io/badge/Voice-faster--whisper%20%C2%B7%20GPT--SoVITS-8b5cf6?style=flat-square)
![License](https://img.shields.io/badge/License-GPL--3.0-22c55e?style=flat-square)

[快速开始](#快速开始免编译) · [动态效果](#动态效果) · [主要特性](#主要特性) · [架构概览](#架构概览) · [桌面操作](#桌面操作与配置) · [Agent 与语音](#通用-agent-文字语音与活动) · [Android 版](#android-版) · [构建与运行](#构建与运行)

<br />

<img src="media/showcase-hero.webp" width="100%" alt="Ellen Joe 3D Showcase: School & Maid Outfits, Standing & Seated" />

<sub>原生 D3D12 4×MSAA 卡通渲染 · 校服 / 女仆装双服装 · 站立待机与坐姿休息（含座椅与棒棒糖）</sub>

</div>

<br />

桌宠以透明窗口运行在 Windows 桌面上，轮廓之外的点击直接穿透到底层窗口。支持**校服 / 女仆装**两套服装、站立与坐下休息的连续过渡（坐下自动显示座椅与棒棒糖、站起隐藏）、拎起与 VRM 弹簧骨骼物理、52 条中文事件语音与口型同步，以及可选的多后端通用 AI Agent（Codex / DSH / Antigravity / 自定义 ACP）文字、语音与 MCP 控制。

> [!IMPORTANT]
> **下载说明**：前往本仓库 **GitHub Releases** 下载 **`ZZZ-Ellen-DesktopPet-win64.zip`**（已内置可执行程序、渲染运行库及全部模型/贴图/事件语音资产）。
> - **普通用户（免编译直接运行）**：解压后双击 `zzz-ellen-desktop-pet.exe` 即可运行，详见 [快速开始（免编译）](#快速开始免编译)。
> - **开发者（从源码构建）**：将压缩包内的 `assets/` 目录复制到仓库根目录后再按 [构建与运行](#构建与运行) 编译；如需修改或重新导出模型，可另行从 Releases 下载 Blender 源工程 `ellen-blender-scenes.zip`。

## 动态效果

<div align="center">
<table>
  <tr>
    <td align="center" width="50%">
      <img src="media/demo-seat-transition.webp" width="380" alt="Unified Stand and Seat Transition Demo" />
      <br />
      <b>站坐连续过渡 · 座椅与棒棒糖自动显隐</b>
      <br />
      <sub>同一套骨架平滑插值，中途任意时刻可无瞬移折返</sub>
    </td>
    <td align="center" width="50%">
      <img src="media/demo-pickup-physics.webp" width="380" alt="Pickup Motion and VRM Spring-Bone Physics Demo" />
      <br />
      <b>拎起交互 · VRM 0.x 弹簧骨骼物理</b>
      <br />
      <sub>拖动拎起实时解算尾巴、头发与裙摆碰撞体物理</sub>
    </td>
  </tr>
</table>
</div>

## 快速开始（免编译）

无需安装 Visual Studio、CMake 或 Vulkan SDK，下载预编译便携包即可直接体验：

### 运行环境

- **系统**：Windows 10 / 11 x64（显卡驱动支持 Direct3D 12）
- **运行库**：多数 Windows 电脑已自带；若首次双击提示缺少 `VCRUNTIME140.dll` 或 `MSVCP140.dll`，安装微软官方 [Visual C++ 2015–2022 Redistributable (x64)](https://aka.ms/vs/17/release/vc_redist.x64.exe) 即可

### 三步启动（纯 3D 桌宠模式）

1. 前往本仓库 **GitHub Releases** 下载便携包 **`ZZZ-Ellen-DesktopPet-win64.zip`**（已内置程序、Slang/DXC 运行库及全部模型、贴图和事件语音）。
2. 将压缩包解压到任意目录（会生成 `ZZZ-Ellen-DesktopPet/` 文件夹）。
3. 双击目录内的 **`zzz-ellen-desktop-pet.exe`** 即可启动。

> [!TIP]
> - 所有设置默认便携保存在可执行文件同级的 `config/ellen/` 目录，不写注册表、无需管理员权限；删除文件夹即可完全卸载。
> - 未安装 Python 或 AI Agent 时可正常体验完整 3D 桌宠（换装、站坐、拎起物理、52 条事件语音与口型同步）；也可在「设置 → Agent」中关闭「启用 Agent 交互」隐藏底部悬浮胶囊。
> - 常用操作：右击艾莲或按 `F1` 打开菜单，按 `Space` / `Enter` / `S` 切换站立与坐下休息，鼠标悬停滚轮缩放，详见 [桌面操作与配置](#桌面操作与配置)。

### 接入 Agent 与 DSH

Windows 构建在程序旁的 `agent-python/` 内提供 Agent 桥接运行时。安装对应的 CLI 后，即可在「设置 → Agent → 后端配置」添加后端并使用文字对话和 MCP，无需安装系统 Python。

1. 安装 Node.js 和 DSH（`npm install -g @deepseek-ai/dsh`），在「后端配置」点「刷新」和「+ 添加 DSH」，再将 DSH 设为当前后端。
2. 自动检测会查桌宠继承的 `PATH`、Windows 当前登记的系统与用户 `PATH`，以及 npm 全局安装路径（`NPM_CONFIG_PREFIX`、`dsh.cmd` 同级和默认的 `%APPDATA%\npm`）。如果仍未检测到，点「+ 自定义 ACP」，将启动命令填为 `dsh --profile acp`。
3. 如果桌宠无法解析命令，可在终端用 `where.exe node` 和 `npm root -g` 查到路径，然后填写 `"C:\实际路径\node.exe" "C:\npm全局模块目录\@deepseek-ai\dsh\lib\bin.js" --profile acp`。桌宠会启动 ACP 子进程并通过标准输入输出通信。`dsh web` 启动的是浏览器服务，桌宠不会连接该服务的端口。

### 可选：一键配置语音 Python 环境

需要本地麦克风转写或 GPT-SoVITS 时，双击 **`setup-python.bat`**（或运行 `.\setup-python.ps1`），按需求选择档位。脚本使用独立的 `.venv\` 和同一份 `config/ellen/chat/` 配置，支持从低档升级到高档。

| 档位 | 参数名 | 依赖要求 | 解锁能力 |
| :---: | :--- | :--- | :--- |
| **0** | *(无需运行脚本)* | 便携包自带 Agent 运行时 | 3D 桌宠、事件语音、Agent 文字对话、MCP 和 OneCore 中文朗读 |
| **1** | `agent` | **Python 3.10+**（0 个 pip 包） | 创建后续语音档位使用的独立环境 |
| **2** | `stt-cpu` | 档位 1 + `faster-whisper==1.2.1` | 额外解锁本地麦克风语音转写（CPU `int8`，无 NVIDIA 独显可用） |
| **3** | `stt-cuda` | 档位 2 + `nvidia-cublas-cu12` / `cudnn-cu12` | NVIDIA GPU 加速语音转写（`cuda/float16`，免装系统 CUDA Toolkit；无 GPU 自动回退 CPU） |
| **4** | `gpt-sovits` | 档位 3 + 已有 GPT-SoVITS API 或本地环境 | 接入艾莲微调 GPT-SoVITS 5 档情绪流式朗读（自动校验并写入 `chat/tts.json`） |

```powershell
# 查看当前已安装的档位与环境状态
.\setup-python.ps1 -Status

# 命令行一键安装或原位升级（国内用户推荐加 -Mirror tuna）
.\setup-python.ps1 -Tier agent
.\setup-python.ps1 -Tier stt-cpu -Mirror tuna
.\setup-python.ps1 -Tier stt-cuda -Mirror tuna
.\setup-python.ps1 -Tier gpt-sovits -GptSovitsUrl http://127.0.0.1:9880/tts
```

> [!NOTE]
> - 未检测到 Python 3.10+ 时，脚本支持通过 `winget` 自动安装用户级 Python 3.12（无需管理员权限）。

如需修改代码或自行从源码编译，请直接查看 [构建与运行](#构建与运行)。

## 主要特性

- **原生 D3D12 ZZZ 卡通渲染**：使用 Slang 编写着色器，通过 Slang RHI（D3D12）执行三阶段管线（2048×2048 角色自阴影、3-MRT 4×MSAA GBuffer、全屏 Deferred Resolve + LUT + 屏幕空间深度边缘光），还原卡通分段阴影、脸部 SDF 光照图、金属与丝袜 MatCap 及角色描边。
- **桌面透明合成与精准点穿**：基于 DirectComposition 预乘 Alpha 合成，逐帧生成透明命中掩码，透明区域自动点击穿透，支持托盘一键或全局快捷键切换「鼠标穿透（锁定操作）」。
- **统一站坐过渡、座椅显隐与物理**：同一套骨架与连续动画时钟完成 **站立 ↔ 双脚着地坐稳 ↔ 翘腿吃棒棒糖** 的平滑插值（支持中途任意时刻无瞬移折返）；坐下与坐姿休息时自动显示座椅与棒棒糖，站立或拎起时自动隐藏座椅；拖动拎起时启用 VRM 0.x 尾巴与裙摆弹簧骨骼和碰撞体解算。
- **事件语音与口型**：摸头、拎起、放下及站姿待机切换均可触发事件语音，XAudio2 实时播放并驱动 `A/I/U/E/O` 嘴部形态键。
- **通用 Agent 接入、MCP 控制与语音交互**：通过常驻 `agent_bridge.py` 接入 **Codex**（`app-server` 多路复用）、**DSH**、**Antigravity (`agy acp`)** 及任意自定义 ACP stdio Agent，支持启动后在设置界面一键检测添加并热切换模型、思考强度与各家原生权限模式；内置本地 loopback HTTP 服务与 `ellen_mcp.py`，支持 Agent 直接控制坐下/换装/说话、原生看屏幕（可独立开关）与跨 Agent 共享长期记忆；语音输入支持自适应 VAD、`faster-whisper` 本地转写、高频短口令直通与 Windows OneCore / GPT-SoVITS 情绪按句流式朗读（不安装 Agent 也可关闭「启用 Agent 交互」纯享 3D 桌宠模式）。

## 架构概览

```mermaid
flowchart LR
    subgraph Desktop["Ellen 3D 原生桌面端 (C++20 / Win32)"]
        Render["Slang + D3D12 渲染器\n(4xMSAA GBuffer / 自阴影 / 描边)"]
        DComp["DirectComposition 透明合成\n统一悬浮胶囊与设置面板"]
        VoiceLoop["VoiceLoop 语音循环\n(自适应 VAD / 短口令直通 / XAudio2)"]
        LocalHTTP["LocalServer\n(127.0.0.1 HTTP / 共享记忆)"]
        Render --- DComp
        DComp --- VoiceLoop
        DComp --- LocalHTTP
    end

    subgraph Speech["本地语音服务 (可选 Python)"]
        STT["stt_server.py\n(faster-whisper)"]
        TTS["tts_server.py\n(Windows OneCore / GPT-SoVITS)"]
    end

    subgraph Bridge["通用 Agent 宿主 (agent_bridge.py)"]
        Codex["Codex\n(app-server)"]
        DSH["DSH\n(ACP stdio)"]
        Agy["Antigravity\n(agy acp)"]
        CustomACP["自定义 ACP Agent"]
    end

    MCP["ellen_mcp.py\n(stdio MCP 工具)"]

    VoiceLoop <--> STT
    VoiceLoop <--> TTS
    DComp <-->|"JSON-Lines"| Bridge
    Codex --> MCP
    DSH --> MCP
    Agy --> MCP
    CustomACP --> MCP
    MCP -->|"姿态 / 换装 / 说话 / 截屏 / 记忆"| LocalHTTP
```

## 技术栈

| 模块 | 技术选型 |
| :--- | :--- |
| **运行时与界面** | C++20、Win32、DirectComposition、Dear ImGui、XAudio2 |
| **渲染与资产** | Slang、Slang RHI（D3D12）、tinygltf（GLB）、VRM 0.x 弹簧骨骼 |
| **Agent 与 MCP** | Python 3.10+（纯标准库）、常驻 `agent_bridge.py`（`codex` / `acp` 适配器）、`ellen_mcp.py`（stdio MCP）、WinSock2 Loopback HTTP |
| **语音链路** | `faster-whisper`（本地 STT）、Windows OneCore（默认兜底 TTS） / Ellen `GPT-SoVITS`（5 档情绪流式 TTS） |
| **构建系统** | CMake 3.28+、MSVC（Visual Studio 2022） |

## 资源目录结构

从 GitHub Releases 下载 `ZZZ-Ellen-DesktopPet-win64.zip` 后，包内 `assets/` 目录结构如下（从源码构建时将其复制到仓库根目录即可）：

```text
assets/
└── ellen/
    ├── models/
    │   ├── seated/          # School.glb, Maid.glb, Props.glb（纯坐姿回退模型）
    │   ├── standing/        # School.glb, Maid.glb（站姿待机与拎起弹簧骨骼模型）
    │   └── classroom/       # School.glb, Maid.glb（统一站坐过渡、座椅与棒棒糖模型）
    ├── textures/
    │   ├── shared/          # Female_Face_Lightmap.png, Eff_MatCap_019.png
    │   ├── school/          # EllenOnCampus_Body_{1,2,3}_{N,M,A}.png
    │   ├── maid/            # Ellen_Body_Map{1,2}_{N,M,A}.png
    │   └── stockings/       # MatCap.png, school/{A,M,N}.png, maid/{A,M,N}.png
    └── voices/              # catalog.json, mapping.json, *.wav（52 条中文事件语音）
```

运行程序时会自动向上查找 `assets/`，也可以通过 `--assets <目录>` 显式指定；站姿与统一站坐模型目录还可分别用 `--standing-assets <目录>` 和 `--unified-assets <目录>` 单独覆盖。

## 构建与运行

### 环境要求

- Windows 10/11 x64
- Visual Studio 2022（包含「使用 C++ 的桌面开发」）
- CMake 3.28+
- Slang（可通过 Windows Vulkan SDK 安装，或传入 `-Dslang_DIR=<Slang CMake 路径>`）
- Python 3.10+（本地转写或 GPT-SoVITS 语音工作进程使用，可用 `tools/setup-python.ps1` 一键配置）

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

# 启动时指定服装与初始姿势
.\build\Release\zzz-ellen-desktop-pet.exe --outfit school --fps 60
.\build\Release\zzz-ellen-desktop-pet.exe --outfit maid --pose seated --fps 60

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

- **菜单与快捷键**：右击艾莲、按鼠标中键或按全局快捷键 `F1` 打开菜单，可换装、坐下休息/站起来、播放待机动作、打开设置或退出。快捷键可在「设置」中修改或点击「删除绑定」清空。
- **站坐过渡与座椅显隐**：按 `Space`、`Enter`、`S` 切换站立与坐下休息（支持中途无瞬移折返）；坐下时自动显示座椅并在坐稳后展示棒棒糖，回到站立或拎起时自动隐藏座椅。
- **人物缩放**：鼠标悬停在艾莲上滚动滚轮，以 10% 为步长在 50%–150% 间缩放。
- **帧率与显示**：在「设置」中可配置 15–240 FPS 帧率上限（默认 30 FPS）以及右上角实时 FPS 开关。
- **系统托盘与鼠标穿透**：支持置顶和「鼠标穿透（锁定操作）」（可在托盘右键切换，也可在设置中绑定全局穿透快捷键；穿透锁定状态下仍可通过语音热键与艾莲交互）。
- **配置目录**：原生设置采用便携模式，默认保存在可执行文件同级的 `config/ellen` 目录（可通过 `--data-dir <目录>` 覆盖；首次启动时若检测到旧版 `%LOCALAPPDATA%\ZZZ-Ellen-DesktopPet\ellen` 会自动迁移）。
- **版本与更新**：打开「设置 → 版本信息」可查看当前版本、作者和 GitHub 仓库。点击「检查更新」查询 Windows 正式版，发现新版后可打开对应的发布页。

## 事件语音

在艾莲头部附近绕圈或来回移动鼠标会触发摸头语音；拎起、放下及站姿待机切换也会按概率和冷却规则触发台词。语音播放期间驱动嘴部 `A/I/U/E/O` 形态键。

语音配置使用 `Voices/catalog.json` 和 `Voices/mapping.json`（优先读取用户配置目录，缺失时读取 `assets/ellen/voices/`）。自定义 WAV 可放入用户配置目录的 `Voices/Audio/` 下（支持 PCM 或 32 位浮点 WAV），JSON 修改约一秒后自动热加载。

## 通用 Agent 文字、语音与活动

艾莲下方提供常驻的极简七槽统一悬浮胶囊 `[ 麦克风 | 声波球 | 扬声器 | 输入栏 | 切换后端 | 历史会话 | 齿轮 ]`：

- 点击 **麦克风**（或按全局语音快捷键 / 点击声波球）随时开启或暂停收音；点击 **扬声器** 开关语音朗读；点击 **输入栏** 展开/收起底部单行输入框（支持手打与语音转写修改后发送）。
- 点击各家专属品牌图标（**Codex / DSH / Antigravity / 自定义 ACP**）直接热切换 Agent 后端；点击 **历史会话** 浏览所有后端的历史记录（右端标注所属后端），点选即自动同步对应后端并无缝续聊；点击 **齿轮** 直达设置面板（可在「设置 → Agent」中关闭「启用 Agent 交互」进入纯 3D 桌宠模式）。

设置窗口包含 **常规与窗口 / 事件语音 / Agent / 性能监控 / 版本信息** 五个标签页，其中 **Agent** 下包含 **会话与配置 / 后端配置 / 长期记忆** 三个子页：可在「会话与配置」中热调语音转写模型（`small` / `medium` / `large-v3-turbo` / `large-v3`）、CUDA/CPU 设备、Beam 精度与热词，并重命名历史会话；在「性能监控」中实时查看 3D 帧率曲线、显存/内存占用，并一键预热或释放 STT/TTS 显存；在「后端配置」中自动检测本机已安装的 Codex / DSH / Antigravity 并一键添加、动态拉取可用模型与思考强度、调整各家原生权限模式，修改均持久化写入 `chat/agents.json` 并即时热生效。外部 Codex 会话状态同步见 [`tools/hooks/codex_status_hook.py`](tools/hooks/codex_status_hook.py) 与 [`tools/hooks/codex_hooks.example.json`](tools/hooks/codex_hooks.example.json)。

Ellen 进程内启动仅监听 `127.0.0.1` 随机端口的本地服务（令牌写入便携配置目录与 `%LOCALAPPDATA%\ZZZ-Ellen-DesktopPet\ellen\runtime.json`），并通过 [`tools/ellen_mcp.py`](tools/ellen_mcp.py) 向支持的 Agent 暴露 `ellen_set_pose`、`ellen_set_outfit`、`ellen_speak`、`ellen_memory_save`、`ellen_memory_forget`、`ellen_capture_screen` 六个 MCP 工具（截屏权限可在「设置 → Agent」中随时开关）。

### 语音朗读（TTS）

语音回复使用 [`tools/tts_server.py`](tools/tts_server.py)：未配置 GPT-SoVITS 时默认使用零依赖的 **Windows OneCore 中文系统语音** 兜底；配置后可加载微调好的 Ellen GPT-SoVITS 模型，按句流式合成并支持 5 档情绪路由（`calm` / `lazy` / `happy` / `tsundere` / `serious`）。可直接运行 `setup-python.bat` 选择档位 4 自动配置，或在 `chat/config.json` 中配置 `pythonExecutable`（也会自动查找名为 `zzz-ellen-desktopPet` 的 conda 环境），在 `chat/tts.json` 中配置 `gptSovitsRoot`、`gptSovitsConfig`、`emotionRefsPath`（或通过 `gptSovitsUrl` 连接已加载 Ellen 权重的 `api_v2.py`）。

### 麦克风输入（STT）

按全局语音快捷键（默认 `Ctrl+Alt+V`，可在设置中修改或删除绑定）或点击胶囊体内的麦克风图标开始语音聊天。本地自适应噪声门限 VAD 检测停顿后自动转写；开启「语音短口令直通」时，「坐下」「站起来」「换校服」「换女仆装」「恢复自动」等精确短口令将毫秒级直接执行而不消耗 Agent token。

本地转写使用 [`tools/stt_server.py`](tools/stt_server.py) 与 `faster-whisper`，推荐直接运行 `setup-python.bat` 选择档位 2（CPU）或档位 3（NVIDIA CUDA），或手动安装：

```powershell
# CPU 档（无 NVIDIA GPU 时使用 int8）
python -m pip install -r tools/requirements-stt.txt

# NVIDIA GPU 档（附带 CUDA 12 运行库，免装系统 CUDA Toolkit）
python -m pip install -r tools/requirements-stt-cuda.txt
```

可在用户配置目录的 `chat/stt.json` 中配置 `model`（默认 `small`）、`downloadRoot` 及麦克风名称（默认复用 `chat/config.json` 的统一 Python 环境）。

## Android 版

仓库内 [`android/`](android/README.md) 提供了离线运行的 Android 3D 悬浮窗版本（需 Android 8.0+ 与支持 WebGL 2 的 System WebView）：

- **动作与物理**：支持校服四段站立待机轮播、单指拖动拎起及 VRM 0.x 弹簧骨骼物理（尾巴摆动与裙摆防穿模碰撞）。
- **交互与渲染**：支持双指捏合缩放、轻触/拎起/待机事件语音及 `あ/い/う/え/お` 口型同步，并可在主界面实时切换「普通 / 增强」渲染效果与开关事件语音。
- **构建与安装**：详见 [`android/README.md`](android/README.md)。

## 离屏渲染与自动化验证

```powershell
# 离屏渲染 PNG（支持 --outfit school|maid、--pose standing|seated|drag、--render-time）
.\build\Release\zzz-ellen-desktop-pet.exe --outfit school --pose standing --render out\school-stand.png
.\build\Release\zzz-ellen-desktop-pet.exe --outfit maid --pose seated --render out\maid-seated.png
.\build\Release\zzz-ellen-desktop-pet.exe --outfit maid --pose drag --render-time 0.75 --render out\maid-drag.png

# 自动化冒烟测试（窗口测试需要可见桌面）
.\build\Release\zzz-ellen-desktop-pet.exe --window-smoke
.\build\Release\zzz-ellen-desktop-pet.exe --seat-smoke
.\build\Release\zzz-ellen-desktop-pet.exe --voice-smoke --outfit maid --pose standing
.\build\Release\zzz-ellen-desktop-pet.exe --agent-smoke
```

## 辅助工具

- **一键 Python 环境配置**：[`tools/setup-python.ps1`](tools/setup-python.ps1) / [`tools/setup-python.bat`](tools/setup-python.bat) 支持 4 档位隔离 `.venv\` 环境安装与低档到高档原位升级（`agent` / `stt-cpu` / `stt-cuda` / `gpt-sovits`），自动合并写入便携配置并执行模块自检。
- **Blender 场景导出**：[`tools/export_classroom.py`](tools/export_classroom.py) 可从 `ellen-blender-scenes.zip` 中的 Blender 场景工程导出统一站坐（角色、座椅与棒棒糖）GLB 资源到 `assets/ellen/models/classroom`（支持 `--blend`、`--maid-blend`、`--assets`、`--school-pmx`、`--maid-pmx` 参数）。

## 开源协议与免责声明

- **源代码协议**：本项目的原创源代码基于 [GNU General Public License v3.0 (GPL-3.0)](LICENSE) 开源。
- **游戏资产声明**：Release 及 `assets/` 中的角色模型、贴图、语音与设定素材版权归《绝区零》原版权方（米哈游 / HoYoverse）所有，**不适用 GPL-3.0 授权**，仅供个人学习与技术交流，禁止用于任何商业用途。
- **免责声明**：本项目为非官方粉丝技术向开源桌宠项目，与《绝区零》（Zenless Zone Zero）及米哈游（miHoYo / HoYoverse）无任何隶属或合作关系。
