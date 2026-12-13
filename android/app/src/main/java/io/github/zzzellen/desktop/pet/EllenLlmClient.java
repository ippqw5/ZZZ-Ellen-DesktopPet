package io.github.zzzellen.desktop.pet;

import android.os.SystemClock;
import android.util.Log;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.BufferedReader;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * Lightweight zero-dependency OpenAI-compatible SSE streaming chat completions client.
 */
final class EllenLlmClient {
    private static final String TAG = "EllenLlmClient";
    private static final int CONNECT_TIMEOUT_MS = 12_000;
    private static final int READ_TIMEOUT_MS = 45_000;

    static final class Message {
        final String role;
        final String content;
        final String imageDataUri;

        Message(String role, String content) {
            this(role, content, null);
        }

        Message(String role, String content, String imageDataUri) {
            this.role = role;
            this.content = content;
            this.imageDataUri = imageDataUri;
        }
    }

    interface StreamCallback {
        void onDelta(String accumulatedRaw);
        void onComplete(String fullRaw, long elapsedMs);
        void onError(String message);

        default void onOllamaMetrics(JSONObject finalChunk) {}
    }

    static final class ActiveCall {
        private final AtomicBoolean cancelled = new AtomicBoolean(false);
        private volatile HttpURLConnection connection;

        void attach(HttpURLConnection conn) {
            this.connection = conn;
            if (cancelled.get() && conn != null) {
                conn.disconnect();
            }
        }

        void cancel() {
            cancelled.set(true);
            HttpURLConnection conn = connection;
            if (conn != null) {
                try {
                    conn.disconnect();
                } catch (RuntimeException ignored) {
                }
            }
        }

        boolean isCancelled() {
            return cancelled.get();
        }
    }

    static final class OllamaModel {
        final String name;
        final String summary;

        OllamaModel(String name, String summary) {
            this.name = name;
            this.summary = summary;
        }
    }

    interface ModelsCallback {
        void onModels(List<OllamaModel> models);
        void onError(String message);
    }

    interface DeleteCallback {
        void onDeleted(String modelName);
        void onError(String message);
    }

    private EllenLlmClient() {}

    static void deleteOllamaModel(String baseUrl, String modelName, DeleteCallback callback) {
        HttpURLConnection conn = null;
        try {
            String origin = resolveOllamaOrigin(baseUrl);
            if (origin.isEmpty() || modelName == null || modelName.trim().isEmpty()) {
                callback.onError("模型名称无效");
                return;
            }
            String target = modelName.trim();
            URL url = new URL(origin + "/api/delete");
            conn = (HttpURLConnection) url.openConnection();
            conn.setRequestMethod("DELETE");
            conn.setConnectTimeout(6_000);
            conn.setReadTimeout(15_000);
            conn.setDoOutput(true);
            conn.setRequestProperty("Content-Type", "application/json; charset=utf-8");

            JSONObject body = new JSONObject();
            body.put("name", target);
            try (OutputStream out = conn.getOutputStream()) {
                out.write(body.toString().getBytes(StandardCharsets.UTF_8));
                out.flush();
            }

            int code = conn.getResponseCode();
            if (code < 200 || code >= 300) {
                callback.onError(extractApiError(readStreamSafe(conn.getErrorStream()), code));
                return;
            }
            callback.onDeleted(target);
        } catch (Throwable t) {
            Log.w(TAG, "Ollama /api/delete failed", t);
            String msg = t.getMessage() != null ? t.getMessage() : t.getClass().getSimpleName();
            callback.onError("删除模型失败：" + msg);
        } finally {
            if (conn != null) {
                conn.disconnect();
            }
        }
    }

    static void listOllamaModels(String baseUrl, ModelsCallback callback) {
        HttpURLConnection conn = null;
        try {
            String origin = resolveOllamaOrigin(baseUrl);
            if (origin.isEmpty()) {
                callback.onError("请先填写 Ollama 地址，例如 http://127.0.0.1:11434");
                return;
            }
            URL url = new URL(origin + "/api/tags");
            conn = (HttpURLConnection) url.openConnection();
            conn.setRequestMethod("GET");
            conn.setConnectTimeout(6_000);
            conn.setReadTimeout(8_000);
            int code = conn.getResponseCode();
            if (code < 200 || code >= 300) {
                callback.onError(extractApiError(readStreamSafe(conn.getErrorStream()), code));
                return;
            }
            String body = readStreamSafe(conn.getInputStream());
            JSONObject root = new JSONObject(body);
            JSONArray arr = root.optJSONArray("models");
            List<OllamaModel> out = new ArrayList<>();
            if (arr != null) {
                for (int i = 0; i < arr.length(); i++) {
                    JSONObject m = arr.optJSONObject(i);
                    if (m == null) continue;
                    String name = m.optString("name", "").trim();
                    if (name.isEmpty()) continue;
                    long sizeBytes = m.optLong("size", 0L);
                    JSONObject details = m.optJSONObject("details");
                    String param = details != null ? details.optString("parameter_size", "").trim() : "";
                    StringBuilder info = new StringBuilder(name);
                    if (!param.isEmpty() || sizeBytes > 0) {
                        info.append("（");
                        if (!param.isEmpty()) {
                            info.append(param);
                            if (sizeBytes > 0) info.append(" · ");
                        }
                        if (sizeBytes > 0) {
                            info.append(String.format(Locale.ROOT, "%.1f GB", sizeBytes / (1024.0 * 1024.0 * 1024.0)));
                        }
                        info.append("）");
                    }
                    out.add(new OllamaModel(name, info.toString()));
                }
            }
            callback.onModels(out);
        } catch (Throwable t) {
            Log.w(TAG, "Ollama /api/tags failed", t);
            String msg = t.getMessage() != null ? t.getMessage() : t.getClass().getSimpleName();
            callback.onError("无法连接 Ollama：" + msg);
        } finally {
            if (conn != null) {
                conn.disconnect();
            }
        }
    }

    static void streamChat(
            EllenLlmConfig config,
            List<Message> messages,
            ActiveCall handle,
            StreamCallback callback) {
        if (config.isOllamaNative()) {
            streamOllamaNativeChat(config, messages, handle, callback);
            return;
        }
        streamOpenAiChat(config, messages, handle, callback);
    }

    private static void streamOllamaNativeChat(
            EllenLlmConfig config,
            List<Message> messages,
            ActiveCall handle,
            StreamCallback callback) {
        long t0 = SystemClock.elapsedRealtime();
        HttpURLConnection conn = null;
        try {
            String endpoint = resolveOllamaOrigin(config.baseUrl) + "/api/chat";
            URL url = new URL(endpoint);
            conn = (HttpURLConnection) url.openConnection();
            if (handle != null) {
                handle.attach(conn);
            }
            conn.setRequestMethod("POST");
            conn.setConnectTimeout(CONNECT_TIMEOUT_MS);
            conn.setReadTimeout(90_000);
            conn.setDoOutput(true);
            conn.setRequestProperty("Content-Type", "application/json; charset=utf-8");
            if (!config.apiKey.isEmpty()) {
                conn.setRequestProperty("Authorization", "Bearer " + config.apiKey);
            }

            JSONArray msgArray = new JSONArray();
            for (Message m : messages) {
                JSONObject obj = new JSONObject();
                obj.put("role", m.role);
                obj.put("content", m.content);
                if (m.imageDataUri != null && !m.imageDataUri.isEmpty()) {
                    String rawB64 = m.imageDataUri;
                    int comma = rawB64.indexOf(',');
                    if (comma >= 0) {
                        rawB64 = rawB64.substring(comma + 1);
                    }
                    JSONArray imgs = new JSONArray();
                    imgs.put(rawB64);
                    obj.put("images", imgs);
                }
                msgArray.put(obj);
            }

            JSONObject options = new JSONObject();
            options.put("temperature", 0.75);
            options.put("num_predict", 160);
            if (config.baseUrl.contains("127.0.0.1") || config.baseUrl.contains("localhost")) {
                options.put("num_ctx", 2048);
            }

            JSONObject body = new JSONObject();
            body.put("model", config.model);
            body.put("messages", msgArray);
            body.put("stream", true);
            body.put("think", false);
            body.put("keep_alive", "15m");
            body.put("options", options);

            byte[] payload = body.toString().getBytes(StandardCharsets.UTF_8);
            try (OutputStream out = conn.getOutputStream()) {
                out.write(payload);
                out.flush();
            }

            int code = conn.getResponseCode();
            if (code < 200 || code >= 300) {
                String errText = readStreamSafe(conn.getErrorStream());
                String concise = extractApiError(errText, code);
                if (handle == null || !handle.isCancelled()) {
                    callback.onError(concise);
                }
                return;
            }

            StringBuilder accumulated = new StringBuilder();
            try (BufferedReader reader = new BufferedReader(
                    new InputStreamReader(conn.getInputStream(), StandardCharsets.UTF_8))) {
                String line;
                while ((line = reader.readLine()) != null) {
                    if (handle != null && handle.isCancelled()) {
                        return;
                    }
                    String trimmed = line.trim();
                    if (trimmed.isEmpty()) continue;
                    try {
                        JSONObject chunk = new JSONObject(trimmed);
                        String err = chunk.optString("error", "").trim();
                        if (!err.isEmpty()) {
                            callback.onError("Ollama 错误：" + err);
                            return;
                        }
                        JSONObject msg = chunk.optJSONObject("message");
                        if (msg != null && !msg.isNull("content")) {
                            String piece = msg.optString("content", "");
                            if (!piece.isEmpty()) {
                                accumulated.append(piece);
                                callback.onDelta(accumulated.toString());
                            }
                        }
                        if (chunk.optBoolean("done", false)) {
                            callback.onOllamaMetrics(chunk);
                            break;
                        }
                    } catch (Exception ignored) {
                    }
                }
            }

            if (handle != null && handle.isCancelled()) {
                return;
            }
            String result = accumulated.toString().trim();
            if (result.isEmpty()) {
                callback.onError("Ollama 返回了空内容");
                return;
            }
            callback.onComplete(result, SystemClock.elapsedRealtime() - t0);
        } catch (Throwable t) {
            if (handle != null && handle.isCancelled()) {
                return;
            }
            Log.w(TAG, "Ollama request failed", t);
            String msg = t.getMessage() != null ? t.getMessage() : t.getClass().getSimpleName();
            callback.onError("Ollama 请求失败：" + msg);
        } finally {
            if (conn != null) {
                conn.disconnect();
            }
        }
    }

    static String resolveOllamaOrigin(String baseUrl) {
        String clean = baseUrl == null ? "" : baseUrl.trim();
        while (clean.endsWith("/")) {
            clean = clean.substring(0, clean.length() - 1);
        }
        String low = clean.toLowerCase(Locale.ROOT);
        String[] suffixes = {"/v1/chat/completions", "/chat/completions", "/api/chat", "/api/tags", "/v1"};
        for (String s : suffixes) {
            if (low.endsWith(s)) {
                clean = clean.substring(0, clean.length() - s.length());
                break;
            }
        }
        while (clean.endsWith("/")) {
            clean = clean.substring(0, clean.length() - 1);
        }
        return clean;
    }

    private static void streamOpenAiChat(
            EllenLlmConfig config,
            List<Message> messages,
            ActiveCall handle,
            StreamCallback callback) {
        long t0 = SystemClock.elapsedRealtime();
        HttpURLConnection conn = null;
        try {
            String endpoint = resolveCompletionsEndpoint(config.baseUrl);
            URL url = new URL(endpoint);
            conn = (HttpURLConnection) url.openConnection();
            if (handle != null) {
                handle.attach(conn);
            }
            conn.setRequestMethod("POST");
            conn.setConnectTimeout(CONNECT_TIMEOUT_MS);
            conn.setReadTimeout(READ_TIMEOUT_MS);
            conn.setDoOutput(true);
            conn.setRequestProperty("Content-Type", "application/json; charset=utf-8");
            conn.setRequestProperty("Accept", "text/event-stream, application/json");
            if (!config.apiKey.isEmpty()) {
                conn.setRequestProperty("Authorization", "Bearer " + config.apiKey);
            }

            JSONArray msgArray = new JSONArray();
            for (Message m : messages) {
                JSONObject obj = new JSONObject();
                obj.put("role", m.role);
                if (m.imageDataUri != null && !m.imageDataUri.isEmpty()) {
                    JSONArray parts = new JSONArray();
                    JSONObject textPart = new JSONObject();
                    textPart.put("type", "text");
                    textPart.put("text", m.content);
                    parts.put(textPart);

                    JSONObject imgUrl = new JSONObject();
                    imgUrl.put("url", m.imageDataUri);
                    JSONObject imgPart = new JSONObject();
                    imgPart.put("type", "image_url");
                    imgPart.put("image_url", imgUrl);
                    parts.put(imgPart);

                    obj.put("content", parts);
                } else {
                    obj.put("content", m.content);
                }
                msgArray.put(obj);
            }
            String wireModel = resolveWireModelName(config);
            JSONObject body = new JSONObject();
            body.put("model", wireModel);
            body.put("messages", msgArray);
            body.put("stream", true);
            body.put("temperature", 0.75);
            boolean useWebSearch = config.isWebSearchEffective();
            if (useWebSearch) {
                JSONArray tools = new JSONArray();
                JSONObject searchTool = new JSONObject();
                searchTool.put("type", "deepseek_web_search");
                tools.put(searchTool);
                body.put("tools", tools);
                body.put("max_tokens", 2048);
            } else {
                body.put("max_tokens", wireModel.toLowerCase(Locale.ROOT).contains("pro") ? 1600 : 280);
            }

            byte[] payload = body.toString().getBytes(StandardCharsets.UTF_8);
            try (OutputStream out = conn.getOutputStream()) {
                out.write(payload);
                out.flush();
            }

            int code = conn.getResponseCode();
            if (code < 200 || code >= 300) {
                String errText = readStreamSafe(conn.getErrorStream());
                String concise = extractApiError(errText, code);
                if (handle == null || !handle.isCancelled()) {
                    callback.onError(concise);
                }
                return;
            }

            String contentType = conn.getContentType();
            boolean isEventStream = contentType != null && contentType.toLowerCase().contains("text/event-stream");
            StringBuilder accumulated = new StringBuilder();

            try (BufferedReader reader = new BufferedReader(
                    new InputStreamReader(conn.getInputStream(), StandardCharsets.UTF_8))) {
                if (isEventStream) {
                    String line;
                    while ((line = reader.readLine()) != null) {
                        if (handle != null && handle.isCancelled()) {
                            return;
                        }
                        String trimmed = line.trim();
                        if (trimmed.isEmpty() || trimmed.startsWith(":")) {
                            continue;
                        }
                        if (!trimmed.startsWith("data:")) {
                            continue;
                        }
                        String data = trimmed.substring(5).trim();
                        if ("[DONE]".equals(data)) {
                            break;
                        }
                        String delta = extractDeltaContent(data);
                        if (delta != null && !delta.isEmpty()) {
                            accumulated.append(delta);
                            callback.onDelta(accumulated.toString());
                        }
                    }
                } else {
                    StringBuilder rawAll = new StringBuilder();
                    String line;
                    while ((line = reader.readLine()) != null) {
                        if (handle != null && handle.isCancelled()) {
                            return;
                        }
                        rawAll.append(line).append('\n');
                    }
                    String text = rawAll.toString().trim();
                    // Some proxies omit text/event-stream header while still sending SSE lines.
                    if (text.startsWith("data:")) {
                        for (String l : text.split("\\r?\\n")) {
                            String t = l.trim();
                            if (!t.startsWith("data:")) continue;
                            String d = t.substring(5).trim();
                            if ("[DONE]".equals(d)) break;
                            String delta = extractDeltaContent(d);
                            if (delta != null && !delta.isEmpty()) {
                                accumulated.append(delta);
                            }
                        }
                    } else {
                        String full = extractFullContent(text);
                        if (full != null) {
                            accumulated.append(full);
                        }
                    }
                    if (accumulated.length() > 0) {
                        callback.onDelta(accumulated.toString());
                    }
                }
            }

            if (handle != null && handle.isCancelled()) {
                return;
            }
            String result = accumulated.toString().trim();
            if (result.isEmpty()) {
                callback.onError("模型返回了空内容");
                return;
            }
            callback.onComplete(result, SystemClock.elapsedRealtime() - t0);
        } catch (Throwable t) {
            if (handle != null && handle.isCancelled()) {
                return;
            }
            Log.w(TAG, "LLM request failed", t);
            String msg = t.getMessage() != null ? t.getMessage() : t.getClass().getSimpleName();
            callback.onError("LLM 请求失败：" + msg);
        } finally {
            if (conn != null) {
                conn.disconnect();
            }
        }
    }

    static String resolveWireModelName(EllenLlmConfig config) {
        if (config == null || config.model == null) return "";
        String m = config.model.trim();
        if (config.supportsDeepSeekWebSearch() && "deepseek-v4.1-flash".equalsIgnoreCase(m)) {
            return "deepseek-flash";
        }
        return m;
    }

    static String resolveCompletionsEndpoint(String baseUrl) {
        String clean = baseUrl == null ? "" : baseUrl.trim();
        while (clean.endsWith("/")) {
            clean = clean.substring(0, clean.length() - 1);
        }
        if (clean.endsWith("/chat/completions")) {
            return clean;
        }
        return clean + "/chat/completions";
    }

    private static String extractDeltaContent(String jsonLine) {
        try {
            JSONObject root = new JSONObject(jsonLine);
            JSONArray choices = root.optJSONArray("choices");
            if (choices == null || choices.length() == 0) {
                return null;
            }
            JSONObject c0 = choices.optJSONObject(0);
            if (c0 == null) return null;
            JSONObject delta = c0.optJSONObject("delta");
            if (delta != null && !delta.isNull("content")) {
                return delta.optString("content", "");
            }
            JSONObject msg = c0.optJSONObject("message");
            if (msg != null && !msg.isNull("content")) {
                return msg.optString("content", "");
            }
        } catch (Exception ignored) {
        }
        return null;
    }

    private static String extractFullContent(String jsonText) {
        try {
            JSONObject root = new JSONObject(jsonText);
            JSONArray choices = root.optJSONArray("choices");
            if (choices == null || choices.length() == 0) {
                return null;
            }
            JSONObject c0 = choices.optJSONObject(0);
            JSONObject msg = c0 != null ? c0.optJSONObject("message") : null;
            if (msg != null && !msg.isNull("content")) {
                return msg.optString("content", "");
            }
        } catch (Exception ignored) {
        }
        return null;
    }

    private static String extractApiError(String body, int httpCode) {
        if (body != null && !body.isEmpty()) {
            try {
                JSONObject root = new JSONObject(body);
                JSONObject err = root.optJSONObject("error");
                if (err != null) {
                    String m = err.optString("message", "").trim();
                    if (!m.isEmpty()) {
                        return "HTTP " + httpCode + "：" + m;
                    }
                }
                String m = root.optString("message", "").trim();
                if (!m.isEmpty()) {
                    return "HTTP " + httpCode + "：" + m;
                }
            } catch (Exception ignored) {
            }
            String flat = body.replaceAll("\\s+", " ").trim();
            if (flat.length() > 140) flat = flat.substring(0, 140) + "…";
            return "HTTP " + httpCode + "：" + flat;
        }
        return "HTTP " + httpCode + " 请求失败";
    }

    private static String readStreamSafe(InputStream in) {
        if (in == null) return "";
        try (InputStream s = in) {
            return new String(StreamUtils.readAllBytes(s), StandardCharsets.UTF_8);
        } catch (IOException ignored) {
            return "";
        }
    }
}
