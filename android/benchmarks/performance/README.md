# Android 真机性能基准

基准随调试 APK 构建。按 [Android 构建与安装](../../README.md#构建与安装) 准备资源和依赖，再把本次构建的 APK 安装到真机。语音部分使用 App 已安装的离线模型和情绪参考音频。常规渲染和语音套件会重启 App，并打开独立的测试界面。请保持屏幕解锁，ADB 连接到被测设备。

在仓库根目录运行。

```powershell
python -X utf8 android/benchmarks/performance/benchmark.py --output out/android-performance/result.json --markdown out/android-performance/result.md
```

用 `--adb` 指定其他工作树的 `adb.exe`，用 `--serial` 选设备。`--suite render` 和 `--suite voice` 分别只测渲染和语音。默认每个场景重复三次，渲染每轮采样至少四秒，可用 `--repeats` 和 `--sample-ms` 调整。

## 不限帧渲染

默认渲染器限制为 30 FPS。独立渲染测试可以用 `--frame-cap 0` 取消应用限帧，按 WebView 动画回调绘制。指定其他帧率时可选 1–240 FPS。非默认设置会请求当前分辨率下的最高刷新率。

```powershell
python -X utf8 android/benchmarks/performance/benchmark.py --suite render --frame-cap 0 --output out/android-performance/uncapped.json --markdown out/android-performance/uncapped.md
```

WebView 支持 `EXT_disjoint_timer_query_webgl2` 时，报告会列出有效 GPU 计时样本的 P95。渲染循环 FPS 和系统实际呈现帧率分别测量。两台设备使用各自的屏幕密度，比较时请核对缓冲区尺寸。

## GPU 负载

已在 Redmi Note 12 Turbo 和 K100 Pro 上验证。需要可读取 KGSL `gpubusy` 的 Adreno 设备、调试 APK、ADB 和 Python。保持屏幕解锁，设为 120 Hz，关闭其他高负载应用。脚本会重启艾莲并打开独立测试页面。浮窗对照另见下一节。

先打开 USB 调试和 GPU 调试层，授权电脑。下载 [AGI 3.3.3](https://github.com/google/agi/releases/tag/v3.3.3)，把解压目录和 Android SDK 的 platform-tools 加入 PATH。首次在设备上运行 AGI 验证以部署 `/data/local/tmp/agi_launch_producer`。验证可能重置 GPU 调试层，完成后检查并恢复原设置。无需手动录制系统追踪。

```powershell
adb devices -l
$serial = Read-Host "输入设备序列号"
python -m pip install perfetto==0.59.1
gapit.exe validate_gpu_profiling -serial $serial
python -X utf8 android/benchmarks/performance/gpu.py --serial $serial --output-dir "out/android-performance/$serial-$(Get-Date -Format yyyyMMdd-HHmmss)"
```

复测时保留设备上的采集服务文件即可跳过 AGI 验证。首次分析可能需要联网下载 Trace Processor。输出目录内的 `summary.json` 汇总三轮测试，每轮四个场景，每场景采样至少四秒。

- 前两轮分别限制为 30 FPS 和不限帧。每 0.5 秒读取一次整机 GPU 忙碌时间与总时间，原始数据保存在 `kgsl-30.txt` 和 `kgsl-0.txt`。合并连续相同读数，跳过总时间为零的窗口，居中取 19 个有效窗口，偶数时偏后取。忙碌率为忙碌时间之和除以总时间。
- 第三轮不限帧，按 [gpu.pbtxt](gpu.pbtxt) 录制 24 秒。对测试页面最后 19 秒的着色器和总线忙碌率分别取平均值。实际呈现 FPS 按 FrameTimeline 关联的显示帧去重，用帧间隔数除以首尾时间差。原始追踪和服务日志保存在 `gpu.perfetto-trace` 和 `producer.log`。
- 各轮另存渲染 JSON 和 Markdown。GPU 计数器覆盖整机，两台设备均缺少可用的单帧 GPU 渲染阶段数据。其他 GPU 的计数器编号和名称可能不同。

## 整机功耗

[power.sh](power.sh) 在手机上等待电池进入放电状态，最长等待 15 分钟。脚本会停止艾莲、返回桌面，依次测量桌面空载、30 FPS 和不限帧。后两轮运行独立渲染页面的四个场景，每个场景 10 秒。请保持亮度和环境光稳定，屏幕超时设为至少 5 分钟，关闭其他高负载应用。每次运行会覆盖手机上同名的日志和 CSV。

```powershell
adb devices -l
$serial = Read-Host "输入设备序列号"
adb -s $serial push android/benchmarks/performance/power.sh /data/local/tmp/ellen-power.sh
adb -s $serial shell 'cd /data/local/tmp; nohup setsid sh ellen-power.sh >ellen-power.log 2>&1 </dev/null &'
adb -s $serial shell cat /data/local/tmp/ellen-power.log
```

看到 `waiting` 后拔掉 USB 线，保持解锁并静置 3 分钟，再接回电脑。确认日志末尾为 `done`，并检查两次启动都成功。

```powershell
adb -s $serial shell cat /data/local/tmp/ellen-power.log
New-Item -ItemType Directory -Force out/android-performance | Out-Null
adb -s $serial pull /data/local/tmp/ellen-power.csv out/android-performance/power.csv
python -X utf8 android/benchmarks/performance/power.py out/android-performance/power.csv
```

每轮采样约 40 秒，约每秒读取一次电流（µA）和电压（mV），将乘积的均值取绝对值再除以 10⁹ 得到瓦数。该估算受电池计量芯片的更新周期影响。相对桌面的增量包含屏幕内容、刷新率和系统合成等变化，无法单独归因于 GPU。

K100 Pro 上普通的 `cmd battery get current_now` 可能整轮返回缓存值。采样脚本用 `cmd battery get -f current_now` 强制刷新，再读取电压。某轮电流完全不变时，分析脚本会拒绝输出功耗。

也可在同一 Wi-Fi 下使用 [Android 无线调试](https://developer.android.com/tools/adb#connect-to-a-device-over-wi-fi)。先在开发者选项中打开「无线调试」，选择「使用配对码配对设备」，运行 `adb pair IP:配对端口` 并按提示输入配对码。若没有自动连接，运行 `adb connect IP:连接端口`，连接端口从无线调试主页读取。用 `adb devices -l` 确认无线设备序列号。纯电池供电时，启动脚本后直接进入测试，采样期间保持手机静置，结束后通过无线连接拉取结果。

Redmi Note 12 Turbo（Android 13）不支持上述强制刷新命令，脚本通过 `batteryproperties` 读取瞬时电流，电压沿用 `dumpsys battery` 最近一次更新值。该分支依赖 Android 13 的 Binder 返回格式。分析结果同时列出均值和中位数，便于判断短时尖峰对均值的影响。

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

实测见 [Redmi Note 12 Turbo 真机实测](results/redmi-note-12-turbo.md) 和 [Redmi K100 Pro 真机实测](results/redmi-k100-pro.md)。

## 测量内容

- 渲染使用正式的 `PetWebView` 和角色资源，在测试 Activity 里以 144×240dp 测普通待机、增强待机和增强拎起，以 288×480dp 测增强待机。报告包含启动到首个动画帧的时间、实际渲染 FPS、帧间隔 P50/P95、超过 50 ms 的间隔数和 CPU 帧耗时。FPS 由动画渲染循环记录，CPU 帧耗时包含动画、物理和 WebGL 命令提交。窗口合成和独立 GPU 时间需要额外的系统跟踪。
- STT 使用 APK 自带的 `follow_plan.wav`，按 16 kHz 单声道输入正式语音引擎，记录首次模型加载加转写、热转写耗时及 RTF。文件输入便于复测，麦克风和 VAD 耗时另行评估。
- TTS 以固定台词和「平静」参考音频测均衡冷启动及极速、均衡、高质的热合成。记录首块生成时间、合成总时间、音频长度及 RTF。仅合成到内存，手机扬声器保持静音，App 的声线档位与速度设置可继续使用原值。
- `all` 会额外测增强渲染和均衡 TTS 同时运行的表现。组合场景采样一轮，固定采样窗口从合成发起前开始。报告也记录 App 主进程 PSS 和支持设备上的 Android 热状态。

JSON 保留每轮数据，Markdown 取各轮中位数。比较两次运行时，使用同一设备、渲染尺寸、屏幕刷新率、语音模型和朗读速度，并核对两次运行的热状态。
