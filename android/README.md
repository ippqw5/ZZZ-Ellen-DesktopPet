# 艾莲桌宠 Android 版

校服艾莲以 3D 悬浮窗显示在 Android 桌面上，渲染和事件语音可离线运行。

- **动作与物理**：四段站立待机轮播（`campus` / `relaxed` / `thinking` / `curious`）、单指拖动拎起（`drag`）及动态相机取景、VRM 0.x 弹簧骨骼物理（尾巴摆动、13 组裙摆链与腿部碰撞体防穿模）。
- **手势与持久化**：单指拖动移动并拎起、双指捏合放大/缩小（`0.55×`–`2.0×`），位置、缩放比例、语音开关与渲染模式自动保存。
- **事件语音与口型同步**：内置中文事件语音，支持轻触艾莲、单指拎起与待机切换触发，播放时同步驱动 `あ/い/う/え/お` 口型，可在主界面随时开关。
- **普通 / 增强渲染模式**：支持在主界面实时切换「普通」（轻量原生材质）与「增强」（桌面版同款 ZZZ 校服着色：冷色阴影、丝袜与金属 MatCap、脸部 SDF 光照、LUT 与轮廓描边）。
- **省电与后台控制**：锁屏或熄屏时自动暂停渲染与语音，解锁后恢复。

## 构建与安装

需要 JDK 17、Android SDK Platform 35、Build-Tools 35.0.0、Node.js 22 或更新版本和 Python 3.8 或更新版本。将 `JAVA_HOME` 指向 JDK，将 `ANDROID_HOME` 指向 Android SDK。

将 Windows 版资源中的 `assets/` 目录复制到仓库根目录。构建需要 `ellen/models/standing/School.glb`、`ellen/textures/school/` 下的校服材质贴图、`ellen/textures/shared/` 下的脸部光照图和金属 MatCap、`ellen/textures/stockings/MatCap.png`，以及 `ellen/voices/` 下的中文事件语音与映射文件。色彩 LUT 随仓库提供。

将 `sherpa-onnx-static-link-onnxruntime-2.0.4.aar` 放到 `android/app/libs/`。[sherpa-onnx v2.0.4 Android AAR](https://github.com/k2-fsa/sherpa-onnx/releases/download/v2.0.4/sherpa-onnx-static-link-onnxruntime-2.0.4.aar)

在仓库根目录用 PowerShell 构建并安装。

```powershell
npm --prefix android/renderer ci
npm --prefix android/renderer run build
python android/prepare-bundled-ollama.py
.\android\gradlew.bat -p android assembleDebug
$apkDir = 'android/app/build/outputs/apk/debug'
$apkFile = (Get-Content -Raw "$apkDir/output-metadata.json" | ConvertFrom-Json).elements[0].outputFile
adb install -r (Join-Path $apkDir $apkFile)
```

如果 `assets/` 在另一个工作树，将它的绝对路径传给资源构建命令。

```powershell
npm --prefix android/renderer run build -- --assets 'D:/path/to/assets'
```

macOS 和 Linux 使用 `sh android/gradlew -p android assembleDebug` 构建 APK。APK 内置站立模型、渲染器、材质贴图、色彩 LUT 及事件语音，安装后可以离线运行。

`prepare-bundled-ollama.py` 从 Termux 获取并校验 ARM64 Ollama 运行文件。在已有离线归档的情况下，可加 `--packages-dir <目录>` 指定对应的 `.deb` 文件。Gradle 会在打包前检查运行文件和随包许可声明。

在仓库根目录运行 `.\android\push-voice-models.ps1 -ModelDir <模型包目录>` 安装语音对话的离线模型。这个脚本会一并安装英文朗读词典。模型包中已有 `tts/lexicon-en-us.txt` 时直接使用，否则从 sherpa-onnx 下载。已有旧版模型包也可以用同一脚本补装词典。

[离线语音识别基准](benchmarks/stt/README.md) 提供中英混读、英文缩写和同音专名的样本，并在 Android 真机上比较识别结果。

[真机性能基准](benchmarks/performance/README.md) 测量浮窗渲染、离线 STT/TTS 和 Ollama／DeepSeek 语音对话的全链路耗时，附 Redmi Turbo 实测结果。

个人转写词表保存在应用私有目录 `files/stt-aliases.tsv`。用 UTF-8 保存，每行写「识别出来的完整词组」、一个 Tab、预期词组，例如从「怪物猎人灵月」改成「怪物猎人凌越」。App 重启后的首次转写会加载词表。调试版可通过 `adb shell run-as io.github.zzzellen.desktop.pet` 访问这个目录。

## 使用

1. 在 Android 8.0 或更新的设备上打开「艾莲桌宠」。设备需要支持 WebGL 2 的 Android System WebView。
2. 轻触「允许悬浮窗」，在系统设置中允许「艾莲桌宠」显示在其他应用上层。
3. 返回应用并轻触「显示艾莲」。回到桌面或切换应用，单指拖动可拎起移动艾莲，双指捏合可缩放大小，轻触可触发事件语音。
4. 在应用主界面可随时开关「事件语音」或实时切换「普通 / 增强」渲染效果；在应用或通知栏轻触「隐藏艾莲」即可关闭悬浮窗（Android 13 及以上可在首次显示时允许通知以使用通知栏按钮）。

点击「设置与调试」右上角的「版本信息」，可查看 APK 版本、作者与 GitHub 仓库，也可以手动检查 Android 正式版更新。

悬浮窗紧贴模型，窗口范围内用于交互，窗口范围外的触摸由下方的应用接收。

### 手机本地 Ollama

打开「设置与调试 → 对话与语音设置 → Ollama 本地」，使用默认地址 `http://127.0.0.1:11434`。服务由 App 启动。首次在模型表点击「下载」，完成后点击「选用」，之后即可离线对话。首次下载需要联网和模型所占的存储空间，例如 `qwen2.5:1.5b` 约 986 MB。保留艾莲浮窗时，关闭主页面后仍可本地对话。
