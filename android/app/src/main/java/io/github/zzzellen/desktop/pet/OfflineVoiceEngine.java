package io.github.zzzellen.desktop.pet;

import android.content.Context;
import android.content.SharedPreferences;
import android.media.AudioAttributes;
import android.media.AudioFormat;
import android.media.AudioTrack;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;

import com.k2fsa.sherpa.onnx.FeatureConfig;
import com.k2fsa.sherpa.onnx.GenerationConfig;
import com.k2fsa.sherpa.onnx.OfflineModelConfig;
import com.k2fsa.sherpa.onnx.OfflineRecognizer;
import com.k2fsa.sherpa.onnx.OfflineRecognizerConfig;
import com.k2fsa.sherpa.onnx.OfflineRecognizerResult;
import com.k2fsa.sherpa.onnx.OfflineSenseVoiceModelConfig;
import com.k2fsa.sherpa.onnx.OfflineStream;
import com.k2fsa.sherpa.onnx.OfflineTts;
import com.k2fsa.sherpa.onnx.OfflineTtsConfig;
import com.k2fsa.sherpa.onnx.OfflineTtsModelConfig;
import com.k2fsa.sherpa.onnx.OfflineTtsZipVoiceModelConfig;

import org.json.JSONObject;

import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.AtomicMoveNotSupportedException;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.Collections;
import java.util.HashMap;
import java.util.Iterator;
import java.util.Map;
import java.util.concurrent.BlockingQueue;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.LinkedBlockingQueue;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicLong;

/**
 * Fully offline, zero-cost on-device STT (SenseVoice-Small int8) and fine-tuned distilled
 * Ellen TTS (ZipVoice S2 int8 + Vocos 24kHz) powered by sherpa-onnx, with streaming chunk
 * playback and live 30 Hz lip-sync output.
 */
final class OfflineVoiceEngine {
    private static final String TAG = "EllenOfflineVoice";
    private static final String VOICE_PREFS = "offline_voice";
    private static final String PREF_QUALITY = "quality_tier";
    private static final String PREF_SPEED = "speed_multiplier";
    private static final int NUM_THREADS = 4;
    private static final int TTS_SAMPLE_RATE = 24000;

    enum QualityTier {
        FAST("fast", "极速", false, 3),
        BALANCED("balanced", "均衡", false, 4),
        HIGH("high", "高质", true, 4);

        final String key;
        final String labelZh;
        final boolean useFullRef;
        final int steps;

        QualityTier(String key, String labelZh, boolean useFullRef, int steps) {
            this.key = key;
            this.labelZh = labelZh;
            this.useFullRef = useFullRef;
            this.steps = steps;
        }

        static QualityTier fromKey(String key) {
            if (key != null) {
                for (QualityTier t : values()) {
                    if (t.key.equalsIgnoreCase(key)) {
                        return t;
                    }
                }
            }
            return BALANCED;
        }
    }

    static final class ModelStatus {
        final File rootDir;
        final boolean sttReady;
        final boolean ttsReady;
        final boolean refsReady;

        ModelStatus(File rootDir, boolean sttReady, boolean ttsReady, boolean refsReady) {
            this.rootDir = rootDir;
            this.sttReady = sttReady;
            this.ttsReady = ttsReady;
            this.refsReady = refsReady;
        }

        boolean allReady() {
            return sttReady && ttsReady && refsReady;
        }
    }

    interface TranscribeCallback {
        void onResult(String text, long elapsedMs);
        void onError(String error);
    }

    interface SpeakCallback {
        void onStatus(String status);
        void onChunkPlaying(int[] lipSyncFrames);
        default void onFirstPcm(long timestampMs) {}
        default void onFirstAudioWritten(long timestampMs) {}
        default void onPlaybackDrained(long timestampMs) {}
        default void onPlaybackError(String message) {}
        void onComplete(long firstChunkMs, long totalMs, float audioSeconds);
        void onError(String error);
    }

    private static final class RefClip {
        final String text;
        final int sampleRate;
        final float[] samples;

        RefClip(String text, int sampleRate, float[] samples) {
            this.text = text;
            this.sampleRate = sampleRate;
            this.samples = samples;
        }
    }

    private static final class EmotionRef {
        final float baseSpeed;
        final RefClip shortClip;
        final RefClip fullClip;

        EmotionRef(float baseSpeed, RefClip shortClip, RefClip fullClip) {
            this.baseSpeed = baseSpeed;
            this.shortClip = shortClip;
            this.fullClip = fullClip;
        }

        RefClip pick(boolean preferFull) {
            if (preferFull && fullClip != null) {
                return fullClip;
            }
            return shortClip != null ? shortClip : fullClip;
        }
    }

    private static final class AudioChunk {
        final long generation;
        final float[] samples;
        final int sampleRate;
        final int[] lipSyncFrames;
        final boolean endOfStream;
        final SpeakCallback callback;

        AudioChunk(long generation, float[] samples, int sampleRate, int[] lipSyncFrames, boolean endOfStream,
                   SpeakCallback callback) {
            this.generation = generation;
            this.samples = samples;
            this.sampleRate = sampleRate;
            this.lipSyncFrames = lipSyncFrames;
            this.endOfStream = endOfStream;
            this.callback = callback;
        }
    }

    private static OfflineVoiceEngine instance;

    static synchronized OfflineVoiceEngine get(Context context) {
        if (instance == null) {
            instance = new OfflineVoiceEngine(context.getApplicationContext());
        }
        return instance;
    }

    private final Context appContext;
    private final Handler mainHandler = new Handler(Looper.getMainLooper());
    private final ExecutorService sttExecutor = Executors.newSingleThreadExecutor(r -> {
        Thread t = new Thread(r, "ellen-stt");
        t.setPriority(Thread.NORM_PRIORITY);
        return t;
    });
    private final ExecutorService ttsExecutor = Executors.newSingleThreadExecutor(r -> {
        Thread t = new Thread(r, "ellen-tts");
        t.setPriority(Thread.NORM_PRIORITY);
        return t;
    });

    private final AtomicLong activeSpeechGen = new AtomicLong(0);
    private final BlockingQueue<AudioChunk> playbackQueue = new LinkedBlockingQueue<>();
    private final AtomicBoolean playbackThreadStarted = new AtomicBoolean(false);
    private volatile AudioTrack activeTrack;
    private volatile float speedMultiplier;
    private volatile QualityTier qualityTier;

    void setSpeedMultiplier(float speed) {
        this.speedMultiplier = Math.max(0.75f, Math.min(1.25f, speed));
        appContext.getSharedPreferences(VOICE_PREFS, Context.MODE_PRIVATE)
                .edit()
                .putFloat(PREF_SPEED, this.speedMultiplier)
                .apply();
    }

    float getSpeedMultiplier() {
        return speedMultiplier;
    }

    void setQualityTier(QualityTier tier) {
        if (tier == null) {
            return;
        }
        this.qualityTier = tier;
        appContext.getSharedPreferences(VOICE_PREFS, Context.MODE_PRIVATE)
                .edit()
                .putString(PREF_QUALITY, tier.key)
                .apply();
    }

    QualityTier getQualityTier() {
        return qualityTier;
    }

    private OfflineRecognizer recognizer;
    private Map<String, String> transcriptAliases;
    private OfflineTts tts;
    private final Map<String, EmotionRef> emotionRefs = new HashMap<>();

    private OfflineVoiceEngine(Context appContext) {
        this.appContext = appContext;
        SharedPreferences prefs = appContext.getSharedPreferences(VOICE_PREFS, Context.MODE_PRIVATE);
        this.speedMultiplier = prefs.getFloat(PREF_SPEED, 0.92f);
        String savedTier = prefs.getString(PREF_QUALITY, null);
        if (savedTier != null) {
            this.qualityTier = QualityTier.fromKey(savedTier);
        } else {
            this.qualityTier = Runtime.getRuntime().availableProcessors() >= 8
                    ? QualityTier.BALANCED : QualityTier.FAST;
        }
    }

    File modelRootDir() {
        if (!BuildConfig.DEBUG) {
            return new File(appContext.getFilesDir(), "bundled-voice-v1");
        }
        File internal = new File(appContext.getFilesDir(), "voice-models");
        if (hasAnyModels(internal)) {
            return internal;
        }
        File ext = appContext.getExternalFilesDir("voice-models");
        if (ext != null) {
            ensureModelDirs(ext);
            return ext;
        }
        ensureModelDirs(internal);
        return internal;
    }

    private static boolean hasAnyModels(File root) {
        return new File(root, "stt/model.int8.onnx").isFile()
                || new File(root, "tts/decoder.int8.onnx").isFile();
    }

    private static void ensureModelDirs(File root) {
        new File(root, "stt").mkdirs();
        new File(root, "tts/refs").mkdirs();
    }

    ModelStatus inspectModels() {
        File root = modelRootDir();
        // Release assets are verified at build time. Materialize each model on its worker thread.
        if (!BuildConfig.DEBUG) {
            return new ModelStatus(root, hasAssets("stt"), hasAssets("tts"), hasAssets("tts/refs"));
        }
        boolean sttReady = new File(root, "stt/model.int8.onnx").isFile()
                && new File(root, "stt/tokens.txt").isFile();
        boolean ttsReady = new File(root, "tts/encoder.int8.onnx").isFile()
                && new File(root, "tts/decoder.int8.onnx").isFile()
                && new File(root, "tts/vocos_24khz.onnx").isFile()
                && new File(root, "tts/lexicon.txt").isFile()
                && new File(root, "tts/tokens.txt").isFile();
        boolean refsReady = new File(root, "tts/refs/refs.json").isFile()
                && new File(root, "tts/refs/calm.wav").isFile();
        return new ModelStatus(root, sttReady, ttsReady, refsReady);
    }

    private boolean hasAssets(String group) {
        try {
            String[] entries = appContext.getAssets().list("voice-models/" + group);
            return entries != null && entries.length > 0;
        } catch (IOException e) {
            Log.e(TAG, "Cannot read voice assets: " + group, e);
            return false;
        }
    }

    void transcribeAsync(float[] pcm16k, TranscribeCallback callback) {
        sttExecutor.execute(() -> {
            long t0 = SystemClock.elapsedRealtime();
            try {
                OfflineRecognizer rec = ensureRecognizer();
                OfflineStream stream = rec.createStream();
                try {
                    stream.acceptWaveform(pcm16k, VoiceRecorder.SAMPLE_RATE);
                    rec.decode(stream);
                    OfflineRecognizerResult result = rec.getResult(stream);
                    String raw = result != null && result.getText() != null ? result.getText().trim() : "";
                    String text = TranscriptNormalizer.normalize(raw, transcriptAliases());
                    long elapsed = SystemClock.elapsedRealtime() - t0;
                    mainHandler.post(() -> callback.onResult(text, elapsed));
                } finally {
                    stream.release();
                }
            } catch (Throwable t) {
                Log.e(TAG, "STT failed", t);
                String msg = t.getMessage() != null ? t.getMessage() : t.getClass().getSimpleName();
                mainHandler.post(() -> callback.onError("STT 失败：" + msg));
            }
        });
    }

    void speakAsync(String text, String emotion, SpeakCallback callback) {
        synthesizeAsync(text, emotion, null, true, callback);
    }

    void synthesizeAsync(String text, String emotion, QualityTier tier, boolean playAudio, SpeakCallback callback) {
        if (text == null || text.trim().isEmpty()) {
            return;
        }
        StreamSession session = beginStreamSpeech(callback, tier, playAudio);
        session.enqueueSentence(text.trim(), emotion);
        session.finish();
    }

    StreamSession beginStreamSpeech(SpeakCallback callback) {
        return beginStreamSpeech(callback, null, true);
    }

    StreamSession beginStreamSpeech(SpeakCallback callback, QualityTier tier, boolean playAudio) {
        long gen = activeSpeechGen.incrementAndGet();
        stopPlaybackInternal();
        if (playAudio) {
            ensurePlaybackThread();
        }
        return new StreamSession(gen, callback, tier, playAudio);
    }

    final class StreamSession {
        private final long gen;
        private final SpeakCallback callback;
        private final QualityTier tierOverride;
        private final boolean playAudio;
        private final long startMs = SystemClock.elapsedRealtime();
        private final AtomicBoolean closed = new AtomicBoolean(false);
        private volatile long firstChunkMs = -1L;
        private int totalSamples;
        private int sampleRate = TTS_SAMPLE_RATE;
        private boolean anyEnqueued;
        private boolean failed;

        StreamSession(long gen, SpeakCallback callback, QualityTier tierOverride, boolean playAudio) {
            this.gen = gen;
            this.callback = callback;
            this.tierOverride = tierOverride;
            this.playAudio = playAudio;
        }

        void enqueueSentence(String text, String emotion) {
            if (closed.get() || text == null || text.trim().isEmpty()) {
                return;
            }
            final String cleanText = text.trim();
            final String emo = (emotion == null || emotion.isEmpty()) ? "calm" : emotion.toLowerCase();
            ttsExecutor.execute(() -> {
                if (activeSpeechGen.get() != gen || failed) {
                    return;
                }
                try {
                    if (!anyEnqueued) {
                        postStatus(callback, "正在合成艾莲语音…");
                    }
                    anyEnqueued = true;
                    OfflineTts engine = ensureTts();
                    EmotionRef ref = resolveEmotionRef(emo);
                    QualityTier tier = tierOverride != null ? tierOverride : qualityTier;
                    RefClip clip = ref.pick(tier.useFullRef);
                    if (clip == null) {
                        throw new IOException("缺少情绪参考音频：" + emo);
                    }
                    if (activeSpeechGen.get() != gen) {
                        return;
                    }

                    GenerationConfig cfg = new GenerationConfig();
                    cfg.setSilenceScale(1.0f);
                    float effectiveSpeed = Math.max(0.75f, Math.min(1.25f, ref.baseSpeed * speedMultiplier));
                    cfg.setSpeed(effectiveSpeed);
                    cfg.setReferenceAudio(clip.samples);
                    cfg.setReferenceSampleRate(clip.sampleRate);
                    cfg.setReferenceText(clip.text);
                    cfg.setNumSteps(tier.steps);

                    sampleRate = engine.sampleRate() > 0 ? engine.sampleRate() : TTS_SAMPLE_RATE;

                    engine.generateWithConfigAndCallback(SpokenNumberFormatter.expandNumbers(cleanText), cfg, chunk -> {
                        if (activeSpeechGen.get() != gen) {
                            return 0;
                        }
                        if (chunk != null && chunk.length > 0) {
                            if (firstChunkMs < 0) {
                                long generatedAt = SystemClock.elapsedRealtime();
                                firstChunkMs = generatedAt - startMs;
                                if (callback != null) callback.onFirstPcm(generatedAt);
                                long fc = firstChunkMs;
                                postStatus(callback, "艾莲正在说话（首块 " + String.format("%.1fs", fc / 1000.0) + "）");
                            }
                            totalSamples += chunk.length;
                            if (playAudio) {
                                float[] copy = chunk.clone();
                                int[] lipFrames = LipSyncAnalyzer.computeFrames(copy, sampleRate, LipSyncAnalyzer.DEFAULT_FPS);
                                playbackQueue.offer(new AudioChunk(gen, copy, sampleRate, lipFrames, false, callback));
                            }
                        }
                        return activeSpeechGen.get() == gen ? 1 : 0;
                    });
                } catch (Throwable t) {
                    failed = true;
                    Log.e(TAG, "TTS failed", t);
                    String msg = t.getMessage() != null ? t.getMessage() : t.getClass().getSimpleName();
                    mainHandler.post(() -> {
                        if (callback != null) {
                            callback.onError("TTS 失败：" + msg);
                        }
                    });
                }
            });
        }

        void finish() {
            if (!closed.compareAndSet(false, true)) {
                return;
            }
            ttsExecutor.execute(() -> {
                if (activeSpeechGen.get() != gen || failed) {
                    return;
                }
                long totalMs = SystemClock.elapsedRealtime() - startMs;
                float audioSec = (float) totalSamples / Math.max(1, sampleRate);
                long fc = firstChunkMs >= 0 ? firstChunkMs : totalMs;
                if (playAudio) {
                    playbackQueue.offer(new AudioChunk(gen, new float[0], sampleRate, new int[0], true, callback));
                }
                mainHandler.post(() -> {
                    if (activeSpeechGen.get() == gen && callback != null) {
                        callback.onComplete(fc, totalMs, audioSec);
                    }
                });
            });
        }

        void cancel() {
            closed.set(true);
            if (activeSpeechGen.get() == gen) {
                stopSpeaking();
            }
        }
    }

    void stopSpeaking() {
        activeSpeechGen.incrementAndGet();
        stopPlaybackInternal();
        PetOverlayService.stopDynamicLipSync();
    }

    private void stopPlaybackInternal() {
        playbackQueue.clear();
        AudioTrack track = activeTrack;
        activeTrack = null;
        if (track != null) {
            try {
                track.pause();
                track.flush();
                track.stop();
            } catch (IllegalStateException ignored) {
            } finally {
                try {
                    track.release();
                } catch (RuntimeException ignored) {
                }
            }
        }
    }

    private void ensurePlaybackThread() {
        if (!playbackThreadStarted.compareAndSet(false, true)) {
            return;
        }
        Thread t = new Thread(this::playbackLoop, "ellen-tts-playback");
        t.start();
    }

    private void playbackLoop() {
        AudioTrack track = null;
        int trackRate = 0;
        long trackGen = -1;
        long totalFramesWritten = 0;

        while (true) {
            AudioChunk chunk;
            try {
                chunk = playbackQueue.take();
            } catch (InterruptedException e) {
                break;
            }
            if (chunk.generation != activeSpeechGen.get()) {
                continue;
            }
            final SpeakCallback cb = chunk.callback;
            if (chunk.endOfStream) {
                long drainedAt = -1;
                boolean wroteTail = false;
                if (track != null && trackGen == chunk.generation) {
                    try {
                        // Pad 120 ms trailing silence so the audio HAL flushes the final phoneme cleanly.
                        short[] tailSilence = new short[Math.max(1, trackRate / 8)];
                        int written = track.write(tailSilence, 0, tailSilence.length);
                        wroteTail = written == tailSilence.length;
                        totalFramesWritten += Math.max(0, written);
                        // Wait for buffered audio to finish playing before releasing AudioTrack.
                        long deadline = SystemClock.elapsedRealtime() + 4_000L;
                        while (chunk.generation == activeSpeechGen.get()
                                && SystemClock.elapsedRealtime() < deadline) {
                            long head = track.getPlaybackHeadPosition() & 0xFFFFFFFFL;
                            if (head >= totalFramesWritten) {
                                drainedAt = SystemClock.elapsedRealtime();
                                break;
                            }
                            long remainingMs = ((totalFramesWritten - head) * 1000L) / Math.max(1, trackRate);
                            Thread.sleep(Math.max(15L, Math.min(50L, remainingMs)));
                        }
                        track.stop();
                    } catch (IllegalStateException | InterruptedException ignored) {
                    } finally {
                        try {
                            track.release();
                        } catch (RuntimeException ignored) {
                        }
                        track = null;
                        activeTrack = null;
                        totalFramesWritten = 0;
                    }
                }
                if (chunk.generation == activeSpeechGen.get()) {
                    PetOverlayService.stopDynamicLipSync();
                    if (cb != null) {
                        if (wroteTail && drainedAt >= 0) cb.onPlaybackDrained(drainedAt);
                        else cb.onPlaybackError("AudioTrack did not drain the response");
                    }
                }
                continue;
            }

            try {
                if (track == null || trackRate != chunk.sampleRate || trackGen != chunk.generation) {
                    if (track != null) {
                        try {
                            track.stop();
                        } catch (IllegalStateException ignored) {
                        }
                        track.release();
                    }
                    int minBuf = AudioTrack.getMinBufferSize(
                            chunk.sampleRate,
                            AudioFormat.CHANNEL_OUT_MONO,
                            AudioFormat.ENCODING_PCM_16BIT);
                    int bufBytes = Math.max(minBuf * 2, chunk.sampleRate / 4 * 2);
                    track = new AudioTrack.Builder()
                            .setAudioAttributes(new AudioAttributes.Builder()
                                    .setUsage(AudioAttributes.USAGE_MEDIA)
                                    .setContentType(AudioAttributes.CONTENT_TYPE_SPEECH)
                                    .build())
                            .setAudioFormat(new AudioFormat.Builder()
                                    .setSampleRate(chunk.sampleRate)
                                    .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                                    .setChannelMask(AudioFormat.CHANNEL_OUT_MONO)
                                    .build())
                            .setBufferSizeInBytes(bufBytes)
                            .setTransferMode(AudioTrack.MODE_STREAM)
                            .build();
                    track.play();
                    activeTrack = track;
                    trackRate = chunk.sampleRate;
                    trackGen = chunk.generation;
                    totalFramesWritten = 0;
                }

                // Trigger 30 Hz lip-sync right as this chunk starts playing
                final int[] frames = chunk.lipSyncFrames;
                mainHandler.post(() -> {
                    if (chunk.generation == activeSpeechGen.get()) {
                        PetOverlayService.startDynamicLipSync(frames);
                        if (cb != null) {
                            cb.onChunkPlaying(frames);
                        }
                    }
                });

                short[] pcm16 = new short[chunk.samples.length];
                for (int i = 0; i < chunk.samples.length; i++) {
                    float v = Math.max(-1f, Math.min(1f, chunk.samples[i]));
                    pcm16[i] = (short) Math.round(v * 32767f);
                }

                int offset = 0;
                while (offset < pcm16.length && chunk.generation == activeSpeechGen.get()) {
                    int step = Math.min(2048, pcm16.length - offset);
                    int written = track.write(pcm16, offset, step);
                    if (written <= 0) {
                        throw new IllegalStateException("AudioTrack write failed: " + written);
                    }
                    if (totalFramesWritten == 0 && cb != null) {
                        cb.onFirstAudioWritten(SystemClock.elapsedRealtime());
                    }
                    offset += written;
                    totalFramesWritten += written;
                }
            } catch (Throwable t) {
                Log.e(TAG, "AudioTrack playback error", t);
                if (cb != null && chunk.generation == activeSpeechGen.get()) {
                    cb.onPlaybackError("AudioTrack write failed: " + t.getMessage());
                }
            }
        }
    }

    private File prepareModels(String group) throws IOException {
        File root = modelRootDir();
        if (BuildConfig.DEBUG) return root;
        File target = new File(root, group);
        if (!target.isDirectory()) {
            File staging = new File(root, group + ".tmp");
            copyVoiceAssets("voice-models/" + group, staging);
            try {
                Files.move(staging.toPath(), target.toPath(), StandardCopyOption.ATOMIC_MOVE);
            } catch (AtomicMoveNotSupportedException fallback) {
                Files.move(staging.toPath(), target.toPath(), StandardCopyOption.REPLACE_EXISTING);
            }
        }
        return root;
    }

    private void copyVoiceAssets(String path, File directory) throws IOException {
        Files.createDirectories(directory.toPath());
        String[] files = appContext.getAssets().list(path);
        if (files == null || files.length == 0) throw new IOException("缺少内置语音资源：" + path);
        for (String name : files) {
            String child = path + "/" + name;
            File dest = new File(directory, name);
            if (name.equals("refs")) {
                copyVoiceAssets(child, dest);
            } else {
                try (InputStream in = appContext.getAssets().open(child)) {
                    Files.copy(in, dest.toPath(), StandardCopyOption.REPLACE_EXISTING);
                }
            }
        }
    }

    private OfflineRecognizer ensureRecognizer() throws IOException {
        if (recognizer != null) {
            return recognizer;
        }
        File root = prepareModels("stt");
        File model = new File(root, "stt/model.int8.onnx");
        File tokens = new File(root, "stt/tokens.txt");
        if (!model.isFile() || !tokens.isFile()) {
            throw new IOException("缺少 STT 模型文件：" + model.getAbsolutePath());
        }

        OfflineSenseVoiceModelConfig sv = new OfflineSenseVoiceModelConfig();
        sv.setModel(model.getAbsolutePath());
        sv.setLanguage("zh");
        sv.setUseInverseTextNormalization(true);

        OfflineModelConfig modelConfig = new OfflineModelConfig();
        modelConfig.setSenseVoice(sv);
        modelConfig.setTokens(tokens.getAbsolutePath());
        modelConfig.setNumThreads(NUM_THREADS);
        modelConfig.setProvider("cpu");
        modelConfig.setDebug(false);

        OfflineRecognizerConfig recConfig = new OfflineRecognizerConfig();
        recConfig.setFeatConfig(new FeatureConfig(VoiceRecorder.SAMPLE_RATE, 80, 0f));
        recConfig.setModelConfig(modelConfig);
        recConfig.setDecodingMethod("greedy_search");

        long t0 = SystemClock.elapsedRealtime();
        recognizer = new OfflineRecognizer(null, recConfig);
        Log.i(TAG, "SenseVoice recognizer loaded in " + (SystemClock.elapsedRealtime() - t0) + " ms");
        return recognizer;
    }

    private OfflineTts ensureTts() throws IOException {
        if (tts != null) {
            return tts;
        }
        File root = prepareModels("tts");
        File encoder = new File(root, "tts/encoder.int8.onnx");
        File decoder = new File(root, "tts/decoder.int8.onnx");
        File vocoder = new File(root, "tts/vocos_24khz.onnx");
        File lexicon = new File(root, "tts/lexicon.txt");
        File englishLexicon = new File(root, "tts/lexicon-en-us.txt");
        File tokens = new File(root, "tts/tokens.txt");
        if (!encoder.isFile() || !decoder.isFile() || !vocoder.isFile()
                || !lexicon.isFile() || !tokens.isFile()) {
            throw new IOException("缺少艾莲 TTS 模型文件：" + new File(root, "tts").getAbsolutePath());
        }

        OfflineTtsZipVoiceModelConfig zv = new OfflineTtsZipVoiceModelConfig();
        zv.setEncoder(encoder.getAbsolutePath());
        zv.setDecoder(decoder.getAbsolutePath());
        zv.setVocoder(vocoder.getAbsolutePath());
        // Load the model pack's lexicon last so it keeps any custom pronunciations.
        zv.setLexicon(englishLexicon.isFile()
                ? englishLexicon.getAbsolutePath() + "," + lexicon.getAbsolutePath()
                : lexicon.getAbsolutePath());
        zv.setTokens(tokens.getAbsolutePath());
        zv.setFeatScale(0.1f);
        zv.setTShift(0.5f);
        zv.setTargetRms(0.1f);
        zv.setGuidanceScale(1.0f);

        OfflineTtsModelConfig modelConfig = new OfflineTtsModelConfig();
        modelConfig.setZipvoice(zv);
        modelConfig.setNumThreads(NUM_THREADS);
        modelConfig.setProvider("cpu");
        modelConfig.setDebug(false);

        OfflineTtsConfig ttsConfig = new OfflineTtsConfig();
        ttsConfig.setModel(modelConfig);
        ttsConfig.setMaxNumSentences(-1);
        ttsConfig.setSilenceScale(1.0f);

        long t0 = SystemClock.elapsedRealtime();
        tts = new OfflineTts(null, ttsConfig);
        Log.i(TAG, "Ellen ZipVoice TTS loaded in " + (SystemClock.elapsedRealtime() - t0)
                + " ms, sr=" + tts.sampleRate());
        return tts;
    }

    private EmotionRef resolveEmotionRef(String emotion) throws Exception {
        if (emotionRefs.isEmpty()) {
            loadEmotionRefs();
        }
        EmotionRef ref = emotionRefs.get(emotion);
        if (ref == null) {
            ref = emotionRefs.get("calm");
        }
        if (ref == null && !emotionRefs.isEmpty()) {
            ref = emotionRefs.values().iterator().next();
        }
        if (ref == null) {
            throw new IOException("未找到艾莲参考音频 refs.json");
        }
        return ref;
    }

    private void loadEmotionRefs() throws Exception {
        File refsDir = new File(modelRootDir(), "tts/refs");
        File manifest = new File(refsDir, "refs.json");
        if (!manifest.isFile()) {
            throw new IOException("缺少参考音频配置：" + manifest.getAbsolutePath());
        }
        String jsonText;
        try (FileInputStream in = new FileInputStream(manifest)) {
            jsonText = new String(StreamUtils.readAllBytes(in), StandardCharsets.UTF_8);
        }
        JSONObject root = new JSONObject(jsonText);
        Iterator<String> keys = root.keys();
        while (keys.hasNext()) {
            String emo = keys.next();
            JSONObject entry = root.optJSONObject(emo);
            if (entry == null) {
                continue;
            }
            float baseSpeed = (float) entry.optDouble("speed", "serious".equalsIgnoreCase(emo) ? 0.90 : 0.95);
            RefClip shortClip = readRefClip(refsDir, entry.optJSONObject("short"),
                    entry.optString("file", emo + ".wav"), entry.optString("text", ""));
            RefClip fullClip = readRefClip(refsDir, entry.optJSONObject("full"), null, null);
            if (shortClip == null && fullClip == null) {
                continue;
            }
            emotionRefs.put(emo.toLowerCase(), new EmotionRef(baseSpeed, shortClip, fullClip));
        }
    }

    private static RefClip readRefClip(File refsDir, JSONObject obj, String fallbackFile, String fallbackText)
            throws IOException {
        String fileName = obj != null ? obj.optString("file", "") : (fallbackFile != null ? fallbackFile : "");
        String text = obj != null ? obj.optString("text", "") : (fallbackText != null ? fallbackText : "");
        if (fileName.isEmpty()) {
            return null;
        }
        File wavFile = new File(refsDir, fileName);
        if (!wavFile.isFile()) {
            return null;
        }
        LipSyncAnalyzer.WavAudio wav = LipSyncAnalyzer.readMonoWav(wavFile);
        return new RefClip(text, wav.sampleRate, wav.samples);
    }

    private Map<String, String> transcriptAliases() {
        if (transcriptAliases == null) {
            transcriptAliases = Collections.emptyMap();
            File file = new File(appContext.getFilesDir(), "stt-aliases.tsv");
            if (file.isFile()) {
                try (var reader = Files.newBufferedReader(file.toPath(), StandardCharsets.UTF_8)) {
                    transcriptAliases = TranscriptNormalizer.readAliases(reader);
                } catch (IOException error) {
                    Log.w(TAG, "Could not read " + file.getName(), error);
                }
            }
        }
        return transcriptAliases;
    }

    private void postStatus(SpeakCallback cb, String msg) {
        if (cb != null) {
            mainHandler.post(() -> cb.onStatus(msg));
        }
    }
}
