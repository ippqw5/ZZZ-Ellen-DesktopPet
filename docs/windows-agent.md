# Windows Agent 与语音

[项目首页](../README.md) · [源码构建](windows-build.md)

## 接入 Agent 与 DSH

Windows 构建在程序旁的 `agent-python/` 内提供 Agent 桥接运行时。安装对应的 CLI 后，即可在「设置 → Agent → 后端配置」添加后端并使用文字对话和 MCP，无需安装系统 Python。

1. 安装 Node.js 和 DSH（`npm install -g @deepseek-ai/dsh`），在「后端配置」点「刷新」和「+ 添加 DSH」，再将 DSH 设为当前后端。
2. 自动检测会查桌宠继承的 `PATH`、Windows 当前登记的系统与用户 `PATH`，以及 npm 全局安装路径（`NPM_CONFIG_PREFIX`、`dsh.cmd` 同级和默认的 `%APPDATA%\npm`）。如果仍未检测到，点「+ 自定义 ACP」，将启动命令填为 `dsh --profile acp`。
3. 如果桌宠无法解析命令，可在终端用 `where.exe node` 和 `npm root -g` 查到路径，然后填写 `"C:\实际路径\node.exe" "C:\npm全局模块目录\@deepseek-ai\dsh\lib\bin.js" --profile acp`。桌宠会启动 ACP 子进程并通过标准输入输出通信。`dsh web` 启动的是浏览器服务，桌宠不会连接该服务的端口。

## 可选的语音 Python 环境

从便携包中双击 `setup-python.bat`，或者在 PowerShell 运行 `.\setup-python.ps1`。源码仓库中从根目录运行 `.\tools\setup-python.ps1`。脚本使用 `.venv\`，将设置写入便携配置的 `chat\` 目录。可重复运行脚本升级档位。

| 档位 | 参数 | 能力 |
| --- | --- | --- |
| 0 | 直接运行 | 3D 桌宠与内置事件语音 |
| 1 | `agent` | Python 3.10+ 标准库，支持 Agent 文字、MCP 和 Windows OneCore 朗读 |
| 2 | `stt-cpu` | 增加 `faster-whisper` 本地麦克风转写，使用 CPU `int8` |
| 3 | `stt-cuda` | 增加 pip 安装的 CUDA 12 运行库，使用 NVIDIA GPU `float16` 转写，必要时回退到 CPU |
| 4 | `gpt-sovits` | 接入已有 GPT-SoVITS API 或本地模型，支持五档情绪朗读 |

```powershell
.\setup-python.ps1 -Status
.\setup-python.ps1 -Tier agent
.\setup-python.ps1 -Tier stt-cpu -Mirror tuna
.\setup-python.ps1 -Tier stt-cuda -Mirror tuna
.\setup-python.ps1 -Tier gpt-sovits -GptSovitsUrl http://127.0.0.1:9880/tts
```

上面的命令从便携目录运行。源码构建默认使用 `build\Release\config\ellen`，先构建再运行安装脚本。若使用自定义的 `--data-dir` 或其他输出目录，用安装脚本的 `-DataDir` 指定同一配置目录。缺少 Python 3.10+ 时，脚本可通过 `winget` 安装用户级 Python 3.12。

在「设置 → Agent → 后端配置」中检测并添加 Codex、DSH 或 Antigravity，也可以添加自定义 ACP stdio 后端。使用前先安装对应的 Agent CLI。

## 对话与活动

艾莲下方的悬浮胶囊提供收音、朗读、文字输入、后端切换、会话和设置入口。

- 点击 **麦克风**（或按全局语音快捷键 / 点击声波球）随时开启或暂停收音；点击 **扬声器** 开关语音朗读；点击 **输入栏** 展开/收起底部单行输入框（支持手打与语音转写修改后发送）。
- 点击各家专属品牌图标（**Codex / DSH / Antigravity / 自定义 ACP**）直接热切换 Agent 后端；点击 **历史会话** 浏览所有后端的历史记录（右端标注所属后端），点选即自动同步对应后端并无缝续聊；点击 **齿轮** 直达设置面板（可在「设置 → Agent」中关闭「启用 Agent 交互」进入纯 3D 桌宠模式）。

在「设置 → Agent」中可管理以下内容。

- **会话与配置**可切换 STT 模型（`small` / `medium` / `large-v3-turbo` / `large-v3`）、CPU/CUDA、Beam 与热词，也可重命名历史会话。
- **后端配置**可检测并添加 Agent CLI，选择可用模型、思考强度和各后端的权限模式。改动写入 `chat/agents.json` 并即时生效。
- **长期记忆**管理跨会话保留的信息。

「性能监控」显示实时帧率和内存、显存占用，提供 STT/TTS 预热与释放显存的操作。外部 Codex 会话状态同步见 [状态 Hook](../tools/hooks/codex_status_hook.py) 和 [配置示例](../tools/hooks/codex_hooks.example.json)。

Ellen 进程内启动仅监听 `127.0.0.1` 随机端口的本地服务（令牌写入便携配置目录与 `%LOCALAPPDATA%\ZZZ-Ellen-DesktopPet\ellen\runtime.json`），并通过 `ellen_mcp.py` 向支持的 Agent 暴露 `ellen_set_pose`、`ellen_set_outfit`、`ellen_speak`、`ellen_memory_save`、`ellen_memory_forget`、`ellen_capture_screen` 六个 MCP 工具（截屏权限可在「设置 → Agent」中随时开关）。

### 语音朗读（TTS）

`tts_server.py` 默认使用 Windows OneCore 中文系统语音。接入艾莲音色的 GPT-SoVITS 后，可按句流式朗读，并选择 `calm`、`lazy`、`happy`、`tsundere` 或 `serious` 五种情绪。

可用安装脚本选择档位 4，或手动配置 `chat/tts.json`。连接已加载艾莲权重的 `api_v2.py` 时填 `gptSovitsUrl`。使用本地模型时填 `gptSovitsRoot`、`gptSovitsConfig` 和 `emotionRefsPath`。可通过 `chat/config.json` 的 `pythonExecutable` 指定 Python，也可使用能自动识别的 `zzz-ellen-desktopPet` conda 环境。

### 麦克风输入（STT）

按全局语音快捷键（默认 `Ctrl+Alt+V`，可在设置中修改或删除绑定）或点击胶囊体内的麦克风图标开始语音聊天。本地自适应噪声门限 VAD 检测停顿后自动转写；开启「语音短口令直通」时，「坐下」「站起来」「换校服」「换女仆装」「恢复自动」等精确短口令在桌宠内直接执行。

`stt_server.py` 使用 `faster-whisper` 转写。用安装脚本选择档位 2（CPU）或档位 3（NVIDIA CUDA），也可以在对应的 Python 环境中手动安装。

```powershell
# CPU 档（无 NVIDIA GPU 时使用 int8）
python -m pip install -r tools/requirements-stt.txt

# NVIDIA GPU 档（附带 CUDA 12 运行库，免装系统 CUDA Toolkit）
python -m pip install -r tools/requirements-stt-cuda.txt
```

可在用户配置目录的 `chat/stt.json` 中配置 `model`（默认 `small`）、`downloadRoot` 及麦克风名称（默认复用 `chat/config.json` 的统一 Python 环境）。

## 进程与接口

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
