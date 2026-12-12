package io.github.zzzellen.desktop.pet;

import android.content.Context;
import android.content.res.AssetFileDescriptor;
import android.media.AudioAttributes;
import android.media.MediaPlayer;
import android.os.SystemClock;

import org.json.JSONObject;

import java.util.Arrays;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.TimeoutException;

/** Times one voice turn with a fixed acoustic input and the app's streaming speech path. */
final class VoiceChatBenchmark {
    static final String FIXTURE = "pet/voices/rest_request.wav";
    static final String SYSTEM_PROMPT = "你是艾莲桌宠。用简短的中文口语回应用户，只说一句，最多二十字，不加列表或动作。";

    private final Context context;
    private final OfflineVoiceEngine voice;

    VoiceChatBenchmark(Context context, OfflineVoiceEngine voice) {
        this.context = context;
        this.voice = voice;
    }

    JSONObject measure(EllenLlmConfig config) throws Exception {
        MicSample mic = capture();
        CompletableFuture<String> transcript = new CompletableFuture<>();
        long sttStart = now();
        voice.transcribeAsync(mic.samples, new OfflineVoiceEngine.TranscribeCallback() {
            @Override
            public void onResult(String text, long elapsedMs) {
                if (text.isEmpty()) onError("Acoustic fixture produced an empty transcript");
                else transcript.complete(text);
            }

            @Override
            public void onError(String error) {
                transcript.completeExceptionally(new IllegalStateException(error));
            }
        });
        String text = transcript.get(30, TimeUnit.SECONDS);
        long sttMs = now() - sttStart;
        String spokenWords = text.replaceAll("[\\p{P}\\s]+", "");
        if (!spokenWords.equals("我能顺便休息下吗") && !spokenWords.equals("我能顺便休息一下吗")) {
            throw new IllegalStateException("The microphone transcript did not match the benchmark fixture");
        }
        ReplySample reply = new ReplySample();
        EllenLlmClient.streamChat(config, Arrays.asList(new EllenLlmClient.Message("system", SYSTEM_PROMPT),
                new EllenLlmClient.Message("user", text)), null, reply);
        if (reply.error != null) {
            if (reply.speech != null) reply.speech.cancel();
            String message = config.apiKey.isEmpty() ? reply.error : reply.error.replace(config.apiKey, "[redacted]");
            throw new IllegalStateException(message);
        }
        if (reply.speech == null || reply.firstTextAt < 0) {
            throw new IllegalStateException("Model did not produce a speakable reply");
        }
        long[] synthesis = reply.synthesized.get(75, TimeUnit.SECONDS);
        long drainedAt = reply.drained.get(40, TimeUnit.SECONDS);
        if (reply.firstPcmAt < 0 || reply.firstWriteAt < 0 || synthesis[2] <= 0) {
            throw new IllegalStateException("No audio was played");
        }

        JSONObject result = new JSONObject().put("transcript", text).put("reply", reply.text)
                .put("capture_attempts", mic.attempt)
                .put("capture_ms", mic.finishedAt - mic.startedAt).put("vad_ms", mic.finishedAt - mic.lastVoiceAt)
                .put("stt_ms", sttMs).put("llm_first_text_ms", reply.firstTextAt - reply.startedAt)
                .put("llm_ms", reply.llmMs).put("llm_to_tts_ms", reply.ttsStart - reply.startedAt)
                .put("tts_first_pcm_ms", synthesis[0]).put("tts_ms", synthesis[1])
                .put("audio_seconds", synthesis[2] / 1000.0).put("pcm_to_audio_track_ms", reply.firstWriteAt - reply.firstPcmAt)
                .put("speech_end_to_audio_ms", reply.firstWriteAt - mic.lastVoiceAt)
                .put("speech_end_to_drain_ms", drainedAt - mic.lastVoiceAt)
                .put("capture_to_drain_ms", drainedAt - mic.startedAt);
        if (reply.ollama != null) {
            result.put("ollama_load_ms", reply.ollama.getLong("load_duration") / 1_000_000.0);
        }
        return result;
    }

    private MicSample capture() throws Exception {
        try {
            return captureOnce(1);
        } catch (IllegalStateException | TimeoutException missedFixture) {
            // This was only the acoustic fixture. Neither attempt has reached the LLM.
            SystemClock.sleep(350);
            return captureOnce(2);
        }
    }

    private MicSample captureOnce(int attempt) throws Exception {
        MicSample sample = new MicSample();
        sample.attempt = attempt;
        VoiceRecorder recorder = new VoiceRecorder();
        MediaPlayer player = new MediaPlayer();
        try {
            player.setAudioAttributes(new AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_MEDIA)
                    .setContentType(AudioAttributes.CONTENT_TYPE_SPEECH).build());
            try (AssetFileDescriptor file = context.getAssets().openFd(FIXTURE)) {
                player.setDataSource(file.getFileDescriptor(), file.getStartOffset(), file.getLength());
            }
            player.prepare();
            recorder.start(true, sample);
            sample.started.get(5, TimeUnit.SECONDS);
            SystemClock.sleep(350); // Establish a short noise-floor baseline before playing the sample.
            player.start();
            sample.finished.get(player.getDuration() + 2500L, TimeUnit.MILLISECONDS);
            if (sample.lastVoiceAt < 0 || sample.finishedAt - sample.lastVoiceAt < 900 || player.isPlaying()) {
                throw new IllegalStateException("Microphone did not capture the full fixture and the VAD silence tail"
                        + " (recorded " + (sample.finishedAt - sample.startedAt) + " ms, last voice at "
                        + (sample.lastVoiceAt < 0 ? "none" : (sample.lastVoiceAt - sample.startedAt) + " ms") + ")");
            }
            return sample;
        } finally {
            recorder.stop();
            player.release();
        }
    }

    private static long now() {
        return SystemClock.elapsedRealtime();
    }

    private static final class MicSample implements VoiceRecorder.Listener {
        final CompletableFuture<Void> started = new CompletableFuture<>();
        final CompletableFuture<Void> finished = new CompletableFuture<>();
        int attempt;
        long startedAt;
        long lastVoiceAt = -1;
        long finishedAt;
        float[] samples;

        @Override public void onRecordingStarted(long timestampMs) {
            startedAt = timestampMs;
            started.complete(null);
        }
        @Override public void onVoicedFrame(long timestampMs) { lastVoiceAt = timestampMs; }
        @Override public void onLevel(float normalizedRms) {}
        @Override public void onFinished(float[] samples16k, boolean hasSpeech) {
            samples = samples16k;
            finishedAt = now();
            if (hasSpeech) finished.complete(null);
            else onError("No speech detected by the microphone");
        }
        @Override public void onError(String message) {
            IllegalStateException error = new IllegalStateException(message);
            started.completeExceptionally(error);
            finished.completeExceptionally(error);
        }
    }

    private final class ReplySample implements EllenLlmClient.StreamCallback, OfflineVoiceEngine.SpeakCallback {
        final long startedAt = now();
        final EllenReplyParser.SpeechFormatter formatter = new EllenReplyParser.SpeechFormatter(260);
        final CompletableFuture<long[]> synthesized = new CompletableFuture<>();
        final CompletableFuture<Long> drained = new CompletableFuture<>();
        OfflineVoiceEngine.StreamSession speech;
        String text;
        volatile String error;
        JSONObject ollama;
        long firstTextAt = -1;
        long ttsStart;
        long llmMs;
        volatile long firstPcmAt = -1;
        volatile long firstWriteAt = -1;

        private void queue(String raw, boolean finished) {
            EllenReplyParser.SpeechFormatter.FeedResult formatted = formatter.feed(raw, finished);
            text = formatted.visibleText;
            if (firstTextAt < 0 && !text.isEmpty()) firstTextAt = now();
            for (EllenReplyParser.SpokenChunk chunk : formatted.chunks) {
                if (speech == null) {
                    ttsStart = now();
                    speech = voice.beginStreamSpeech(this, OfflineVoiceEngine.QualityTier.BALANCED, true);
                }
                speech.enqueueSentence(chunk.text, chunk.emotion);
            }
        }

        @Override public void onDelta(String raw) { queue(raw, false); }
        @Override public void onComplete(String raw, long elapsedMs) {
            llmMs = elapsedMs;
            queue(raw, true);
            if (speech != null) speech.finish();
        }
        @Override public void onOllamaMetrics(JSONObject finalChunk) { ollama = finalChunk; }
        @Override public void onStatus(String status) {}
        @Override public void onChunkPlaying(int[] lipSyncFrames) {}
        @Override public void onFirstPcm(long timestampMs) { firstPcmAt = timestampMs; }
        @Override public void onFirstAudioWritten(long timestampMs) { firstWriteAt = timestampMs; }
        @Override public void onPlaybackDrained(long timestampMs) { drained.complete(timestampMs); }
        @Override public void onPlaybackError(String message) {
            drained.completeExceptionally(new IllegalStateException(message));
        }
        @Override public void onComplete(long firstChunkMs, long totalMs, float audioSeconds) {
            synthesized.complete(new long[]{firstChunkMs, totalMs, Math.round(audioSeconds * 1000)});
        }
        @Override public void onError(String message) {
            error = message;
            synthesized.completeExceptionally(new IllegalStateException(message));
        }
    }
}
