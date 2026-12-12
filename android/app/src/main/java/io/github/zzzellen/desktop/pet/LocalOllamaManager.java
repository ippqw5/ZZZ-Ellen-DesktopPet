package io.github.zzzellen.desktop.pet;

import android.content.Context;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.system.ErrnoException;
import android.system.Os;
import android.util.Log;

import org.json.JSONObject;

import java.io.BufferedReader;
import java.io.File;
import java.io.IOException;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.CopyOnWriteArrayList;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * Manages an embedded arm64 Ollama server lifecycle directly inside the Ellen Android app:
 * - Auto-starts on demand when using http://127.0.0.1:11434 (no Termux / adb required).
 * - Downloads models directly inside the app via POST /api/pull with live progress.
 * - Immediately unloads models and stops ollama + llama-server when Ellen closes or switches
 *   to a cloud LLM preset, freeing 100% of RAM.
 */
final class LocalOllamaManager {
    private static final String TAG = "EllenLocalOllama";
    static final String LOCAL_ORIGIN = "http://127.0.0.1:11434";
    private static final String OLLAMA_BIN_NAME = "libollama_bin.so";
    private static final String LLAMA_SERVER_LIB_NAME = "libollama_llama_server.so";

    interface StatusCallback {
        void onResult(boolean running, String message);
    }

    static final class PullState {
        final boolean pulling;
        final String modelName;
        final String statusText;
        final int progressPct;
        final boolean paused;
        final boolean completed;
        final boolean failed;

        PullState(boolean pulling, String modelName, String statusText, int progressPct,
                boolean paused, boolean completed, boolean failed) {
            this.pulling = pulling;
            this.modelName = modelName;
            this.statusText = statusText;
            this.progressPct = progressPct;
            this.paused = paused;
            this.completed = completed;
            this.failed = failed;
        }
    }

    interface PullListener {
        void onPullStateChanged(PullState state);
    }

    private static LocalOllamaManager instance;

    static synchronized LocalOllamaManager get(Context context) {
        if (instance == null) {
            instance = new LocalOllamaManager(context.getApplicationContext());
        }
        return instance;
    }

    private final Context appContext;
    private final Handler mainHandler = new Handler(Looper.getMainLooper());
    private final ExecutorService lifecycleExecutor = Executors.newSingleThreadExecutor(r -> new Thread(r, "ellen-ollama-ctl"));
    private final ExecutorService pullExecutor = Executors.newSingleThreadExecutor(r -> new Thread(r, "ellen-ollama-pull"));
    private final CopyOnWriteArrayList<PullListener> pullListeners = new CopyOnWriteArrayList<>();
    private final Object processLock = new Object();

    private Process process;
    private volatile boolean mainActivityAlive;
    private volatile String lastLoadedModel = "";
    private volatile HttpURLConnection activePullConn;
    private final AtomicBoolean pullCancelled = new AtomicBoolean(false);
    private volatile PullState pullState = new PullState(false, "", "", 0, false, false, false);

    private LocalOllamaManager(Context appContext) {
        this.appContext = appContext;
    }

    boolean isBundled() {
        String libDir = appContext.getApplicationInfo().nativeLibraryDir;
        if (libDir == null || libDir.isEmpty()) {
            return false;
        }
        return new File(libDir, OLLAMA_BIN_NAME).isFile();
    }

    static boolean isManagedLocalUrl(String url) {
        if (url == null) return false;
        String origin = EllenLlmClient.resolveOllamaOrigin(url).toLowerCase(Locale.ROOT);
        return "http://127.0.0.1:11434".equals(origin) || "http://localhost:11434".equals(origin);
    }

    boolean isManagedProcessAlive() {
        synchronized (processLock) {
            return process != null && process.isAlive();
        }
    }

    boolean isPulling() {
        return pullState.pulling;
    }

    PullState getPullState() {
        return pullState;
    }

    void addPullListener(PullListener listener) {
        if (listener == null) return;
        pullListeners.addIfAbsent(listener);
        listener.onPullStateChanged(pullState);
    }

    void removePullListener(PullListener listener) {
        pullListeners.remove(listener);
    }

    void noteActiveModel(String model) {
        if (model != null && !model.trim().isEmpty()) {
            this.lastLoadedModel = model.trim();
        }
    }

    void onMainActivityActive(boolean alive) {
        this.mainActivityAlive = alive;
        if (!alive && !PetOverlayService.isShowing() && !isPulling()) {
            stopAsync(null);
        }
    }

    void onOverlayDestroyed() {
        if (!mainActivityAlive && !isPulling()) {
            stopAsync(null);
        }
    }

    /**
     * Ensures the embedded local Ollama server is running and responsive on 127.0.0.1:11434.
     * Safe to call from any background thread.
     */
    boolean ensureRunning() throws IOException {
        if (isHttpReachable()) {
            return true;
        }
        if (!isBundled()) {
            return false;
        }
        synchronized (processLock) {
            if (isHttpReachable()) {
                return true;
            }
            if (process != null && !process.isAlive()) {
                process = null;
            }
            if (process == null) {
                startProcessLocked();
            }
        }

        long deadline = SystemClock.elapsedRealtime() + 8_000L;
        while (SystemClock.elapsedRealtime() < deadline) {
            if (isHttpReachable()) {
                return true;
            }
            if (!isManagedProcessAlive()) {
                throw new IOException("内置 Ollama 启动失败并提前退出");
            }
            try {
                Thread.sleep(150);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
                throw new IOException("等待内置 Ollama 启动被中断");
            }
        }
        throw new IOException("内置 Ollama 启动超时（127.0.0.1:11434 无响应）");
    }

    void startAsync(StatusCallback callback) {
        lifecycleExecutor.execute(() -> {
            try {
                boolean ok = ensureRunning();
                String msg = ok
                        ? "本机内置 Ollama 已启动（127.0.0.1:11434）"
                        : "当前安装包未内置 Ollama 二进制，可连接局域网或外部 Ollama";
                postStatus(callback, ok, msg);
            } catch (Throwable t) {
                String msg = t.getMessage() != null ? t.getMessage() : t.getClass().getSimpleName();
                postStatus(callback, false, msg);
            }
        });
    }

    void stopAsync(StatusCallback callback) {
        cancelPull();
        lifecycleExecutor.execute(() -> {
            stopBlocking();
            postStatus(callback, false, "已停止内置 Ollama 并释放全部模型内存");
        });
    }

    void stopBlocking() {
        Process toStop;
        synchronized (processLock) {
            toStop = process;
        }
        if (toStop == null) {
            return;
        }
        // Ask Ollama to immediately evict the active model from RAM before stopping the daemon.
        String model = lastLoadedModel;
        if (model != null && !model.isEmpty()) {
            unloadModelBestEffort(model);
        }
        synchronized (processLock) {
            if (process == toStop) {
                process = null;
            }
        }
        try {
            toStop.destroy();
            if (!toStop.waitFor(700, TimeUnit.MILLISECONDS)) {
                toStop.destroyForcibly();
                toStop.waitFor(500, TimeUnit.MILLISECONDS);
            }
            Log.i(TAG, "Stopped embedded Ollama server cleanly");
        } catch (Throwable t) {
            Log.w(TAG, "Error stopping embedded Ollama", t);
            try {
                toStop.destroyForcibly();
            } catch (Throwable ignored) {
            }
        }
    }

    void pausePull() {
        if (!pullState.pulling) {
            return;
        }
        pullCancelled.set(true);
        HttpURLConnection conn = activePullConn;
        activePullConn = null;
        if (conn != null) {
            try {
                conn.disconnect();
            } catch (RuntimeException ignored) {
            }
        }
        String model = pullState.modelName;
        int pct = pullState.progressPct;
        emitPullState(new PullState(
                false, model, "已暂停（" + pct + "%，可随时继续下载）", pct, true, false, false));
    }

    void cancelPull() {
        if (pullState.pulling) {
            pausePull();
        }
    }

    void startOrResumePull(String modelName) {
        if (modelName == null || modelName.trim().isEmpty()) {
            return;
        }
        final String target = modelName.trim();
        if (pullState.pulling) {
            if (target.equals(pullState.modelName)) {
                return;
            }
            pausePull();
        }
        pullCancelled.set(false);
        emitPullState(new PullState(true, target, "正在准备下载…", 0, false, false, false));
        pullExecutor.execute(() -> {
            HttpURLConnection conn = null;
            int lastPct = 0;
            try {
                emitPullState(new PullState(true, target, "正在拉起内置 Ollama…", 0, false, false, false));
                if (!ensureRunning()) {
                    emitPullState(new PullState(false, target, "未找到本机 Ollama 运行时", 0, false, false, true));
                    return;
                }
                emitPullState(new PullState(true, target, "连接模型仓库中…", 0, false, false, false));
                URL url = new URL(LOCAL_ORIGIN + "/api/pull");
                conn = (HttpURLConnection) url.openConnection();
                activePullConn = conn;
                conn.setRequestMethod("POST");
                conn.setConnectTimeout(15_000);
                conn.setReadTimeout(120_000);
                conn.setDoOutput(true);
                conn.setRequestProperty("Content-Type", "application/json; charset=utf-8");

                JSONObject body = new JSONObject();
                body.put("name", target);
                body.put("stream", true);
                try (OutputStream out = conn.getOutputStream()) {
                    out.write(body.toString().getBytes(StandardCharsets.UTF_8));
                    out.flush();
                }

                int code = conn.getResponseCode();
                if (code < 200 || code >= 300) {
                    emitPullState(new PullState(false, target, "下载失败（HTTP " + code + "）", lastPct, false, false, true));
                    return;
                }

                long lastUiUpdate = 0L;
                try (BufferedReader reader = new BufferedReader(
                        new InputStreamReader(conn.getInputStream(), StandardCharsets.UTF_8))) {
                    String line;
                    while ((line = reader.readLine()) != null) {
                        if (pullCancelled.get()) {
                            return;
                        }
                        String trimmed = line.trim();
                        if (trimmed.isEmpty()) continue;
                        try {
                            JSONObject obj = new JSONObject(trimmed);
                            String err = obj.optString("error", "").trim();
                            if (!err.isEmpty()) {
                                emitPullState(new PullState(false, target, "下载失败：" + err, lastPct, false, false, true));
                                return;
                            }
                            String st = obj.optString("status", "").trim();
                            long completed = obj.optLong("completed", 0L);
                            long total = obj.optLong("total", 0L);
                            long now = SystemClock.elapsedRealtime();
                            if (total > 0 && (now - lastUiUpdate >= 250L || completed >= total)) {
                                lastUiUpdate = now;
                                int pct = (int) Math.min(100L, (completed * 100L) / total);
                                lastPct = pct;
                                String msg = String.format(Locale.ROOT,
                                        "下载中 %d%%（%.0f / %.0f MB）",
                                        pct,
                                        completed / (1024.0 * 1024.0),
                                        total / (1024.0 * 1024.0));
                                emitPullState(new PullState(true, target, msg, pct, false, false, false));
                            } else if (!st.isEmpty() && now - lastUiUpdate >= 300L) {
                                lastUiUpdate = now;
                                String zhSt = "verifying sha256 digest".equals(st) ? "校验完整性…"
                                        : ("writing manifest".equals(st) ? "写入模型清单…"
                                        : ("pulling manifest".equals(st) ? "获取模型信息…" : st));
                                emitPullState(new PullState(true, target, zhSt, lastPct, false, false, false));
                            }
                        } catch (Exception ignored) {
                        }
                    }
                }
                if (!pullCancelled.get()) {
                    emitPullState(new PullState(false, target, "下载完成", 100, false, true, false));
                }
            } catch (Throwable t) {
                if (pullCancelled.get()) {
                    return;
                }
                Log.w(TAG, "Ollama pull failed", t);
                String msg = t.getMessage() != null ? t.getMessage() : t.getClass().getSimpleName();
                emitPullState(new PullState(false, target, "下载中断：" + msg, lastPct, true, false, true));
            } finally {
                activePullConn = null;
                if (conn != null) {
                    conn.disconnect();
                }
            }
        });
    }

    private void emitPullState(PullState next) {
        this.pullState = next;
        mainHandler.post(() -> {
            for (PullListener l : pullListeners) {
                l.onPullStateChanged(next);
            }
        });
    }

    private void startProcessLocked() throws IOException {
        String nativeLibDir = appContext.getApplicationInfo().nativeLibraryDir;
        File ollamaBin = new File(nativeLibDir, OLLAMA_BIN_NAME);
        if (!ollamaBin.isFile()) {
            throw new IOException("缺少内置 Ollama 可执行文件");
        }

        File homeDir = new File(appContext.getFilesDir(), "ollama");
        File runtimeDir = prepareRuntimeSymlinks(new File(nativeLibDir), homeDir);
        File modelsDir = new File(homeDir, "models");
        File tmpDir = new File(appContext.getCacheDir(), "ollama-tmp");
        homeDir.mkdirs();
        modelsDir.mkdirs();
        tmpDir.mkdirs();

        ProcessBuilder pb = new ProcessBuilder(ollamaBin.getAbsolutePath(), "serve");
        pb.directory(homeDir);
        pb.redirectErrorStream(true);
        Map<String, String> env = pb.environment();
        env.put("HOME", homeDir.getAbsolutePath());
        env.put("TMPDIR", tmpDir.getAbsolutePath());
        env.put("OLLAMA_MODELS", modelsDir.getAbsolutePath());
        env.put("OLLAMA_HOST", "127.0.0.1:11434");
        env.put("LD_LIBRARY_PATH", nativeLibDir + ":" + runtimeDir.getAbsolutePath());
        env.put("OLLAMA_KEEP_ALIVE", "5m");
        env.put("OLLAMA_MAX_LOADED_MODELS", "1");

        Log.i(TAG, "Starting embedded Ollama from " + ollamaBin.getAbsolutePath()
                + ", models=" + modelsDir.getAbsolutePath());
        Process started = pb.start();
        process = started;

        Thread logDrainer = new Thread(() -> {
            try (BufferedReader reader = new BufferedReader(
                    new InputStreamReader(started.getInputStream(), StandardCharsets.UTF_8))) {
                String line;
                while ((line = reader.readLine()) != null) {
                    if (line.contains("Listening on") || line.contains("error") || line.contains("ERROR")
                            || line.contains("llama-server started")) {
                        Log.i(TAG, line);
                    }
                }
            } catch (IOException ignored) {
            }
        }, "ellen-ollama-log");
        logDrainer.setDaemon(true);
        logDrainer.start();
    }

    /**
     * Symlinks libollama_llama_server.so -> build/lib/ollama/llama-server and ggml/llama shared
     * libs inside the Ollama working directory so Ollama discovers its runner while SELinux
     * validates the APK nativeLibraryDir target inode cleanly (works on Android 10-17 W^X).
     */
    private File prepareRuntimeSymlinks(File nativeLibDir, File homeDir) throws IOException {
        File runtimeDir = new File(homeDir, "build/lib/ollama");
        runtimeDir.mkdirs();

        File llamaServerTarget = new File(nativeLibDir, LLAMA_SERVER_LIB_NAME);
        if (llamaServerTarget.isFile()) {
            ensureSymlink(llamaServerTarget, new File(runtimeDir, "llama-server"));
        }

        File[] libs = nativeLibDir.listFiles();
        if (libs != null) {
            for (File f : libs) {
                String name = f.getName();
                if (name.startsWith("libggml")
                        || name.startsWith("libllama")
                        || name.equals("libmtmd.so")
                        || name.equals("libc++_shared.so")
                        || name.equals("libandroid-spawn.so")) {
                    ensureSymlink(f, new File(runtimeDir, name));
                }
            }
        }
        return runtimeDir;
    }

    private static void ensureSymlink(File target, File link) throws IOException {
        try {
            if (link.exists() || isSymlink(link)) {
                String existing = Os.readlink(link.getAbsolutePath());
                if (target.getAbsolutePath().equals(existing)) {
                    return;
                }
                link.delete();
            }
        } catch (ErrnoException ignored) {
            link.delete();
        }
        try {
            Os.symlink(target.getAbsolutePath(), link.getAbsolutePath());
        } catch (ErrnoException e) {
            throw new IOException("创建 Ollama 运行时链接失败：" + link.getName() + " (" + e.getMessage() + ")", e);
        }
    }

    private static boolean isSymlink(File file) {
        try {
            Os.lstat(file.getAbsolutePath());
            return true;
        } catch (ErrnoException e) {
            return false;
        }
    }

    private static boolean isHttpReachable() {
        HttpURLConnection conn = null;
        try {
            URL url = new URL(LOCAL_ORIGIN + "/api/tags");
            conn = (HttpURLConnection) url.openConnection();
            conn.setRequestMethod("GET");
            conn.setConnectTimeout(600);
            conn.setReadTimeout(800);
            int code = conn.getResponseCode();
            return code >= 200 && code < 300;
        } catch (IOException e) {
            return false;
        } finally {
            if (conn != null) {
                conn.disconnect();
            }
        }
    }

    private static void unloadModelBestEffort(String model) {
        HttpURLConnection conn = null;
        try {
            URL url = new URL(LOCAL_ORIGIN + "/api/chat");
            conn = (HttpURLConnection) url.openConnection();
            conn.setRequestMethod("POST");
            conn.setConnectTimeout(600);
            conn.setReadTimeout(1_000);
            conn.setDoOutput(true);
            conn.setRequestProperty("Content-Type", "application/json; charset=utf-8");
            JSONObject body = new JSONObject();
            body.put("model", model);
            body.put("keep_alive", 0);
            try (OutputStream out = conn.getOutputStream()) {
                out.write(body.toString().getBytes(StandardCharsets.UTF_8));
                out.flush();
            }
            conn.getResponseCode();
        } catch (Throwable ignored) {
        } finally {
            if (conn != null) {
                conn.disconnect();
            }
        }
    }

    private void postStatus(StatusCallback cb, boolean running, String msg) {
        if (cb != null) {
            mainHandler.post(() -> cb.onResult(running, msg));
        }
    }
}
