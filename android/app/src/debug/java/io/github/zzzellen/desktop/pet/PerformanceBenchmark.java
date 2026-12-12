package io.github.zzzellen.desktop.pet;

import android.app.ActivityManager;
import android.app.Activity;
import android.app.Application;
import android.content.Context;
import android.content.Intent;
import android.os.Build;
import android.os.Bundle;
import android.os.Debug;
import android.os.PowerManager;
import android.os.SystemClock;
import android.provider.Settings;
import android.util.Log;
import android.webkit.WebView;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.File;
import java.io.InputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.Arrays;
import java.util.List;
import java.util.Scanner;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;

final class PerformanceBenchmark implements Runnable {
    private static final String REPORT_NAME = "ellen-performance.json";
    private static final String STT_ASSET = "pet/voices/follow_plan.wav";
    private static final String TTS_TEXT = "绳匠，帮忙查一下今天的更新公告。我准备好了，等你说完我们就出发。";
    private static final String OLLAMA_SYSTEM = "你是艾莲桌宠。用简洁的中文回答，给出具体建议。";
    private static final String OLLAMA_PROMPT = "我打算用四十分钟整理桌面文件。请给我三个步骤，每步一句话。";
    private static final int WARMUP_MS = 900;
    private static final AtomicBoolean RUNNING = new AtomicBoolean();

    private final PerformanceBenchmarkActivity activity;
    private final Intent arguments;
    private OfflineVoiceEngine voice;
    private PetWebView renderer;
    private LocalOllamaManager benchmarkOllama;

    PerformanceBenchmark(PerformanceBenchmarkActivity activity) {
        this.activity = activity;
        this.arguments = activity.getIntent();
    }

    @Override
    public void run() {
        JSONObject report = new JSONObject();
        String reportName = REPORT_NAME;
        boolean ownsBenchmark = false;
        try {
            String runId = arguments.getStringExtra("run_id");
            if (runId != null) {
                if (!runId.matches("[a-f0-9]{32}")) throw new IllegalArgumentException("Invalid benchmark run ID");
                reportName = "ellen-performance-" + runId + ".json";
            }
            ownsBenchmark = RUNNING.compareAndSet(false, true);
            if (!ownsBenchmark) throw new IllegalStateException("Another performance benchmark is running");
            String suite = arguments.hasExtra("suite") ? arguments.getStringExtra("suite") : "all";
            if (!suite.equals("all") && !suite.equals("render") && !suite.equals("voice") && !suite.equals("overlay")) {
                throw new IllegalArgumentException("suite must be all, render, voice, or overlay");
            }
            int sampleMs = boundedInt("sample_ms", 4000, 1000, 30000);
            int repeats = boundedInt("repeats", 3, 1, 10);
            String ollamaModel = arguments.getStringExtra("ollama_model");
            boolean voiceChat = arguments.getBooleanExtra("voice_chat", false);
            int frameCap = boundedInt("frame_cap", 30, 0, 240);
            if (frameCap != 30 && !suite.equals("render")) {
                throw new IllegalArgumentException("frame_cap requires the render suite");
            }
            if (ollamaModel != null && !suite.equals("overlay")) {
                throw new IllegalArgumentException("Ollama comparison requires the overlay suite");
            }
            if (voiceChat && (ollamaModel == null || ollamaModel.trim().isEmpty())) {
                throw new IllegalArgumentException("Voice chat comparison requires an Ollama model");
            }
            report.put("suite", suite);
            report.put("repeats", repeats);
            report.put("render_sample_ms", sampleMs);
            report.put("device", new JSONObject().put("model", Build.MODEL)
                    .put("android_sdk", Build.VERSION.SDK_INT).put("app_version", BuildConfig.VERSION_NAME));
            report.put("thermal_at_start", thermalStatus());

            if (!suite.equals("render")) {
                voice = OfflineVoiceEngine.get(activity);
                if (!voice.inspectModels().allReady()) {
                    throw new IllegalStateException("Install the app's STT/TTS models and reference clips before benchmarking voice");
                }
            }
            if (suite.equals("overlay")) {
                runOverlayComparison(report, sampleMs, repeats, ollamaModel, voiceChat);
            } else {
                renderer = activity.pet;
                if (!suite.equals("voice")) runRender(report, sampleMs, repeats, frameCap);
                if (!suite.equals("render")) runVoice(report, repeats);
                if (suite.equals("all")) {
                    configureRender(true, false, 1);
                    SystemClock.sleep(WARMUP_MS);
                    report.put("enhanced_render_during_tts", renderDuringTts(sampleMs));
                }
            }
            report.put("thermal_at_end", thermalStatus());
        } catch (Exception error) {
            try {
                report.put("benchmark_error", error.toString());
            } catch (org.json.JSONException impossible) {
                throw new IllegalStateException(impossible);
            }
        } finally {
            try {
                if (voice != null) voice.stopSpeaking();
                if (benchmarkOllama != null) benchmarkOllama.stopBlocking();
                writeCacheFile(reportName, report.toString());
            } catch (IOException error) {
                Log.e("EllenPerformance", "Could not save benchmark report", error);
            } finally {
                if (ownsBenchmark) RUNNING.set(false);
                activity.runOnUiThread(activity::finish);
            }
        }
    }

    private void writeCacheFile(String name, String contents) throws IOException {
        File path = new File(activity.getCacheDir(), name);
        File temporary = new File(activity.getCacheDir(), name + ".tmp");
        Files.write(temporary.toPath(), contents.getBytes(StandardCharsets.UTF_8));
        Files.move(temporary.toPath(), path.toPath(), StandardCopyOption.REPLACE_EXISTING);
    }

    private int boundedInt(String key, int fallback, int min, int max) {
        int value = arguments.getIntExtra(key, fallback);
        if (value < min || value > max) throw new IllegalArgumentException(key + " must be " + min + "–" + max);
        return value;
    }

    private Object thermalStatus() {
        if (Build.VERSION.SDK_INT < 29) return JSONObject.NULL;
        return activity.getSystemService(PowerManager.class).getCurrentThermalStatus();
    }

    private JSONObject prepareRenderer() throws Exception {
        String firstFrame = awaitJs("window.ellenPet?.firstFrameMs() ?? null", 30000);
        String sampler;
        try (Scanner source = new Scanner(activity.getAssets().open("render-sampler.js"), "UTF-8")) {
            sampler = source.useDelimiter("\\A").next();
        }
        evaluate(sampler);
        var webView = WebView.getCurrentWebViewPackage();
        return new JSONObject().put("first_frame_ms", Double.parseDouble(firstFrame))
                .put("webview_version", webView != null ? webView.versionName : JSONObject.NULL)
                .put("display_refresh_hz", activity.getWindowManager().getDefaultDisplay().getRefreshRate());
    }

    private void runRender(JSONObject report, int sampleMs, int repeats, int frameCap) throws Exception {
        JSONObject render = prepareRenderer();
        report.put("render", render);
        render.put("frame_cap", frameCap);
        evaluate("window.ellenPet.setFrameRateCap(" + frameCap + ")");
        try {
            render.put("standard_idle_1x", renderScenario(false, false, 1, sampleMs, repeats));
            render.put("enhanced_idle_1x", renderScenario(true, false, 1, sampleMs, repeats));
            render.put("enhanced_held_1x", renderScenario(true, true, 1, sampleMs, repeats));
            render.put("enhanced_idle_2x", renderScenario(true, false, 2, sampleMs, repeats));
            render.put("display_refresh_hz_after", activity.getWindowManager().getDefaultDisplay().getRefreshRate());
        } finally {
            evaluate("window.ellenPet.setFrameRateCap(30)");
        }
        render.put("app_pss_kb", Debug.getPss());
    }

    private void configureRender(boolean enhanced, boolean held, int scale) throws Exception {
        updateView(() -> {
            activity.setPetScale(scale);
            renderer.setPetPaused(false);
            renderer.setEnhancedRendering(enhanced);
            renderer.setPetHeld(held);
        });
    }

    private JSONArray renderScenario(boolean enhanced, boolean held, int scale, int sampleMs, int repeats)
            throws Exception {
        configureRender(enhanced, held, scale);
        return renderSamples(sampleMs, repeats);
    }

    private JSONArray renderSamples(int sampleMs, int repeats) throws Exception {
        JSONArray runs = new JSONArray();
        for (int i = 0; i < repeats; i++) {
            long sampleEnds = startRenderSample(WARMUP_MS, sampleMs);
            runs.put(awaitRenderSample(sampleEnds));
        }
        return runs;
    }

    private JSONObject renderDuringTts(int sampleMs) throws Exception {
        long sampleEnds = startRenderSample(0, sampleMs);
        JSONObject speech = synthesize(OfflineVoiceEngine.QualityTier.BALANCED);
        return new JSONObject().put("render", awaitRenderSample(sampleEnds)).put("tts", speech);
    }

    private void runOverlayComparison(JSONObject report, int sampleMs, int repeats, String ollamaModel,
                                      boolean voiceChat) throws Exception {
        if (!Settings.canDrawOverlays(activity)) {
            throw new IllegalStateException("Allow Ellen to display over other apps before running the overlay benchmark");
        }
        updateView(() -> {
            renderer = PetOverlayService.activeWindow();
            if (renderer == null) activity.startForegroundService(new Intent(activity, PetOverlayService.class));
        });
        long deadline = SystemClock.elapsedRealtime() + 10000;
        while (renderer == null && SystemClock.elapsedRealtime() < deadline) {
            updateView(() -> renderer = PetOverlayService.activeWindow());
            if (renderer == null) SystemClock.sleep(100);
        }
        if (renderer == null) throw new IllegalStateException("Could not open Ellen's overlay window");
        final boolean[] wasKeepingScreenOn = new boolean[1];
        String originalMotion = PetOverlayService.currentMotion();
        MainPage mainPage = new MainPage(activity.getTaskId());
        Application app = activity.getApplication();
        updateView(() -> {
            wasKeepingScreenOn[0] = renderer.getKeepScreenOn();
            renderer.setKeepScreenOn(true);
            renderer.setMotion("campus");
            app.registerActivityLifecycleCallbacks(mainPage);
        });
        try {
            JSONObject comparison = prepareRenderer();
            comparison.put("render_mode", PetOverlayService.isEnhancedRendering(activity) ? "enhanced" : "standard");
            report.put("overlay", comparison);

            updateView(() -> {
                Intent main = new Intent(activity, MainActivity.class)
                        .addFlags(Intent.FLAG_ACTIVITY_CLEAR_TOP | Intent.FLAG_ACTIVITY_SINGLE_TOP);
                activity.startActivity(main);
                activity.finish();
            });
            mainPage.opened.get(15, TimeUnit.SECONDS);
            float[] samples = sttInput();
            double audioSeconds = samples.length / (double) VoiceRecorder.SAMPLE_RATE;
            comparison.put("stt_audio_seconds", audioSeconds);
            transcribe(samples, audioSeconds);
            synthesize(OfflineVoiceEngine.QualityTier.BALANCED);

            JSONObject ollama = ollamaModel == null || voiceChat ? null : startOllamaBenchmark(report, ollamaModel);
            EllenLlmConfig deepSeek = voiceChat ? deepSeekConfig() : null;
            EllenLlmConfig local = voiceChat ? ollamaConfig(ollamaModel) : null;
            VoiceChatBenchmark chat = voiceChat ? new VoiceChatBenchmark(activity, voice) : null;
            JSONObject voiceComparison = null;
            if (voiceChat) {
                voiceComparison = ensureOllamaForBenchmark(ollamaModel)
                        .put("fixture", VoiceChatBenchmark.FIXTURE).put("system", VoiceChatBenchmark.SYSTEM_PROMPT)
                        .put("ollama_model", local.model).put("deepseek_model", EllenLlmClient.resolveWireModelName(deepSeek));
                report.put("voice_chat", voiceComparison);
            }
            comparison.put("main_open", overlayPhase(mainPage, true, samples, audioSeconds, sampleMs, repeats));
            if (ollama != null) ollama.put("main_open", ollamaSamples(mainPage, true, ollamaModel, repeats));
            if (voiceChat) {
                checkOverlayState(mainPage, true);
                JSONObject first = new JSONObject();
                voiceComparison.put("first_request", first);
                first.put("deepseek", sampleVoiceChat(chat, deepSeek));
                first.put("ollama", sampleVoiceChat(chat, local));
                measureVoiceChat(mainPage, true, chat, local, deepSeek, repeats, voiceComparison);
            }
            updateView(mainPage::finish);
            mainPage.closed.get(15, TimeUnit.SECONDS);
            SystemClock.sleep(WARMUP_MS);
            comparison.put("main_closed", overlayPhase(mainPage, false, samples, audioSeconds, sampleMs, repeats));
            if (ollama != null) ollama.put("main_closed", ollamaSamples(mainPage, false, ollamaModel, repeats));
            if (voiceChat) measureVoiceChat(mainPage, false, chat, local, deepSeek, repeats, voiceComparison);
        } finally {
            updateView(() -> {
                app.unregisterActivityLifecycleCallbacks(mainPage);
                mainPage.finish();
                renderer.setMotion(originalMotion);
                renderer.setKeepScreenOn(wasKeepingScreenOn[0]);
                renderer.evaluateJavascript("window.ellenPet?.setFrameObserver(null); delete window.ellenRenderSampler;", null);
            });
        }
    }

    private JSONObject overlayPhase(MainPage mainPage, boolean open, float[] sttSamples, double audioSeconds,
                                    int sampleMs, int repeats) throws Exception {
        checkOverlayState(mainPage, open);
        ActivityManager.RunningAppProcessInfo process = new ActivityManager.RunningAppProcessInfo();
        ActivityManager.getMyMemoryState(process);

        JSONArray render = new JSONArray();
        JSONArray synthRender = new JSONArray();
        JSONArray stt = new JSONArray();
        JSONArray tts = new JSONArray();
        for (int i = 0; i < repeats; i++) {
            checkOverlayState(mainPage, open);
            render.put(awaitRenderSample(startRenderSample(0, sampleMs)));
            stt.put(transcribe(sttSamples, audioSeconds));
            JSONObject overlap = renderDuringTts(sampleMs);
            tts.put(overlap.getJSONObject("tts"));
            synthRender.put(overlap.getJSONObject("render"));
        }
        checkOverlayState(mainPage, open);
        return new JSONObject().put("main_page_open", open).put("process_importance", process.importance)
                .put("display_refresh_hz", activity.getWindowManager().getDefaultDisplay().getRefreshRate())
                .put("thermal_status", thermalStatus()).put("render", render).put("render_during_tts", synthRender)
                .put("stt", stt).put("tts", tts);
    }

    private JSONObject startOllamaBenchmark(JSONObject report, String model) throws Exception {
        JSONObject ollama = ensureOllamaForBenchmark(model).put("model", model).put("system", OLLAMA_SYSTEM)
                .put("prompt", OLLAMA_PROMPT);
        report.put("ollama", ollama);
        ollama.put("first_request", ollamaSample(model));
        return ollama;
    }

    private JSONObject ensureOllamaForBenchmark(String model) throws Exception {
        LocalOllamaManager manager = LocalOllamaManager.get(activity);
        boolean alreadyRunning = manager.isManagedProcessAlive();
        long startedAt = SystemClock.elapsedRealtime();
        try {
            if (!manager.ensureRunning() || !manager.isManagedProcessAlive()) {
                throw new IllegalStateException("The benchmark needs the Ollama server bundled with the APK");
            }
        } finally {
            if (!alreadyRunning && manager.isManagedProcessAlive()) {
                benchmarkOllama = manager;
                benchmarkOllama.noteActiveModel(model);
            }
        }
        long startupMs = SystemClock.elapsedRealtime() - startedAt;
        return new JSONObject().put("server_already_running", alreadyRunning)
                .put("server_ready_ms", startupMs);
    }

    private EllenLlmConfig deepSeekConfig() {
        EllenLlmConfig.Preset preset = EllenLlmConfig.Preset.DEEPSEEK;
        EllenLlmConfig.PresetValues saved = EllenLlmConfig.loadPresetValues(activity, preset);
        return new EllenLlmConfig(true, preset.id, saved.baseUrl, saved.model, saved.apiKey, "", false, false);
    }

    private void measureVoiceChat(MainPage mainPage, boolean open, VoiceChatBenchmark benchmark,
                                  EllenLlmConfig local, EllenLlmConfig deepSeek, int repeats, JSONObject report) throws Exception {
        JSONArray ollamaRuns = new JSONArray();
        JSONArray deepSeekRuns = new JSONArray();
        report.put(open ? "main_open" : "main_closed", new JSONObject().put("ollama", ollamaRuns)
                .put("deepseek", deepSeekRuns));
        for (int i = 0; i < repeats; i++) {
            checkOverlayState(mainPage, open);
            if ((i + (open ? 0 : 1)) % 2 == 0) {
                ollamaRuns.put(sampleVoiceChat(benchmark, local));
                deepSeekRuns.put(sampleVoiceChat(benchmark, deepSeek));
            } else {
                deepSeekRuns.put(sampleVoiceChat(benchmark, deepSeek));
                ollamaRuns.put(sampleVoiceChat(benchmark, local));
            }
        }
        checkOverlayState(mainPage, open);
    }

    private JSONObject sampleVoiceChat(VoiceChatBenchmark benchmark, EllenLlmConfig config) throws Exception {
        if (!config.isReady()) throw new IllegalStateException("Configure " + config.presetId + " before running the voice chat benchmark");
        return benchmark.measure(config);
    }

    private JSONArray ollamaSamples(MainPage mainPage, boolean open, String model, int repeats) throws Exception {
        JSONArray runs = new JSONArray();
        for (int i = 0; i < repeats; i++) {
            checkOverlayState(mainPage, open);
            runs.put(ollamaSample(model));
        }
        checkOverlayState(mainPage, open);
        return runs;
    }

    private JSONObject ollamaSample(String model) throws Exception {
        List<EllenLlmClient.Message> messages = Arrays.asList(new EllenLlmClient.Message("system", OLLAMA_SYSTEM),
                new EllenLlmClient.Message("user", OLLAMA_PROMPT));
        OllamaSample sample = new OllamaSample();
        EllenLlmClient.streamChat(ollamaConfig(model), messages, null, sample);
        return sample.result();
    }

    private static EllenLlmConfig ollamaConfig(String model) {
        return new EllenLlmConfig(true, EllenLlmConfig.Preset.OLLAMA.id,
                LocalOllamaManager.LOCAL_ORIGIN, model, "", "", false, false);
    }

    private static final class OllamaSample implements EllenLlmClient.StreamCallback {
        private final long startedAt = SystemClock.elapsedRealtimeNanos();
        private double firstTextMs = -1;
        private long elapsedMs = -1;
        private JSONObject metrics;
        private String error;

        @Override
        public void onDelta(String accumulatedRaw) {
            if (firstTextMs < 0 && !accumulatedRaw.trim().isEmpty()) {
                firstTextMs = (SystemClock.elapsedRealtimeNanos() - startedAt) / 1_000_000.0;
            }
        }

        @Override
        public void onComplete(String fullRaw, long elapsedMs) {
            this.elapsedMs = elapsedMs;
        }

        @Override
        public void onOllamaMetrics(JSONObject finalChunk) {
            metrics = finalChunk;
        }

        @Override
        public void onError(String message) {
            error = message;
        }

        JSONObject result() throws Exception {
            if (error != null) throw new IllegalStateException(error);
            if (elapsedMs < 0 || firstTextMs < 0 || metrics == null) {
                throw new IllegalStateException("Incomplete response from the bundled Ollama server");
            }
            long tokens = metrics.getLong("eval_count");
            long evalNanos = metrics.getLong("eval_duration");
            if (tokens <= 0 || evalNanos <= 0) throw new IllegalStateException("Ollama returned no generation timings");
            return new JSONObject().put("first_text_ms", firstTextMs).put("elapsed_ms", elapsedMs)
                    .put("load_ms", metrics.getLong("load_duration") / 1_000_000.0)
                    .put("prompt_tokens", metrics.optLong("prompt_eval_count"))
                    .put("generated_tokens", tokens).put("tokens_per_second", tokens * 1_000_000_000.0 / evalNanos);
        }
    }

    private void checkOverlayState(MainPage mainPage, boolean open) throws Exception {
        updateView(() -> {
            if (!mainPage.matches(open)) {
                throw new IllegalStateException("Ellen's main page changed state during measurement");
            }
            if (renderer != PetOverlayService.activeWindow() || !renderer.isShown()) {
                throw new IllegalStateException("The floating pet is no longer visible");
            }
        });
        if (!"\"visible\"".equals(evaluate("document.visibilityState"))) {
            throw new IllegalStateException("The floating pet WebView is hidden");
        }
    }

    private static final class MainPage implements Application.ActivityLifecycleCallbacks {
        final CompletableFuture<Void> opened = new CompletableFuture<>();
        final CompletableFuture<Void> closed = new CompletableFuture<>();
        private final int taskId;
        private Activity main;
        private Activity resumedMain;

        MainPage(int taskId) {
            this.taskId = taskId;
        }

        void finish() {
            if (main != null && !main.isFinishing()) main.finish();
        }

        boolean matches(boolean open) {
            return open ? main != null && resumedMain == main && main.hasWindowFocus()
                    : main == null && resumedMain == null && closed.isDone();
        }

        @Override
        public void onActivityResumed(Activity activity) {
            if (activity instanceof MainActivity) {
                resumedMain = activity;
                if (activity.getTaskId() == taskId) {
                    main = activity;
                    opened.complete(null);
                }
            }
        }

        @Override
        public void onActivityPaused(Activity activity) {
            if (activity == resumedMain) resumedMain = null;
        }

        @Override
        public void onActivityDestroyed(Activity activity) {
            if (activity == resumedMain) resumedMain = null;
            if (activity == main) {
                main = null;
                closed.complete(null);
            }
        }

        @Override
        public void onActivityCreated(Activity activity, Bundle state) {
            if (activity instanceof MainActivity && activity.getTaskId() == taskId) main = activity;
        }

        @Override
        public void onActivityStarted(Activity activity) {}

        @Override
        public void onActivityStopped(Activity activity) {}

        @Override
        public void onActivitySaveInstanceState(Activity activity, Bundle state) {}
    }

    private long startRenderSample(int warmupMs, int sampleMs) throws Exception {
        if (!"true".equals(evaluate("window.ellenRenderSampler.start(" + warmupMs + "," + sampleMs + ")"))) {
            throw new IllegalStateException("Could not start renderer capture");
        }
        return SystemClock.elapsedRealtime() + warmupMs + sampleMs;
    }

    private JSONObject awaitRenderSample(long sampleEnds) throws Exception {
        SystemClock.sleep(Math.max(0, sampleEnds - SystemClock.elapsedRealtime()));
        return new JSONObject(awaitJs("window.ellenRenderSampler.result", 10000));
    }

    private String awaitJs(String expression, long timeoutMs) throws Exception {
        long deadline = SystemClock.elapsedRealtime() + timeoutMs;
        while (SystemClock.elapsedRealtime() < deadline) {
            if (activity.rendererFailed) throw new IllegalStateException("WebView renderer failed");
            String value = evaluate(expression);
            if (value != null && !value.equals("null")) return value;
            SystemClock.sleep(200);
        }
        throw new IllegalStateException("No renderer result for " + expression + "; keep the display awake and unlocked");
    }

    private String evaluate(String javascript) throws Exception {
        CompletableFuture<String> result = new CompletableFuture<>();
        activity.runOnUiThread(() -> renderer.evaluateJavascript(javascript, result::complete));
        return result.get(5, TimeUnit.SECONDS);
    }

    private void updateView(Runnable action) throws Exception {
        CompletableFuture<Void> done = new CompletableFuture<>();
        activity.runOnUiThread(() -> {
            try {
                action.run();
                done.complete(null);
            } catch (RuntimeException error) {
                done.completeExceptionally(error);
            }
        });
        done.get(5, TimeUnit.SECONDS);
    }

    private void runVoice(JSONObject report, int repeats) throws Exception {
        if (activity.pet != null) updateView(() -> activity.pet.setPetPaused(true));
        float[] samples = sttInput();
        double audioSeconds = samples.length / (double) VoiceRecorder.SAMPLE_RATE;
        JSONObject speech = new JSONObject();
        report.put("voice", speech);

        JSONObject stt = new JSONObject().put("input_asset", STT_ASSET).put("audio_seconds", audioSeconds);
        speech.put("stt", stt);
        stt.put("cold", transcribe(samples, audioSeconds));
        JSONArray sttWarm = new JSONArray();
        for (int i = 0; i < repeats; i++) sttWarm.put(transcribe(samples, audioSeconds));
        stt.put("warm", sttWarm);

        JSONObject tts = new JSONObject().put("text", TTS_TEXT).put("speed_multiplier", voice.getSpeedMultiplier());
        speech.put("tts", tts);
        tts.put("cold_balanced", synthesize(OfflineVoiceEngine.QualityTier.BALANCED));
        JSONObject warm = new JSONObject();
        tts.put("warm", warm);
        for (OfflineVoiceEngine.QualityTier tier : OfflineVoiceEngine.QualityTier.values()) {
            JSONArray runs = new JSONArray();
            for (int i = 0; i < repeats; i++) runs.put(synthesize(tier));
            warm.put(tier.key, runs);
        }
        speech.put("app_pss_kb", Debug.getPss());
    }

    private float[] sttInput() throws Exception {
        Context target = activity;
        File input = File.createTempFile("benchmark-stt-", ".wav", target.getCacheDir());
        LipSyncAnalyzer.WavAudio wav;
        try (InputStream asset = target.getAssets().open(STT_ASSET)) {
            Files.copy(asset, input.toPath(), StandardCopyOption.REPLACE_EXISTING);
            wav = LipSyncAnalyzer.readMonoWav(input);
        } finally {
            Files.deleteIfExists(input.toPath());
        }
        // This fixture is 48 kHz. Average each group of three samples before passing it to STT.
        if (wav.sampleRate != 3 * VoiceRecorder.SAMPLE_RATE || wav.samples.length < 3) {
            throw new IllegalStateException("Expected a non-empty 48 kHz STT fixture");
        }
        float[] samples = new float[wav.samples.length / 3];
        for (int i = 0; i < samples.length; i++) {
            int start = i * 3;
            samples[i] = (wav.samples[start] + wav.samples[start + 1] + wav.samples[start + 2]) / 3;
        }
        return samples;
    }

    private JSONObject transcribe(float[] samples, double audioSeconds) throws Exception {
        CompletableFuture<Long> result = new CompletableFuture<>();
        voice.transcribeAsync(samples, new OfflineVoiceEngine.TranscribeCallback() {
            @Override
            public void onResult(String text, long elapsedMs) {
                if (text.isEmpty()) onError("STT fixture produced an empty transcript");
                else result.complete(elapsedMs);
            }

            @Override
            public void onError(String error) {
                result.completeExceptionally(new IllegalStateException(error));
            }
        });
        long elapsed = result.get(60, TimeUnit.SECONDS);
        return new JSONObject().put("elapsed_ms", elapsed).put("rtf", elapsed / 1000.0 / audioSeconds);
    }

    private JSONObject synthesize(OfflineVoiceEngine.QualityTier tier) throws Exception {
        CompletableFuture<double[]> result = new CompletableFuture<>();
        voice.synthesizeAsync(TTS_TEXT, "calm", tier, false, new OfflineVoiceEngine.SpeakCallback() {
            @Override
            public void onStatus(String status) {}

            @Override
            public void onChunkPlaying(int[] lipSyncFrames) {}

            @Override
            public void onComplete(long firstChunkMs, long totalMs, float audioSeconds) {
                if (audioSeconds <= 0) onError("TTS produced no audio");
                else result.complete(new double[]{firstChunkMs, totalMs, audioSeconds});
            }

            @Override
            public void onError(String error) {
                result.completeExceptionally(new IllegalStateException(error));
            }
        });
        double[] sample = result.get(120, TimeUnit.SECONDS);
        return new JSONObject().put("first_audio_ms", sample[0]).put("elapsed_ms", sample[1])
                .put("audio_seconds", sample[2]).put("rtf", sample[1] / 1000.0 / sample[2]);
    }
}
