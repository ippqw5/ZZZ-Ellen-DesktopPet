# Android 离线语音识别基准

[cases.json](cases.json) 包含 13 条台词，覆盖中英混读、纯英文、同音专名和普通中文。`01-user-example.wav` 的参考文本保留了用户输入的「怪物猎人凌越 DLC」。每条台词可以指定需要原样识别的关键词，例如 `Ellen`、`凌越` 和 `DLC`。

## 运行

需要 Python 3.8 或更新版本、ADB，以及手机上解压的 [sherpa-onnx Android ARM64 CLI](https://github.com/k2-fsa/sherpa-onnx/releases/tag/v2.0.4) 和 [SenseVoice 模型](https://k2-fsa.github.io/sherpa/onnx/sense-voice/pretrained.html)。`--device-lab` 默认使用 `/data/local/tmp/ellen-voice-lab`，目录下应有 `bin/sherpa-onnx-offline`、`lib/` 和 `models/sensevoice/{model.int8.onnx,tokens.txt}`。需要复现安装版的结果时，CLI 和 App 应使用同一版 sherpa-onnx、模型和词表。

在仓库根目录运行。合成样本使用本机 Windows 语音，默认中文 Huihui、英文 David，可用 `-ChineseVoice` 和 `-EnglishVoice` 更换。

```powershell
.\android\benchmarks\stt\generate_samples.ps1 -OutputDir out/android-stt-benchmark/wav
python android/benchmarks/stt/benchmark.py --audio-dir out/android-stt-benchmark/wav --output out/android-stt-benchmark/result.json
```

如果 ADB 位于另一个工作树，用 `--adb` 指定 `adb.exe`。使用真人录音时，将音频保存为单声道 16 kHz、16 位 PCM WAV，并用 `--manifest` 指定台词清单。每条记录需要 `file` 和 `text`，可选 `group` 和 `terms`。同一段录音会分别用 `zh` 和 `auto` 识别。

可以加 `--zipformer-hotwords <热词文件>`，在同一批音频上比较中英 Zipformer 开关热词的效果。把 CLI 的 `sherpa-onnx` 放在设备上的 `bin/`，把[中英 Zipformer](https://k2-fsa.github.io/sherpa/onnx/hotwords/index.html#modeling-unit-is-cjkchar-bpe) 的 `tokens.txt`、`bpe.vocab`、INT8 编码器与 joiner、FP32 解码器放在 `models/zipformer-bilingual/`。热词文件每行一个词，两组都使用 `modified_beam_search`，启用热词时权重为 `1.5`。

## 读取报告

- 字符错误率（CER）用字符编辑距离之和除以参考字符总数。评分忽略大小写、标点和空白。报告保留原始识别文字，方便定位漏字、同音字和大小写差异。
- 整句一致率和关键词命中分开计数。英文关键词允许单词或字母间有空格，`D. L. C.` 也计为 `DLC`。
- 实时因子（RTF）用 CLI 的解码耗时除以音频总长，反映模型处理 WAV 的速度。

`zh` 使用 App 当前的识别器参数。`auto` 只改语言参数。两组都测原始识别结果，范围是文件解码，App 的麦克风收音和转写后替换另行评估。合成样本适合复测已知问题，真人录音适合评估实际口音和环境。

用 JDK 17 可单独运行 App 转写后处理的回归测试。

```powershell
New-Item -ItemType Directory -Force out/android-stt-benchmark/transcript-test-classes | Out-Null
javac -encoding UTF-8 -d out/android-stt-benchmark/transcript-test-classes android/app/src/main/java/io/github/zzzellen/desktop/pet/TranscriptNormalizer.java android/benchmarks/stt/TranscriptNormalizerSmoke.java
java -cp out/android-stt-benchmark/transcript-test-classes io.github.zzzellen.desktop.pet.TranscriptNormalizerSmoke
```
