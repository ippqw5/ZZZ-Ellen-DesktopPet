# Android 真机性能基准

基准随调试 APK 构建。按 [Android 构建与安装](../../README.md#构建与安装) 准备资源和依赖，再把本次构建的 APK 安装到真机。语音部分使用 App 已安装的离线模型和情绪参考音频。常规渲染和语音套件会重启 App，并打开独立的测试界面。请保持屏幕解锁，ADB 连接到被测设备。

在仓库根目录运行。

```powershell
python -X utf8 android/benchmarks/performance/benchmark.py --output out/android-performance/result.json --markdown out/android-performance/result.md
```

用 `--adb` 指定其他工作树的 `adb.exe`，用 `--serial` 选设备。`--suite render` 和 `--suite voice` 分别只测渲染和语音。默认每个场景重复三次，渲染每轮采样至少四秒，可用 `--repeats` 和 `--sample-ms` 调整。

## 浮窗与主页面开关对照

已给艾莲悬浮窗权限的设备可以运行以下命令。对照只有两个场景。先在真实的 App 主页面上测浮窗，再关闭主页面，回到桌面测同一个浮窗。两组使用相同的浮窗尺寸、渲染模式、语音输入和已加载的模型。这个套件保留已运行的浮窗，测试结束后浮窗继续显示。

```powershell
python -X utf8 android/benchmarks/performance/benchmark.py --suite overlay --output out/android-performance/overlay.json --markdown out/android-performance/overlay.md
```

测试期间由命令打开和关闭主页面，无需手动操作。报告记录 Android 进程重要性和屏幕刷新率，每个场景分别测待机、合成时的帧表现、热转写和均衡热合成。麦克风收音、VAD 和音频输出另行计时。

### 内置 Ollama 对照

先在 App 中下载模型，再给浮窗基准加上模型名。测试直接使用 APK 内置的本地 Ollama 和 App 的流式聊天客户端。已保存的对话配置会保留。

```powershell
python -X utf8 android/benchmarks/performance/benchmark.py --suite overlay --ollama-model qwen2.5:1.5b --output out/android-performance/ollama-text.json --markdown out/android-performance/ollama-text.md
```

报告分开记录服务就绪时间、首次请求、主页面开关时的热请求。每次用相同的固定中文提示词，热请求可以复用模型和提示词缓存。首段文字和总耗时由 App 侧计时，模型加载和生成 token 数来自 Ollama 返回值，生成速度按 token 数除以解码时间计算。[Ollama 聊天接口](https://docs.ollama.com/api/chat)

### DeepSeek 与 Ollama 语音对话对照

在 App 中保存 DeepSeek 配置并下载 Ollama 模型。允许麦克风，保持屏幕解锁，把媒体音量调到麦克风能稳定听见扬声器的程度，测试时保持环境安静。两个场景均使用同一个浮窗，主页面关闭后回到系统桌面。基准使用设备已保存的 DeepSeek 配置，确认转写匹配测试台词后才发送给配置好的接口，关闭联网搜索。

```powershell
python -X utf8 android/benchmarks/performance/benchmark.py --suite overlay --ollama-model qwen2.5:1.5b --voice-chat --output out/android-performance/voice-chat.json --markdown out/android-performance/voice-chat.md
```

手机通过扬声器播放同一段固定音频 `rest_request.wav`，正式录音器通过麦克风收音并等 VAD 停录。转写经 App 流式客户端发给模型，使用正式的分句逻辑和均衡档 TTS 边收边播。此套件使用固定系统提示和单轮对话。每个模型在主页面打开时记首次请求，随后两种状态各测三轮热对话并交替模型顺序。

「说完」取录音器最后一个超过 VAD 阈值的帧。首音以 `AudioTrack` 首次成功写入计时，播完以 `AudioTrack` 播放头到达缓冲末尾计时，包含引擎补的约 125 ms 尾部静音。LLM、TTS 和播放可以重叠，端到端耗时单独计时。渲染表的 TTS 并发场景使用固定台词，与对话阶段分开采样。

实测见 [Redmi Turbo 真机实测](results/redmi-turbo.md)。

## 测量内容

- 渲染使用正式的 `PetWebView` 和角色资源，在测试 Activity 里以 144×240dp 测普通待机、增强待机和增强拎起，以 288×480dp 测增强待机。报告包含启动到首个动画帧的时间、实际渲染 FPS、帧间隔 P50/P95、超过 50 ms 的间隔数和 CPU 帧耗时。FPS 由动画渲染循环记录，CPU 帧耗时包含动画、物理和 WebGL 命令提交。窗口合成和独立 GPU 时间需要额外的系统跟踪。
- STT 使用 APK 自带的 `follow_plan.wav`，按 16 kHz 单声道输入正式语音引擎，记录首次模型加载加转写、热转写耗时及 RTF。文件输入便于复测，麦克风和 VAD 耗时另行评估。
- TTS 以固定台词和「平静」参考音频测均衡冷启动及极速、均衡、高质的热合成。记录首块生成时间、合成总时间、音频长度及 RTF。仅合成到内存，手机扬声器保持静音，App 的声线档位与速度设置可继续使用原值。
- `all` 会额外测增强渲染和均衡 TTS 同时运行的表现。组合场景采样一轮，固定采样窗口从合成发起前开始。报告也记录 App 主进程 PSS 和支持设备上的 Android 热状态。

JSON 保留每轮数据，Markdown 取各轮中位数。比较两次运行时，使用同一设备、渲染尺寸、屏幕刷新率、语音模型和朗读速度，并核对两次运行的热状态。
