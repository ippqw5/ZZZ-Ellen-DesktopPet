# 艾莲桌宠 Android 版

艾莲以 3D 悬浮窗显示在其他应用上层。四段站立待机（`campus` / `relaxed` / `thinking` / `curious`）、拎起和尾巴、裙摆的 VRM 0.x 弹簧骨骼随 APK 提供。普通模式使用轻量材质，增强模式使用冷色阴影、丝袜与金属 MatCap、脸部 SDF、LUT 和描边。渲染和事件语音可离线运行，锁屏或熄屏时暂停，解锁后恢复。

[使用](#使用) · [构建与安装](#构建与安装) · [对话与语音](#对话与语音) · [源码与基准](#源码与基准)

## 使用

1. 在 Android 11+ 的 ARM64 设备上打开「艾莲桌宠」。系统 WebView 需支持 WebGL 2。
2. 轻触「允许悬浮窗」，允许艾莲桌宠在其他应用上层显示。返回后轻触「显示艾莲」。
3. 单指拖动可拎起并移动艾莲，双指捏合可在 `0.55×`–`2.0×` 间缩放，轻触可触发事件语音并同步口型。建议用同一只手的两根手指同向滑动来旋转视角，双指轻点回正。浮窗范围以外的触摸由下方应用接收。
4. 在主界面开关「事件语音」或切换「普通 / 增强」渲染。在「帧率上限」选择 30（默认）、60 或 120 FPS，浮窗立即生效并记住选择。实际帧率受屏幕刷新率和系统调度限制。轻触「校服」「女仆装」换装，轻触「站立」「坐下」切换姿势，用「西瓜头」开关控制头盔。位置、缩放、视角、服装、姿势、头盔、语音开关和渲染模式会自动保存。
5. 在主界面或通知栏轻触「隐藏艾莲」关闭悬浮窗。Android 13 及以上可在首次显示时授予通知权限，启用通知栏按钮。

在「设置与调试 → 版本信息」查看 APK 版本、作者和仓库，或检查 Android 正式版更新。

正式版内置语音识别、语音合成和五组情绪参考音。首次使用识别和朗读时会分别解包，请额外预留约 420 MiB 空间。配置对话模型后，授予麦克风权限，长按艾莲说话。在「设置与调试 → 对话与语音设置」可开启回复朗读。

## 验证范围

Android 11（API 30）与 Android 12（API 31）x86_64 模拟器已通过设置、无障碍截屏、离线语音合成、内置 Ollama、悬浮窗交互、长期记忆与 Monkey 压测回归（Android 11 模拟器自带 WebView 83 将模拟器 GLES 翻译驱动列入 ES3 黑名单，实机需支持 WebGL 2 的系统 WebView）。Android 11 / 12 ARM64 真机仍待验证。

ARM64 正式版已在 Redmi Note 12 Turbo（Android 13）完成全流程回归；此前使用 v1.0.0 调试版在 [Redmi Note 12 Turbo（Android 13）](benchmarks/performance/results/redmi-note-12-turbo.md) 和 [Redmi K100 Pro（Android 17，API 37）](benchmarks/performance/results/redmi-k100-pro.md) 上测试了悬浮窗渲染与语音对话，详见两份真机报告。

## 构建与安装

需要 JDK 17、Android SDK Platform 35、Build-Tools 35.0.0、Node.js 22+ 和 Python 3.8+。设置 `JAVA_HOME` 和 `ANDROID_HOME`，并把 SDK 的 `platform-tools` 加入 `PATH`。

- 将 Windows 便携包的 `assets/` 放在仓库根目录，或把其绝对路径传给渲染资源构建命令。渲染器使用 `ellen/models/standing/` 和 `ellen/models/classroom/` 下的 `School.glb`、`Maid.glb`，以及 `ellen/models/accessories/watermelon_helmet.glb`、女仆装与校服材质贴图、脸部光照图、丝袜与金属 MatCap 以及 `ellen/voices/`。色彩 LUT 随源码提供。
- 将 `sherpa-onnx-static-link-onnxruntime-2.0.4.aar` 放到 `android/app/libs/`。[下载 sherpa-onnx v2.0.4 Android AAR](https://github.com/k2-fsa/sherpa-onnx/releases/download/v2.0.4/sherpa-onnx-static-link-onnxruntime-2.0.4.aar)

从仓库根目录用 PowerShell 构建。

```powershell
npm --prefix android/renderer ci
npm --prefix android/renderer run build
python android/prepare-bundled-ollama.py
.\android\gradlew.bat -p android assembleDebug
```

新 worktree 可用 `npm --prefix android/renderer run build -- --assets 'D:/path/to/assets'` 复用已有资源。准备 Ollama 的脚本会下载并校验固定版本的 Termux ARM64 包。离线构建时，用 `--packages-dir <目录>` 指定现有的 `.deb` 归档。已有工作区升级后，重跑准备脚本，将 Ollama 和许可文件生成到 `android/build/generated/ollama/`。

macOS 和 Linux 使用 `sh android/gradlew -p android assembleDebug`。Gradle 会在打包前检查渲染资源、Ollama 和许可文件。

安装本次构建的 APK。ADB 如连接了多台设备，在 `install` 前加 `-s <序列号>`。

```powershell
adb devices -l
$apkDir = 'android/app/build/outputs/apk/debug'
$apkFile = (Get-Content -Raw "$apkDir/output-metadata.json" | ConvertFrom-Json).elements[0].outputFile
adb install -r (Join-Path $apkDir $apkFile)
```

### Android 11 / 12 模拟器验证

在 x86_64 模拟器上使用同架构的语音库和 Ollama。Android 11 / 12 的 ARM 转译器在运行 ARM64 手机包时可能导致语音识别、合成或 Ollama 进程崩溃。准备好前述渲染资源、AAR 和下文的离线语音模型后，从仓库根目录运行以下命令。

```powershell
python android/prepare-bundled-ollama.py --abi x86_64
.\android\gradlew.bat -p android assembleRelease -PemulatorX64=true
```

模拟器的 Ollama 写入 `android/build/generated/ollama-x86_64/`。在 `android/app/build/outputs/apk/release/` 找到 `*-x86_64-release-unsigned.apk`，用测试密钥签名后安装到模拟器。安装前请确认同包名的旧版本签名一致。默认构建仍使用 ARM64。模拟器结果只覆盖 x86_64 运行环境。

用 JDK 17 单独验证回复标签和记忆写入规则。

```powershell
javac -encoding UTF-8 -d out/android-tests android/app/src/main/java/io/github/zzzellen/desktop/pet/EllenReplyParser.java android/tests/EllenReplyParserTest.java
java -ea -cp out/android-tests io.github.zzzellen.desktop.pet.EllenReplyParserTest
```

## 对话与语音

### 手机本地 Ollama

打开「设置与调试 → 对话与语音设置 → Ollama 本地」，使用默认地址 `http://127.0.0.1:11434`。服务由 App 启动。在模型表点击「下载」，完成后点击「选用」，之后可离线对话。首次需要联网和模型所占的存储空间，`qwen2.5:1.5b` 约 986 MB。保留浮窗时，关闭主页面后仍可本地对话。

### 离线语音模型与词表

正式版从仓库根目录下的 `assets/ellen/voice-models/` 读取语音模型包。按前面的步骤准备渲染资源和 Ollama 后运行 `assembleRelease`，再用发布密钥签名。也可以用绝对路径指定模型包目录。

```powershell
.\android\gradlew.bat -p android assembleRelease "-PvoiceModelsDir=D:/path/to/voice-models"
```

模型包须包含 `stt/` 下的 SenseVoice 模型和词表、`tts/` 下的 ZipVoice 编解码器、Vocos、词表、中英文词典，以及 `tts/refs/` 下的 `refs.json` 和五组长短参考音。完整文件名见 [app/build.gradle](app/build.gradle) 中的 `voiceFiles`。Gradle 只打包清单内的文件，缺失或空文件会使构建失败。

从仓库根目录运行 `.\android\push-voice-models.ps1 -ModelDir <模型包目录>`，将离线语音模型装入调试版 App。模型包有 `tts/lexicon-en-us.txt` 时直接使用，否则脚本从 sherpa-onnx 下载。已有模型包也可通过同一脚本补装词典。

个人转写词表位于 App 私有目录 `files/stt-aliases.tsv`。每行以 UTF-8 写入识别出的完整词组、一个 Tab 和预期词组，例如「怪物猎人灵月」与「怪物猎人凌越」。App 重启后首次转写时加载该文件。调试版可用 `adb shell run-as io.github.zzzellen.desktop.pet` 访问私有目录。

## 源码与基准

| 路径 | 内容 |
| --- | --- |
| `app/src/main/java/…/MainActivity.java`、`SettingsDebugActivity.java` | 主界面、权限入口、对话和调试设置 |
| `app/src/main/java/…/PetOverlayService.java`、`PetWebView.java` | 悬浮窗、手势及 WebView 渲染桥接 |
| `app/src/main/java/…/EllenConversationManager.java`、`OfflineVoiceEngine.java`、`LocalOllamaManager.java` | 对话编排、离线语音、本地 Ollama |
| `renderer/` | WebGL 渲染源码、材质着色、弹簧骨骼和资源构建脚本。产物在 `renderer/build/assets/` |
| `app/src/debug/`、`benchmarks/` | 调试 APK 的基准入口、宿主端命令及实测报告 |

- [离线语音识别基准](benchmarks/stt/README.md)覆盖中英混读、英文缩写和同音专名。
- [真机性能基准](benchmarks/performance/README.md)测量浮窗渲染、离线 STT / TTS，以及 Ollama / DeepSeek 语音对话耗时。
