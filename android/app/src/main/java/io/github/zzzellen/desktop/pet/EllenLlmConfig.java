package io.github.zzzellen.desktop.pet;

import android.content.Context;
import android.content.SharedPreferences;

import java.util.Locale;

/**
 * Persisted LLM provider configuration for Android Ellen companion chat.
 * Supports OpenAI-compatible endpoints AND native Ollama (/api/chat + /api/tags),
 * preserving per-preset URL/model/API key so switching presets never loses keys.
 */
final class EllenLlmConfig {
    private static final String PREFS = "ellen_llm";
    private static final String KEY_ENABLED = "enabled";
    private static final String KEY_PRESET = "preset";
    private static final String KEY_BASE_URL = "base_url";
    private static final String KEY_MODEL = "model";
    private static final String KEY_API_KEY = "api_key";
    private static final String KEY_CALL_NAME = "call_name";
    private static final String KEY_AUTO_SPEAK = "auto_speak";
    private static final String KEY_WEB_SEARCH = "web_search";
    private static final String KEY_ALLOW_SCREEN_CAPTURE = "allow_screen_capture";

    enum Preset {
        DEEPSEEK("deepseek", "DeepSeek", "https://api.deepseek.com/v1", "deepseek-v4.1-flash", false),
        OLLAMA("ollama", "Ollama 本地", "http://127.0.0.1:11434", "qwen2.5:1.5b", true),
        SILICONFLOW("siliconflow", "硅基流动", "https://api.siliconflow.cn/v1", "Qwen/Qwen2.5-7B-Instruct", false),
        ZHIPU("zhipu", "智谱", "https://open.bigmodel.cn/api/paas/v4", "glm-4-flash", false),
        QWEN("qwen", "通义千问", "https://dashscope.aliyuncs.com/compatible-mode/v1", "qwen-plus", false),
        CUSTOM("custom", "自定义", "http://192.168.1.100:11434/v1", "qwen2.5:7b", false);

        final String id;
        final String labelZh;
        final String defaultBaseUrl;
        final String defaultModel;
        final boolean isOllama;

        Preset(String id, String labelZh, String defaultBaseUrl, String defaultModel, boolean isOllama) {
            this.id = id;
            this.labelZh = labelZh;
            this.defaultBaseUrl = defaultBaseUrl;
            this.defaultModel = defaultModel;
            this.isOllama = isOllama;
        }

        static Preset fromId(String id) {
            if (id != null) {
                for (Preset p : values()) {
                    if (p.id.equalsIgnoreCase(id)) {
                        return p;
                    }
                }
            }
            return DEEPSEEK;
        }
    }

    static final class PresetValues {
        final String baseUrl;
        final String model;
        final String apiKey;

        PresetValues(String baseUrl, String model, String apiKey) {
            this.baseUrl = baseUrl;
            this.model = model;
            this.apiKey = apiKey;
        }
    }

    final boolean enabled;
    final String presetId;
    final String baseUrl;
    final String model;
    final String apiKey;
    final String userCallName;
    final boolean autoSpeak;
    final boolean webSearch;

    EllenLlmConfig(
            boolean enabled,
            String presetId,
            String baseUrl,
            String model,
            String apiKey,
            String userCallName,
            boolean autoSpeak) {
        this(enabled, presetId, baseUrl, model, apiKey, userCallName, autoSpeak, true);
    }

    EllenLlmConfig(
            boolean enabled,
            String presetId,
            String baseUrl,
            String model,
            String apiKey,
            String userCallName,
            boolean autoSpeak,
            boolean webSearch) {
        this.enabled = enabled;
        this.presetId = presetId;
        this.baseUrl = baseUrl == null ? "" : baseUrl.trim();
        this.model = model == null ? "" : model.trim();
        this.apiKey = apiKey == null ? "" : apiKey.trim();
        this.userCallName = (userCallName == null || userCallName.trim().isEmpty()) ? "绳匠" : userCallName.trim();
        this.autoSpeak = autoSpeak;
        this.webSearch = webSearch;
    }

    boolean supportsDeepSeekWebSearch() {
        return Preset.DEEPSEEK.id.equalsIgnoreCase(presetId)
                || baseUrl.toLowerCase(Locale.ROOT).contains("api.deepseek.com");
    }

    boolean isWebSearchEffective() {
        return webSearch && supportsDeepSeekWebSearch();
    }

    boolean isOllamaNative() {
        if (Preset.OLLAMA.id.equalsIgnoreCase(presetId)) {
            return true;
        }
        String low = baseUrl.toLowerCase(Locale.ROOT);
        return (low.contains(":11434") && !low.endsWith("/v1") && !low.contains("/chat/completions"))
                || low.endsWith("/api/chat");
    }

    boolean isReady() {
        if (!enabled || baseUrl.isEmpty() || model.isEmpty()) {
            return false;
        }
        return isOllamaNative() || !apiKey.isEmpty() || isLocalEndpoint(baseUrl);
    }

    String shortBadgeLabel() {
        if (!enabled) {
            return "本地规则";
        }
        if (!isReady()) {
            return "未配置 API";
        }
        if (isOllamaNative()) {
            String shortModel = model.length() > 14 ? model.substring(0, 14) + "…" : model;
            return "Ollama · " + shortModel;
        }
        Preset p = Preset.fromId(presetId);
        if (p == Preset.DEEPSEEK) {
            String lowModel = model.toLowerCase(Locale.ROOT);
            String modelLabel = lowModel.contains("pro")
                    ? "V4 Pro"
                    : (lowModel.contains("flash") ? "V4.1 Flash" : "DeepSeek");
            return isWebSearchEffective() ? (modelLabel + " · 联网") : modelLabel;
        }
        if (p != Preset.CUSTOM) {
            return p.labelZh;
        }
        return model.length() > 14 ? model.substring(0, 14) + "…" : model;
    }

    static boolean isLocalEndpoint(String url) {
        if (url == null) return false;
        String low = url.trim().toLowerCase(Locale.ROOT);
        return low.startsWith("http://127.")
                || low.startsWith("http://localhost")
                || low.startsWith("http://10.")
                || low.startsWith("http://192.168.")
                || low.startsWith("http://172.")
                || low.startsWith("http://100.");
    }

    static PresetValues loadPresetValues(Context context, Preset preset) {
        SharedPreferences prefs = context.getApplicationContext()
                .getSharedPreferences(PREFS, Context.MODE_PRIVATE);
        String activePreset = prefs.getString(KEY_PRESET, Preset.DEEPSEEK.id);
        String prefix = "p_" + preset.id + "_";
        String defUrl = preset.id.equalsIgnoreCase(activePreset)
                ? prefs.getString(KEY_BASE_URL, preset.defaultBaseUrl)
                : preset.defaultBaseUrl;
        String defModel = preset.id.equalsIgnoreCase(activePreset)
                ? prefs.getString(KEY_MODEL, preset.defaultModel)
                : preset.defaultModel;
        String defKey = preset.id.equalsIgnoreCase(activePreset)
                ? prefs.getString(KEY_API_KEY, "")
                : "";
        return new PresetValues(
                prefs.getString(prefix + "url", defUrl),
                prefs.getString(prefix + "model", defModel),
                prefs.getString(prefix + "key", defKey));
    }

    static boolean isScreenCaptureAllowed(Context context) {
        return context.getApplicationContext()
                .getSharedPreferences(PREFS, Context.MODE_PRIVATE)
                .getBoolean(KEY_ALLOW_SCREEN_CAPTURE, true);
    }

    static void setScreenCaptureAllowed(Context context, boolean allowed) {
        context.getApplicationContext()
                .getSharedPreferences(PREFS, Context.MODE_PRIVATE)
                .edit()
                .putBoolean(KEY_ALLOW_SCREEN_CAPTURE, allowed)
                .apply();
    }

    static EllenLlmConfig load(Context context) {
        SharedPreferences prefs = context.getApplicationContext()
                .getSharedPreferences(PREFS, Context.MODE_PRIVATE);
        Preset def = Preset.DEEPSEEK;
        return new EllenLlmConfig(
                prefs.getBoolean(KEY_ENABLED, true),
                prefs.getString(KEY_PRESET, def.id),
                prefs.getString(KEY_BASE_URL, def.defaultBaseUrl),
                prefs.getString(KEY_MODEL, def.defaultModel),
                prefs.getString(KEY_API_KEY, ""),
                prefs.getString(KEY_CALL_NAME, "绳匠"),
                prefs.getBoolean(KEY_AUTO_SPEAK, true),
                prefs.getBoolean(KEY_WEB_SEARCH, true));
    }

    void save(Context context) {
        String prefix = "p_" + Preset.fromId(presetId).id + "_";
        context.getApplicationContext()
                .getSharedPreferences(PREFS, Context.MODE_PRIVATE)
                .edit()
                .putBoolean(KEY_ENABLED, enabled)
                .putString(KEY_PRESET, presetId)
                .putString(KEY_BASE_URL, baseUrl)
                .putString(KEY_MODEL, model)
                .putString(KEY_API_KEY, apiKey)
                .putString(KEY_CALL_NAME, userCallName)
                .putBoolean(KEY_AUTO_SPEAK, autoSpeak)
                .putBoolean(KEY_WEB_SEARCH, webSearch)
                .putString(prefix + "url", baseUrl)
                .putString(prefix + "model", model)
                .putString(prefix + "key", apiKey)
                .apply();
    }
}
