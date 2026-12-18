<div align="center">

<img src="media/ellen-icon.png" width="112" alt="艾莲桌宠图标" />

# ZZZ-Ellen-DesktopPet

**《绝区零》艾莲·乔 3D 桌宠**

[![Platform: Windows 10/11 x64](https://img.shields.io/badge/Platform-Windows%2010%2F11%20x64-0078D4?style=flat-square)](#windows-快速开始)
[![Platform: Android 11+ ARM64](https://img.shields.io/badge/Platform-Android%2011%2B%20ARM64-168653?style=flat-square&logo=android&logoColor=white)](#android-版)

[Windows 快速开始](#windows-快速开始) · [Android 版](#android-版) · [Agent 与语音](docs/windows-agent.md) · [源码构建](docs/windows-build.md)

<img src="media/showcase-hero.webp" width="100%" alt="艾莲校服和女仆装的站姿与坐姿" />

</div>

Windows 版使用 C++20、Slang 和 Direct3D 12，在透明窗口中渲染艾莲。支持校服与女仆装、可选西瓜头盔（附带呆萌表情）、连续站坐过渡、拎起物理、52 条中文事件语音和同步口型。可接入 Codex、DSH、Antigravity 或自定义 ACP Agent 进行文字、语音对话与 MCP 控制。

## Windows 快速开始

需要 Windows 10 / 11 x64 和支持 Direct3D 12 的显卡驱动。

1. 在 [GitHub Releases](https://github.com/ippqw5/ZZZ-Ellen-DesktopPet/releases) 下载 `ZZZ-Ellen-DesktopPet-win64.zip`，内含程序、渲染库和桌宠资源。
2. 解压并双击 `zzz-ellen-desktop-pet.exe`。如提示缺少 `VCRUNTIME140.dll` 或 `MSVCP140.dll`，安装 [Microsoft Visual C++ 2015–2022 Redistributable (x64)](https://aka.ms/vs/17/release/vc_redist.x64.exe)。
3. 右击艾莲或按 `F1` 打开菜单。

便携包可直接运行 3D 桌宠。设置保存在程序同级的 `config/ellen/`，删除解压目录即可卸载便携包。Agent 文字对话已内置 Python 运行时。需要麦克风转写或 GPT-SoVITS 时，运行便携包内的 `setup-python.bat`。详见 [Windows Agent 与语音](docs/windows-agent.md)。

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

## 桌面操作与配置

- **菜单与快捷键**。右击艾莲、按鼠标中键或按全局快捷键 `F1` 打开菜单，可换装、开关「西瓜头盔」、坐下休息/站起来、播放待机动作、打开设置或退出。佩戴西瓜头盔时会自动切换呆萌表情（说话与眨眼仍平滑避让），女仆装下会自动收起头饰防止穿模。快捷键可在「设置」中修改或点击「删除绑定」清空。
- **站坐过渡与座椅显隐**。按 `Space`、`Enter`、`S` 切换站立与坐下休息，过渡中可以折返。坐下时自动显示座椅并在坐稳后展示棒棒糖，回到站立或拎起时自动隐藏座椅。
- **人物缩放**。鼠标悬停在艾莲上滚动滚轮，以 10% 为步长在 50%–150% 间缩放。
- **帧率与显示**。在「设置」中可配置 15–240 FPS 帧率上限（默认 30 FPS）以及右上角实时 FPS 开关。
- **系统托盘与鼠标穿透**。支持置顶和「鼠标穿透（锁定操作）」（可在托盘右键切换，也可在设置中绑定全局穿透快捷键）。锁定时仍可通过语音热键与艾莲交互。
- **配置目录**。原生设置采用便携模式，默认保存在可执行文件同级的 `config/ellen` 目录（可通过 `--data-dir <目录>` 覆盖）。首次启动时若检测到旧版 `%LOCALAPPDATA%\ZZZ-Ellen-DesktopPet\ellen` 会自动迁移。
- **版本与更新**。打开「设置 → 版本信息」可查看当前版本、作者和 GitHub 仓库。点击「检查更新」查询 Windows 正式版，发现新版后可打开对应的发布页。

## 事件语音

在艾莲头部附近绕圈或来回移动鼠标会触发摸头语音；拎起、放下及站姿待机切换也会按概率和冷却规则触发台词。语音播放期间驱动嘴部 `A/I/U/E/O` 形态键。

语音配置使用 `Voices/catalog.json` 和 `Voices/mapping.json`（优先读取用户配置目录，缺失时读取 `assets/ellen/voices/`）。自定义 WAV 可放入用户配置目录的 `Voices/Audio/` 下（支持 PCM 或 32 位浮点 WAV），JSON 修改约一秒后自动热加载。

## Android 版

需要 Android 11+、ARM64 设备和支持 WebGL 2 的 Android System WebView。悬浮窗支持校服与女仆装切换、站立与坐下、西瓜头盔、单指拖拎、双指缩放和旋转视角。可切换普通／增强渲染，选择 30、60 或 120 FPS 帧率上限。事件语音可离线播放，对话支持本地 Ollama。Android 11 与 Android 12 已通过 x86_64 模拟器回归验证，ARM64 真机测试覆盖 Redmi Note 12 Turbo（Android 13）和 Redmi K100 Pro（Android 17）。验证范围、构建和安装步骤见 [Android 指南](https://github.com/ippqw5/ZZZ-Ellen-DesktopPet/blob/main/android/README.md)。

## 版本与标签

Windows 和 Android 独立发布。下载时请按平台筛选 [GitHub Releases](https://github.com/ippqw5/ZZZ-Ellen-DesktopPet/releases)。

| 平台 | 版本来源 | Git 标签示例 |
| --- | --- | --- |
| Windows | `CMakeLists.txt` 中的 `project(... VERSION ...)` | `windows-v1.1.0` |
| Android | `android/app/build.gradle` 中的 `versionName` | `android-v1.2.0` |

历史标签 `v1.0.0` 和 `v1.1.0` 均对应 Windows 版。

## 从源码开发

Windows 构建、便携包打包、资源目录、冒烟验证和源码入口见 [Windows 开发指南](docs/windows-build.md)。从 Releases 的 Windows 便携包取得运行资源。如需重新导出统一站坐模型，可下载 `ellen-blender-scenes.zip`。

## 开源协议与免责声明

- **源代码协议**。本项目的原创源代码基于 [GNU General Public License v3.0 (GPL-3.0)](LICENSE) 开源。
- **游戏资产声明**。Release 及 `assets/` 中的角色模型、贴图、语音与设定素材版权归《绝区零》原版权方（米哈游 / HoYoverse）所有，**不适用 GPL-3.0 授权**，仅供个人学习与技术交流，禁止用于任何商业用途。
- **免责声明**。本项目为非官方粉丝技术向开源桌宠项目，与《绝区零》（Zenless Zone Zero）及米哈游（miHoYo / HoYoverse）无任何隶属或合作关系。
