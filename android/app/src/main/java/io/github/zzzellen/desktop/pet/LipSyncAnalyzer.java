package io.github.zzzellen.desktop.pet;

import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;

/**
 * Computes 30 Hz 5-vowel (aa/ih/ou/ee/oh) lip-sync envelopes from mono float PCM,
 * matching the desktop voice.cpp and renderer/build.mjs algorithm, and reads PCM WAVs.
 */
final class LipSyncAnalyzer {
    static final int DEFAULT_FPS = 30;

    static final class WavAudio {
        final int sampleRate;
        final float[] samples;

        WavAudio(int sampleRate, float[] samples) {
            this.sampleRate = sampleRate;
            this.samples = samples;
        }
    }

    private LipSyncAnalyzer() {}

    static int[] computeFrames(float[] mono, int sampleRate, int fps) {
        if (mono == null || mono.length == 0 || sampleRate <= 0 || fps <= 0) {
            return new int[0];
        }
        int radius = Math.max(1, sampleRate / 65);
        double aCoeff = 1.0 - Math.exp((-2.0 * Math.PI * 590.0) / sampleRate);
        double bCoeff = 1.0 - Math.exp((-2.0 * Math.PI * 1700.0) / sampleRate);
        double duration = (double) mono.length / sampleRate;
        int count = Math.max(1, (int) Math.ceil(duration * fps));
        int[] frames = new int[count * 5];

        for (int f = 0; f < count; f++) {
            int cursor = (int) Math.floor(((double) f / fps) * sampleRate);
            int begin = Math.max(0, cursor - radius);
            int end = Math.min(mono.length, cursor + radius);
            int out = f * 5;
            if (begin >= end) {
                continue;
            }
            double low = 0.0;
            double mid = 0.0;
            double energy = 0.0;
            double lowPower = 0.0;
            double middlePower = 0.0;
            double highPower = 0.0;
            for (int i = begin; i < end; i++) {
                double s = mono[i];
                low += aCoeff * (s - low);
                mid += bCoeff * (s - mid);
                energy += s * s;
                lowPower += low * low;
                double band = mid - low;
                middlePower += band * band;
                double hi = s - mid;
                highPower += hi * hi;
            }
            double rms = Math.sqrt(energy / (end - begin));
            double strength = Math.max(0.0, Math.min(1.0, (rms - 0.009) * 6.0));
            if (strength == 0.0) {
                continue;
            }
            double body = Math.sqrt(lowPower);
            double center = Math.sqrt(middlePower);
            double bright = Math.sqrt(highPower);
            double total = body + center + bright;
            if (total <= 0.0) {
                total = 1.0;
            }
            double opened = Math.max(0.0, Math.min(1.0, (center * 2.2) / total + strength * 0.38));
            double spread = Math.max(0.0, Math.min(1.0, ((bright + center * 0.6) * 1.8) / total));
            frames[out] = (int) Math.round(strength * opened * 0.82 * 255.0);
            frames[out + 1] = (int) Math.round(strength * (1.0 - opened) * spread * 255.0);
            frames[out + 2] = (int) Math.round(strength * (1.0 - opened) * (1.0 - spread) * 255.0);
            frames[out + 3] = (int) Math.round(strength * opened * spread * 0.18 * 255.0);
            frames[out + 4] = (int) Math.round(strength * opened * (1.0 - spread) * 0.18 * 255.0);
        }
        return frames;
    }

    static WavAudio readMonoWav(File file) throws IOException {
        byte[] bytes;
        try (FileInputStream in = new FileInputStream(file)) {
            bytes = StreamUtils.readAllBytes(in);
        }
        if (bytes.length < 44) {
            throw new IOException("WAV file too small: " + file);
        }
        ByteBuffer buf = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN);
        if (buf.getInt(0) != 0x46464952 || buf.getInt(8) != 0x45564157) {
            throw new IOException("Not a RIFF/WAVE file: " + file);
        }

        int channels = 1;
        int sampleRate = 24000;
        int bitsPerSample = 16;
        int formatTag = 1;
        int dataOffset = -1;
        int dataSize = 0;

        int pos = 12;
        while (pos + 8 <= bytes.length) {
            int chunkId = buf.getInt(pos);
            int chunkSize = buf.getInt(pos + 4);
            int payload = pos + 8;
            if (payload + chunkSize > bytes.length) {
                chunkSize = Math.max(0, bytes.length - payload);
            }
            if (chunkId == 0x20746d66 && chunkSize >= 16) { // "fmt "
                formatTag = buf.getShort(payload) & 0xFFFF;
                channels = buf.getShort(payload + 2) & 0xFFFF;
                sampleRate = buf.getInt(payload + 4);
                bitsPerSample = buf.getShort(payload + 14) & 0xFFFF;
                if (formatTag == 0xFFFE && chunkSize >= 40) {
                    formatTag = buf.getInt(payload + 24);
                }
            } else if (chunkId == 0x61746164) { // "data"
                dataOffset = payload;
                dataSize = chunkSize;
                break;
            }
            pos = payload + chunkSize + (chunkSize & 1);
        }

        if (dataOffset < 0 || dataSize <= 0 || channels <= 0) {
            throw new IOException("Missing PCM data chunk: " + file);
        }

        int bytesPerSample = bitsPerSample / 8;
        int frameCount = dataSize / (channels * bytesPerSample);
        float[] mono = new float[frameCount];
        for (int i = 0; i < frameCount; i++) {
            float sum = 0f;
            for (int ch = 0; ch < channels; ch++) {
                int off = dataOffset + (i * channels + ch) * bytesPerSample;
                float val;
                if (formatTag == 3 && bitsPerSample == 32) {
                    val = buf.getFloat(off);
                } else if (bitsPerSample == 16) {
                    val = buf.getShort(off) / 32768.0f;
                } else {
                    throw new IOException("Unsupported WAV format: tag=" + formatTag + " bits=" + bitsPerSample);
                }
                if (!Float.isFinite(val)) {
                    val = 0f;
                }
                sum += Math.max(-1f, Math.min(1f, val));
            }
            mono[i] = sum / channels;
        }
        return new WavAudio(sampleRate, mono);
    }
}
