package io.github.zzzellen.desktop.pet;

import android.content.Context;
import android.content.res.AssetFileDescriptor;
import android.content.res.AssetManager;
import android.media.AudioAttributes;
import android.media.MediaPlayer;
import android.os.SystemClock;
import android.util.Log;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.Random;
import java.util.function.Consumer;

final class PetVoicePlayer {
    private static final String TAG = "EllenVoice";
    private static final String MAPPING_ASSET = "pet/voices/mapping.json";
    private static final String VOICE_DIR = "pet/voices/";

    private static final class TriggerRule {
        final boolean enabled;
        final long cooldownMs;
        final double chance;
        final List<String> voices;
        long lastPlayedMs = Long.MIN_VALUE;
        String lastVoiceId;

        TriggerRule(boolean enabled, long cooldownMs, double chance, List<String> voices) {
            this.enabled = enabled;
            this.cooldownMs = cooldownMs;
            this.chance = chance;
            this.voices = voices;
        }
    }

    private final AssetManager assets;
    private final Consumer<String> onLipSyncStart;
    private final Runnable onLipSyncStop;
    private final Map<String, TriggerRule> rules = new HashMap<>();
    private final Random random = new Random();

    private boolean mappingEnabled = true;
    private boolean userEnabled = true;
    private long idleCooldownMs = 120_000L;
    private long lastIdlePlayedMs = Long.MIN_VALUE;
    private MediaPlayer player;

    PetVoicePlayer(Context context, Consumer<String> onLipSyncStart, Runnable onLipSyncStop) {
        this.assets = context.getAssets();
        this.onLipSyncStart = onLipSyncStart;
        this.onLipSyncStop = onLipSyncStop;
        loadMapping();
    }

    void setEnabled(boolean enabled) {
        userEnabled = enabled;
        if (!enabled) {
            stop();
        }
    }

    boolean isEnabled() {
        return userEnabled;
    }

    void react(String trigger) {
        if (!mappingEnabled || !userEnabled || trigger == null) {
            return;
        }
        TriggerRule rule = rules.get(trigger);
        if (rule == null || !rule.enabled || rule.voices.isEmpty()) {
            return;
        }

        boolean isIdle = trigger.startsWith("idle.");
        if (isIdle && isPlaying()) {
            return;
        }

        long now = SystemClock.elapsedRealtime();
        if (rule.lastPlayedMs != Long.MIN_VALUE && now - rule.lastPlayedMs < rule.cooldownMs) {
            return;
        }
        if (isIdle && lastIdlePlayedMs != Long.MIN_VALUE && now - lastIdlePlayedMs < idleCooldownMs) {
            return;
        }
        if (rule.chance < 1.0 && random.nextDouble() > rule.chance) {
            return;
        }

        String chosen = pickVoice(rule);
        if (chosen == null) {
            return;
        }
        if (playAsset(chosen)) {
            rule.lastPlayedMs = now;
            rule.lastVoiceId = chosen;
            if (isIdle) {
                lastIdlePlayedMs = now;
            }
        }
    }

    void stop() {
        MediaPlayer active = player;
        player = null;
        if (active != null) {
            try {
                active.stop();
            } catch (IllegalStateException ignored) {
            }
            active.release();
        }
        if (onLipSyncStop != null) {
            onLipSyncStop.run();
        }
    }

    private boolean isPlaying() {
        try {
            return player != null && player.isPlaying();
        } catch (IllegalStateException ignored) {
            return false;
        }
    }

    private String pickVoice(TriggerRule rule) {
        int count = rule.voices.size();
        if (count == 0) {
            return null;
        }
        if (count == 1) {
            return rule.voices.get(0);
        }
        int start = random.nextInt(count);
        String candidate = rule.voices.get(start);
        if (candidate.equals(rule.lastVoiceId)) {
            candidate = rule.voices.get((start + 1 + random.nextInt(count - 1)) % count);
        }
        return candidate;
    }

    private boolean playAsset(String voiceId) {
        stop();
        try (AssetFileDescriptor afd = assets.openFd(VOICE_DIR + voiceId + ".wav")) {
            MediaPlayer next = new MediaPlayer();
            next.setAudioAttributes(new AudioAttributes.Builder()
                    .setUsage(AudioAttributes.USAGE_MEDIA)
                    .setContentType(AudioAttributes.CONTENT_TYPE_SPEECH)
                    .build());
            next.setDataSource(afd.getFileDescriptor(), afd.getStartOffset(), afd.getLength());
            next.setOnCompletionListener(mp -> {
                if (player == mp) {
                    player = null;
                    if (onLipSyncStop != null) {
                        onLipSyncStop.run();
                    }
                }
                mp.release();
            });
            next.setOnErrorListener((mp, what, extra) -> {
                if (player == mp) {
                    player = null;
                    if (onLipSyncStop != null) {
                        onLipSyncStop.run();
                    }
                }
                mp.release();
                return true;
            });
            next.prepare();
            next.start();
            player = next;
            if (onLipSyncStart != null) {
                onLipSyncStart.accept(voiceId);
            }
            return true;
        } catch (IOException | RuntimeException error) {
            Log.w(TAG, "Cannot play voice " + voiceId, error);
            return false;
        }
    }

    private void loadMapping() {
        try (InputStream stream = assets.open(MAPPING_ASSET)) {
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            byte[] buffer = new byte[4096];
            int read;
            while ((read = stream.read(buffer)) != -1) {
                out.write(buffer, 0, read);
            }
            JSONObject root = new JSONObject(out.toString(StandardCharsets.UTF_8.name()));
            mappingEnabled = root.optBoolean("enabled", true);
            idleCooldownMs = Math.round(root.optDouble("idleCooldownSeconds", 120.0) * 1000.0);
            JSONArray triggers = root.optJSONArray("triggers");
            if (triggers == null) {
                return;
            }
            for (int i = 0; i < triggers.length(); i++) {
                JSONObject item = triggers.optJSONObject(i);
                if (item == null) {
                    continue;
                }
                String name = item.optString("trigger", "");
                if (name.isEmpty()) {
                    continue;
                }
                boolean enabled = item.optBoolean("enabled", true);
                long cooldownMs = Math.round(item.optDouble("cooldownSeconds", 1.0) * 1000.0);
                double chance = item.optDouble("chance", 1.0);
                List<String> voices = new ArrayList<>();
                JSONArray array = item.optJSONArray("voices");
                if (array != null) {
                    for (int j = 0; j < array.length(); j++) {
                        String id = array.optString(j, "");
                        if (!id.isEmpty()) {
                            voices.add(id);
                        }
                    }
                }
                rules.put(name, new TriggerRule(enabled, cooldownMs, chance, voices));
            }
        } catch (Exception error) {
            Log.w(TAG, "Cannot load voice mapping", error);
            mappingEnabled = false;
        }
    }
}
