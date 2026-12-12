package io.github.zzzellen.desktop.pet;

import android.annotation.SuppressLint;
import android.media.AudioFormat;
import android.media.AudioRecord;
import android.media.MediaRecorder;
import android.os.SystemClock;

import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * 16 kHz mono PCM microphone recorder with lightweight adaptive-noise-floor VAD auto-stop.
 */
final class VoiceRecorder {
    static final int SAMPLE_RATE = 16000;
    private static final int FRAME_SAMPLES = SAMPLE_RATE / 50; // 20 ms
    private static final int MAX_DURATION_MS = 12_000;
    private static final int SILENCE_STOP_MS = 1_100;
    private static final int MIN_SPEECH_FRAMES = 6; // 120 ms

    interface Listener {
        default void onRecordingStarted(long timestampMs) {}
        default void onVoicedFrame(long timestampMs) {}
        void onLevel(float normalizedRms);
        void onFinished(float[] samples16k, boolean hasSpeech);
        void onError(String message);
    }

    private final AtomicBoolean recording = new AtomicBoolean(false);
    private Thread worker;

    boolean isRecording() {
        return recording.get();
    }

    @SuppressLint("MissingPermission")
    void start(boolean autoStopOnSilence, Listener listener) {
        if (!recording.compareAndSet(false, true)) {
            return;
        }
        worker = new Thread(() -> runCapture(autoStopOnSilence, listener), "ellen-mic-capture");
        worker.start();
    }

    void stop() {
        recording.set(false);
    }

    @SuppressLint("MissingPermission")
    private void runCapture(boolean autoStopOnSilence, Listener listener) {
        int minBuf = AudioRecord.getMinBufferSize(
                SAMPLE_RATE, AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_16BIT);
        int bufBytes = Math.max(minBuf, FRAME_SAMPLES * 2 * 10);
        AudioRecord record = null;
        try {
            record = new AudioRecord(
                    MediaRecorder.AudioSource.VOICE_RECOGNITION,
                    SAMPLE_RATE,
                    AudioFormat.CHANNEL_IN_MONO,
                    AudioFormat.ENCODING_PCM_16BIT,
                    bufBytes);
            if (record.getState() != AudioRecord.STATE_INITIALIZED) {
                recording.set(false);
                listener.onError("无法初始化麦克风录音");
                return;
            }
            record.startRecording();
            listener.onRecordingStarted(SystemClock.elapsedRealtime());

            List<short[]> chunks = new ArrayList<>();
            short[] frame = new short[FRAME_SAMPLES];
            double noiseFloor = 220.0;
            boolean speechDetected = false;
            int voicedFrames = 0;
            int silentFramesAfterSpeech = 0;
            int totalFrames = 0;
            int maxFrames = MAX_DURATION_MS / 20;
            int silenceStopFrames = SILENCE_STOP_MS / 20;

            while (recording.get() && totalFrames < maxFrames) {
                int read = record.read(frame, 0, frame.length);
                if (read <= 0) {
                    continue;
                }
                short[] copy = new short[read];
                System.arraycopy(frame, 0, copy, 0, read);
                chunks.add(copy);
                totalFrames++;

                double sumSq = 0.0;
                for (int i = 0; i < read; i++) {
                    double v = copy[i];
                    sumSq += v * v;
                }
                double rms = Math.sqrt(sumSq / read);
                float norm = (float) Math.min(1.0, rms / 6000.0);
                listener.onLevel(norm);

                double threshold = Math.max(420.0, noiseFloor * 2.4);
                if (rms > threshold) {
                    listener.onVoicedFrame(SystemClock.elapsedRealtime());
                    voicedFrames++;
                    silentFramesAfterSpeech = 0;
                    if (voicedFrames >= MIN_SPEECH_FRAMES) {
                        speechDetected = true;
                    }
                } else {
                    if (!speechDetected) {
                        noiseFloor = noiseFloor * 0.92 + rms * 0.08;
                        voicedFrames = Math.max(0, voicedFrames - 1);
                    } else {
                        silentFramesAfterSpeech++;
                        if (autoStopOnSilence && silentFramesAfterSpeech >= silenceStopFrames) {
                            break;
                        }
                    }
                }
            }

            recording.set(false);
            try {
                record.stop();
            } catch (IllegalStateException ignored) {
            }

            int totalSamples = 0;
            for (short[] c : chunks) {
                totalSamples += c.length;
            }
            float[] pcm = new float[totalSamples];
            int offset = 0;
            for (short[] c : chunks) {
                for (short s : c) {
                    pcm[offset++] = s / 32768.0f;
                }
            }
            listener.onFinished(pcm, speechDetected || totalSamples >= SAMPLE_RATE / 2);
        } catch (Throwable t) {
            recording.set(false);
            listener.onError("录音异常：" + t.getMessage());
        } finally {
            if (record != null) {
                try {
                    record.release();
                } catch (RuntimeException ignored) {
                }
            }
        }
    }
}
