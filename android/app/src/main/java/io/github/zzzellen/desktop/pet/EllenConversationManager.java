package io.github.zzzellen.desktop.pet;

import android.content.Context;
import android.graphics.Bitmap;
import android.os.Handler;
import android.os.Looper;

import java.util.ArrayList;
import java.util.Collections;
import java.util.HashSet;
import java.util.List;
import java.util.Set;
import java.util.concurrent.CopyOnWriteArrayList;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.atomic.AtomicLong;

/**
 * Coordinates Ellen's multi-turn conversation state, persona/lorebook/memory injection,
 * streaming LLM output, reply tag execution ([emotion], [act:...], [mem:...]),
 * and incremental streaming offline ZipVoice synthesis.
 */
final class EllenConversationManager {
    private static final int MAX_HISTORY_MESSAGES = 12;

    static final class ChatEntry {
        final long id;
        final boolean isUser;
        String text;
        String emotion;
        String meta;
        final Bitmap imageThumb;
        final String imageInfo;

        ChatEntry(long id, boolean isUser, String text, String emotion, String meta) {
            this(id, isUser, text, emotion, meta, null, null);
        }

        ChatEntry(long id, boolean isUser, String text, String emotion, String meta,
                Bitmap imageThumb, String imageInfo) {
            this.id = id;
            this.isUser = isUser;
            this.text = text;
            this.emotion = emotion;
            this.meta = meta;
            this.imageThumb = imageThumb;
            this.imageInfo = imageInfo;
        }
    }

    static final class DebugSnapshot {
        final String modelLabel;
        final String userInput;
        final String rawOutput;
        final String parsedEmotion;
        final List<String> matchedLore;
        final List<String> actions;
        final List<String> savedMemories;
        final long llmMs;

        DebugSnapshot(
                String modelLabel,
                String userInput,
                String rawOutput,
                String parsedEmotion,
                List<String> matchedLore,
                List<String> actions,
                List<String> savedMemories,
                long llmMs) {
            this.modelLabel = modelLabel;
            this.userInput = userInput;
            this.rawOutput = rawOutput;
            this.parsedEmotion = parsedEmotion;
            this.matchedLore = matchedLore;
            this.actions = actions;
            this.savedMemories = savedMemories;
            this.llmMs = llmMs;
        }
    }

    interface Listener {
        void onMessagesChanged(List<ChatEntry> messages);
        void onStateChanged(boolean busy, String statusText, String currentEmotion);
    }

    private static EllenConversationManager instance;

    static synchronized EllenConversationManager get(Context context) {
        if (instance == null) {
            instance = new EllenConversationManager(context.getApplicationContext());
        }
        return instance;
    }

    private final Context appContext;
    private final Handler mainHandler = new Handler(Looper.getMainLooper());
    private final ExecutorService llmExecutor = Executors.newSingleThreadExecutor(r -> new Thread(r, "ellen-llm"));
    private final CopyOnWriteArrayList<Listener> listeners = new CopyOnWriteArrayList<>();
    private final List<ChatEntry> entries = new ArrayList<>();
    private final List<EllenLlmClient.Message> llmHistory = new ArrayList<>();
    private final AtomicLong idSeq = new AtomicLong(1);
    private final AtomicLong activeTurnGen = new AtomicLong(0);

    private volatile EllenLlmClient.ActiveCall activeCall;
    private volatile boolean busy;
    private volatile String statusText = "";
    private volatile String currentEmotion = "lazy";
    private volatile DebugSnapshot lastDebug;

    private EllenConversationManager(Context appContext) {
        this.appContext = appContext;
        entries.add(new ChatEntry(
                idSeq.getAndIncrement(),
                false,
                "嗯，我在。有什么事直接说就行，不忙的话我就先在旁边歇会儿。",
                "lazy",
                "艾莲"));
    }

    void addListener(Listener listener) {
        if (listener == null) return;
        listeners.addIfAbsent(listener);
        listener.onMessagesChanged(snapshotEntries());
        listener.onStateChanged(busy, statusText, currentEmotion);
    }

    void removeListener(Listener listener) {
        listeners.remove(listener);
    }

    synchronized List<ChatEntry> snapshotEntries() {
        List<ChatEntry> copy = new ArrayList<>(entries.size());
        for (ChatEntry e : entries) {
            copy.add(new ChatEntry(e.id, e.isUser, e.text, e.emotion, e.meta, e.imageThumb, e.imageInfo));
        }
        return copy;
    }

    DebugSnapshot getLastDebug() {
        return lastDebug;
    }

    boolean isBusy() {
        return busy;
    }

    String getCurrentEmotion() {
        return currentEmotion;
    }

    void clearHistory() {
        cancelActive();
        synchronized (this) {
            llmHistory.clear();
            entries.clear();
            entries.add(new ChatEntry(
                    idSeq.getAndIncrement(),
                    false,
                    "好了，翻篇了。接下来想聊什么？",
                    "calm",
                    "艾莲"));
        }
        currentEmotion = "calm";
        notifyMessages();
        notifyState(false, "已开启新对话", currentEmotion);
    }

    void cancelActive() {
        cancelActiveWithStatus("已停止");
    }

    void cancelActiveSilently() {
        cancelActiveWithStatus(null);
    }

    private void cancelActiveWithStatus(String nextStatus) {
        activeTurnGen.incrementAndGet();
        EllenLlmClient.ActiveCall call = activeCall;
        activeCall = null;
        if (call != null) {
            call.cancel();
        }
        OfflineVoiceEngine.get(appContext).stopSpeaking();
        if (nextStatus != null) {
            notifyState(false, nextStatus, currentEmotion);
        } else {
            this.busy = false;
            mainHandler.post(() -> {
                for (Listener l : listeners) {
                    l.onStateChanged(false, statusText, currentEmotion);
                }
            });
        }
    }

    void sendUserMessage(String rawInput, String userMeta, boolean allowSpeak) {
        sendUserMessage(rawInput, userMeta, allowSpeak, null);
    }

    void sendScreenImage(
            String rawInput,
            String userMeta,
            boolean allowSpeak,
            EllenImageUtils.CompressedImage screenshot) {
        if (screenshot == null) {
            return;
        }
        String text = (rawInput == null || rawInput.trim().isEmpty())
                ? "帮我看看当前屏幕内容。"
                : rawInput.trim();
        dispatchUserMessage(text, userMeta, allowSpeak, screenshot, true);
    }

    void sendUserMessage(
            String rawInput,
            String userMeta,
            boolean allowSpeak,
            EllenImageUtils.CompressedImage image) {
        String text = rawInput == null ? "" : rawInput.trim();
        if (text.isEmpty() && image == null) {
            return;
        }
        if (text.isEmpty()) {
            text = "帮我看看这张图。";
        }
        final String finalUserText = text;

        // Auto-capture current screen when user explicitly asks Ellen to look at the screen.
        if (image == null && EllenReplyParser.wantsScreenCapture(finalUserText)) {
            if (!EllenScreenService.isSupported()) {
                long turnGen = activeTurnGen.incrementAndGet();
                synchronized (this) {
                    entries.add(new ChatEntry(idSeq.getAndIncrement(), true, finalUserText, "",
                            userMeta != null ? userMeta : ""));
                }
                notifyMessages();
                appendAssistantAndSpeak("当前系统版本低于 Android 11，没法用无障碍截屏看画面哦。", "calm",
                        "截屏不可用", allowSpeak, turnGen, null);
                return;
            }
            if (!EllenLlmConfig.isScreenCaptureAllowed(appContext)) {
                long turnGen = activeTurnGen.incrementAndGet();
                synchronized (this) {
                    entries.add(new ChatEntry(idSeq.getAndIncrement(), true, finalUserText, "",
                            userMeta != null ? userMeta : ""));
                }
                notifyMessages();
                appendAssistantAndSpeak("看屏幕开关现在是关着的，去「设置 → 语音看屏幕」里打开我就能帮你看了。", "lazy",
                        "未开启看屏", allowSpeak, turnGen, null);
                return;
            }
            if (!EllenScreenService.isConnected()) {
                long turnGen = activeTurnGen.incrementAndGet();
                synchronized (this) {
                    entries.add(new ChatEntry(idSeq.getAndIncrement(), true, finalUserText, "",
                            userMeta != null ? userMeta : ""));
                }
                notifyMessages();
                appendAssistantAndSpeak("系统无障碍里的「艾莲·乔（看屏幕截屏）」还没开呢，去「设置 → 语音看屏幕」开一次就行。", "lazy",
                        "待授权无障碍", allowSpeak, turnGen, null);
                return;
            }

            long capGen = activeTurnGen.incrementAndGet();
            PetOverlayService.hideFloatingBubbleNow();
            PetOverlayService.setActionDockVisibleNow(false);
            notifyState(true, "艾莲正在截屏看画面…", currentEmotion);
            mainHandler.postDelayed(() -> {
                if (activeTurnGen.get() != capGen) {
                    PetOverlayService.setActionDockVisibleNow(true);
                    return;
                }
                EllenScreenService.captureScreenAsync(new EllenScreenService.CaptureCallback() {
                    @Override
                    public void onCaptured(EllenImageUtils.CompressedImage shot) {
                        PetOverlayService.setActionDockVisibleNow(true);
                        if (activeTurnGen.get() != capGen) {
                            return;
                        }
                        String meta = (userMeta == null || userMeta.isEmpty()) ? "自动截屏" : (userMeta + " · 截屏");
                        dispatchUserMessage(finalUserText, meta, allowSpeak, shot, true);
                    }

                    @Override
                    public void onError(String message) {
                        PetOverlayService.setActionDockVisibleNow(true);
                        if (activeTurnGen.get() != capGen) {
                            return;
                        }
                        synchronized (EllenConversationManager.this) {
                            entries.add(new ChatEntry(idSeq.getAndIncrement(), true, finalUserText, "",
                                    userMeta != null ? userMeta : ""));
                        }
                        notifyMessages();
                        appendAssistantAndSpeak("刚才没截到屏：" + message, "tsundere",
                                "截屏失败", allowSpeak, capGen, null);
                    }
                });
            }, 120L);
            return;
        }

        dispatchUserMessage(finalUserText, userMeta, allowSpeak, image, false);
    }

    private void dispatchUserMessage(
            String finalUserText,
            String userMeta,
            boolean allowSpeak,
            EllenImageUtils.CompressedImage image,
            boolean isScreenCapture) {
        long turnGen = activeTurnGen.incrementAndGet();
        EllenLlmClient.ActiveCall prev = activeCall;
        if (prev != null) {
            prev.cancel();
        }
        OfflineVoiceEngine voiceEngine = OfflineVoiceEngine.get(appContext);
        voiceEngine.stopSpeaking();

        String displayMeta = userMeta != null ? userMeta : "";
        if (image != null) {
            displayMeta = displayMeta.isEmpty() ? ("图片 · " + image.summary()) : (displayMeta + " · " + image.summary());
        }
        synchronized (this) {
            entries.add(new ChatEntry(
                    idSeq.getAndIncrement(),
                    true,
                    finalUserText,
                    "",
                    displayMeta,
                    image != null ? image.preview : null,
                    image != null ? image.summary() : null));
        }
        notifyMessages();

        // Instant local voice command shortcut (only when no image is attached)
        if (image == null) {
            EllenReplyParser.PetAction fastCmd = EllenReplyParser.matchFastVoiceCommand(finalUserText);
            if (fastCmd != null && "motion".equals(fastCmd.type)) {
                PetOverlayService.applyMotion(fastCmd.value);
                String ack = fastCommandAck(fastCmd.value);
                appendAssistantAndSpeak(ack, "calm", "快捷指令", allowSpeak, turnGen,
                        new DebugSnapshot("快捷指令", finalUserText, "[calm] " + ack + " [act: motion=" + fastCmd.value + "]",
                                "calm", Collections.emptyList(), Collections.singletonList("motion=" + fastCmd.value),
                                Collections.emptyList(), 0));
                return;
            }
        }

        EllenLlmConfig config = EllenLlmConfig.load(appContext);
        boolean shouldSpeak = allowSpeak && config.autoSpeak
                && voiceEngine.inspectModels().ttsReady && voiceEngine.inspectModels().refsReady;

        if (!config.isReady()) {
            PrototypeReplyRouter.Reply fallback = image != null
                    ? new PrototypeReplyRouter.Reply("画面截到了，不过现在还没配好 LLM 接口，去设置里填上 API Key 我就能看图了。", "lazy")
                    : PrototypeReplyRouter.route(finalUserText, false, currentEmotion);
            String badge = config.enabled ? "离线回退（未配置 LLM）" : "离线规则";
            appendAssistantAndSpeak(fallback.text, fallback.emotion, badge, shouldSpeak, turnGen,
                    new DebugSnapshot(badge, finalUserText, "[" + fallback.emotion + "] " + fallback.text,
                            fallback.emotion, Collections.emptyList(), Collections.emptyList(),
                            Collections.emptyList(), 0));
            return;
        }

        final ChatEntry assistantEntry;
        synchronized (this) {
            assistantEntry = new ChatEntry(idSeq.getAndIncrement(), false, "…", currentEmotion, config.shortBadgeLabel());
            entries.add(assistantEntry);
        }
        notifyMessages();
        notifyState(true, isScreenCapture ? "艾莲看屏幕中…" : (image != null ? "艾莲看图中…" : "艾莲思考中…"), currentEmotion);

        boolean compactForPhoneOllama = config.isOllamaNative()
                && (config.baseUrl.contains("127.0.0.1") || config.baseUrl.contains("localhost"));
        EllenPromptBuilder.BuiltTurn built = EllenPromptBuilder.build(
                appContext, finalUserText, config.userCallName, PetOverlayService.currentMotion(),
                compactForPhoneOllama, config.isWebSearchEffective());

        List<EllenLlmClient.Message> requestMessages = new ArrayList<>();
        requestMessages.add(new EllenLlmClient.Message("system", built.systemPrompt));
        synchronized (this) {
            int start = Math.max(0, llmHistory.size() - MAX_HISTORY_MESSAGES);
            for (int i = start; i < llmHistory.size(); i++) {
                requestMessages.add(llmHistory.get(i));
            }
        }
        String imageHint = isScreenCapture
                ? "\n[已自动截取用户当前的手机屏幕画面作为附带图片，请直接结合屏幕内容用艾莲自然简短的口语回复]"
                : "\n[用户附带了一张图片，请直接结合图片内容用艾莲自然简短的口语回复]";
        String promptWithImageHint = image != null
                ? built.enrichedUserPrompt + imageHint
                : built.enrichedUserPrompt;
        requestMessages.add(new EllenLlmClient.Message(
                "user",
                promptWithImageHint,
                image != null ? image.dataUri : null));

        EllenLlmClient.ActiveCall call = new EllenLlmClient.ActiveCall();
        activeCall = call;

        final OfflineVoiceEngine.StreamSession ttsSession = shouldSpeak
                ? voiceEngine.beginStreamSpeech(new OfflineVoiceEngine.SpeakCallback() {
                    @Override
                    public void onStatus(String status) {
                        if (activeTurnGen.get() == turnGen) {
                            notifyState(true, status, currentEmotion);
                        }
                    }

                    @Override
                    public void onChunkPlaying(int[] lipSyncFrames) {}

                    @Override
                    public void onComplete(long firstChunkMs, long totalMs, float audioSeconds) {
                        if (activeTurnGen.get() == turnGen) {
                            String tier = voiceEngine.getQualityTier().labelZh;
                            notifyState(false, String.format("朗读完成 [%s · 首块 %.1fs]", tier, firstChunkMs / 1000.0),
                                    currentEmotion);
                        }
                    }

                    @Override
                    public void onError(String error) {
                        if (activeTurnGen.get() == turnGen) {
                            notifyState(false, error, currentEmotion);
                        }
                    }
                })
                : null;

        final EllenReplyParser.SpeechFormatter formatter = new EllenReplyParser.SpeechFormatter(260);
        final Set<String> emittedActions = new HashSet<>();

        llmExecutor.execute(() -> {
            if (config.isOllamaNative() && LocalOllamaManager.isManagedLocalUrl(config.baseUrl)) {
                try {
                    LocalOllamaManager ollama = LocalOllamaManager.get(appContext);
                    if (ollama.isBundled() && !ollama.isManagedProcessAlive()) {
                        notifyState(true, "正在拉起内置 Ollama…", currentEmotion);
                    }
                    ollama.ensureRunning();
                    ollama.noteActiveModel(config.model);
                } catch (Exception e) {
                    if (activeTurnGen.get() == turnGen) {
                        if (ttsSession != null) ttsSession.cancel();
                        synchronized (EllenConversationManager.this) {
                            assistantEntry.emotion = "tsundere";
                            assistantEntry.text = "内置 Ollama 启动失败：" + e.getMessage();
                            assistantEntry.meta = "启动失败";
                        }
                        notifyMessages();
                        notifyState(false, "Ollama 启动失败", "tsundere");
                    }
                    return;
                }
            }
            EllenLlmClient.streamChat(config, requestMessages, call, new EllenLlmClient.StreamCallback() {
            @Override
            public void onDelta(String accumulatedRaw) {
                if (activeTurnGen.get() != turnGen) return;
                EllenReplyParser.SpeechFormatter.FeedResult res = formatter.feed(accumulatedRaw, false);
                currentEmotion = res.emotion;
                synchronized (EllenConversationManager.this) {
                    assistantEntry.emotion = res.emotion;
                    if (!res.visibleText.isEmpty()) {
                        assistantEntry.text = res.visibleText;
                    }
                }
                for (EllenReplyParser.PetAction act : EllenReplyParser.parseInlineActions(accumulatedRaw)) {
                    if ("motion".equals(act.type) && emittedActions.add(act.toString())) {
                        PetOverlayService.applyMotion(act.value);
                    }
                }
                if (ttsSession != null) {
                    for (EllenReplyParser.SpokenChunk chunk : res.chunks) {
                        ttsSession.enqueueSentence(chunk.text, chunk.emotion);
                    }
                }
                notifyMessages();
            }

            @Override
            public void onComplete(String fullRaw, long elapsedMs) {
                if (activeTurnGen.get() != turnGen) return;
                activeCall = null;
                EllenReplyParser.SpeechFormatter.FeedResult res = formatter.feed(fullRaw, true);
                currentEmotion = res.emotion;
                if (res.visibleText.isEmpty()) {
                    if (ttsSession != null) ttsSession.cancel();
                    synchronized (EllenConversationManager.this) {
                        assistantEntry.text = "模型没有返回正文，请重试。";
                        assistantEntry.meta = "空回复";
                    }
                    lastDebug = new DebugSnapshot(config.model, finalUserText, fullRaw, res.emotion,
                            built.retrievedLoreTitles, Collections.emptyList(), Collections.emptyList(), elapsedMs);
                    notifyMessages();
                    notifyState(false, "模型没有返回正文", res.emotion);
                    return;
                }

                List<String> actionStrings = new ArrayList<>();
                for (EllenReplyParser.PetAction act : EllenReplyParser.parseInlineActions(fullRaw)) {
                    actionStrings.add(act.toString());
                    if ("motion".equals(act.type) && emittedActions.add(act.toString())) {
                        PetOverlayService.applyMotion(act.value);
                    }
                }

                List<String> memStrings = new ArrayList<>();
                EllenMemoryStore memStore = EllenMemoryStore.get(appContext);
                int savedMemCount = 0;
                for (EllenReplyParser.MemoryPair mp : EllenReplyParser.parseInlineMemories(finalUserText, fullRaw)) {
                    if (memStore.upsert(mp.key, mp.value, "llm")) {
                        savedMemCount++;
                        memStrings.add("+ " + mp.key + ": " + mp.value);
                    }
                }
                int forgotMemCount = 0;
                for (String fk : EllenReplyParser.parseInlineForgets(finalUserText, fullRaw)) {
                    if (memStore.deleteByKey(fk)) {
                        forgotMemCount++;
                        memStrings.add("- 遗忘: " + fk);
                    }
                }

                String finalVisible = res.visibleText;
                StringBuilder metaSb = new StringBuilder();
                metaSb.append(config.shortBadgeLabel())
                        .append(" · ")
                        .append(String.format("%.1fs", elapsedMs / 1000.0));
                if (savedMemCount > 0) {
                    metaSb.append(" · 已记住 ").append(savedMemCount).append(" 条");
                }
                if (forgotMemCount > 0) {
                    metaSb.append(" · 已忘掉 ").append(forgotMemCount).append(" 条");
                }
                synchronized (EllenConversationManager.this) {
                    assistantEntry.emotion = res.emotion;
                    assistantEntry.text = finalVisible;
                    assistantEntry.meta = metaSb.toString();
                    String historyUser = image != null ? ("[发了一张图片] " + finalUserText) : finalUserText;
                    llmHistory.add(new EllenLlmClient.Message("user", historyUser));
                    llmHistory.add(new EllenLlmClient.Message("assistant", "[" + res.emotion + "] " + finalVisible));
                    while (llmHistory.size() > MAX_HISTORY_MESSAGES) {
                        llmHistory.remove(0);
                    }
                }

                lastDebug = new DebugSnapshot(
                        config.model,
                        image != null ? (finalUserText + " [" + image.summary() + "]") : finalUserText,
                        fullRaw, res.emotion,
                        built.retrievedLoreTitles, actionStrings, memStrings, elapsedMs);

                notifyMessages();

                if (ttsSession != null) {
                    for (EllenReplyParser.SpokenChunk chunk : res.chunks) {
                        ttsSession.enqueueSentence(chunk.text, chunk.emotion);
                    }
                    ttsSession.finish();
                } else {
                    notifyState(false, String.format("回复完成（%.1fs）", elapsedMs / 1000.0), currentEmotion);
                }
            }

            @Override
            public void onError(String message) {
                if (activeTurnGen.get() != turnGen) return;
                activeCall = null;
                if (ttsSession != null) {
                    ttsSession.cancel();
                }
                synchronized (EllenConversationManager.this) {
                    assistantEntry.emotion = "tsundere";
                    assistantEntry.text = image != null
                            ? "图片发过去失败了，可能是当前模型不支持看图或者网络断了，去设置里检查下吧。"
                            : "信号好像断了，连不上模型。检查一下设置里的 API 地址或密钥吧。";
                    assistantEntry.meta = "连接失败";
                }
                lastDebug = new DebugSnapshot(
                        config.model, finalUserText, "ERROR: " + message, "tsundere",
                        built.retrievedLoreTitles, Collections.emptyList(), Collections.emptyList(), 0);
                notifyMessages();
                notifyState(false, message, "tsundere");
            }
        });
        });
    }

    void listOllamaModelsAsync(String baseUrl, EllenLlmClient.ModelsCallback callback) {
        llmExecutor.execute(() -> {
            if (LocalOllamaManager.isManagedLocalUrl(baseUrl)) {
                try {
                    LocalOllamaManager.get(appContext).ensureRunning();
                } catch (Exception e) {
                    mainHandler.post(() -> callback.onError("内置 Ollama 启动失败：" + e.getMessage()));
                    return;
                }
            }
            EllenLlmClient.listOllamaModels(baseUrl, new EllenLlmClient.ModelsCallback() {
                @Override
                public void onModels(List<EllenLlmClient.OllamaModel> models) {
                    mainHandler.post(() -> callback.onModels(models));
                }

                @Override
                public void onError(String message) {
                    mainHandler.post(() -> callback.onError(message));
                }
            });
        });
    }

    void deleteOllamaModelAsync(String baseUrl, String modelName, EllenLlmClient.DeleteCallback callback) {
        llmExecutor.execute(() -> {
            if (LocalOllamaManager.isManagedLocalUrl(baseUrl)) {
                try {
                    LocalOllamaManager.get(appContext).ensureRunning();
                } catch (Exception e) {
                    mainHandler.post(() -> callback.onError("内置 Ollama 启动失败：" + e.getMessage()));
                    return;
                }
            }
            EllenLlmClient.deleteOllamaModel(baseUrl, modelName, new EllenLlmClient.DeleteCallback() {
                @Override
                public void onDeleted(String deletedName) {
                    mainHandler.post(() -> callback.onDeleted(deletedName));
                }

                @Override
                public void onError(String message) {
                    mainHandler.post(() -> callback.onError(message));
                }
            });
        });
    }

    void testConnectionAsync(EllenLlmConfig config, TestCallback callback) {
        llmExecutor.execute(() -> {
            if (config.isOllamaNative() && LocalOllamaManager.isManagedLocalUrl(config.baseUrl)) {
                try {
                    LocalOllamaManager ollama = LocalOllamaManager.get(appContext);
                    ollama.ensureRunning();
                    ollama.noteActiveModel(config.model);
                } catch (Exception e) {
                    mainHandler.post(() -> callback.onError("内置 Ollama 启动失败：" + e.getMessage()));
                    return;
                }
            }
            EllenLlmConfig pingConfig = new EllenLlmConfig(
                    config.enabled, config.presetId, config.baseUrl, config.model,
                    config.apiKey, config.userCallName, config.autoSpeak, false);
            List<EllenLlmClient.Message> msgs = new ArrayList<>();
            msgs.add(new EllenLlmClient.Message("system", "你是艾莲·乔，只需回复一句简短问候，开头带 [calm]。"));
            msgs.add(new EllenLlmClient.Message("user", "测试一下连接，收到回一句就行。"));
            EllenLlmClient.streamChat(pingConfig, msgs, null, new EllenLlmClient.StreamCallback() {
                @Override
                public void onDelta(String accumulatedRaw) {}

                @Override
                public void onComplete(String fullRaw, long elapsedMs) {
                    EllenReplyParser.ParsedReply parsed = EllenReplyParser.stripReplyTags(fullRaw, true);
                    mainHandler.post(() -> callback.onSuccess(
                            "[" + parsed.emotion + "] " + parsed.visibleText, elapsedMs));
                }

                @Override
                public void onError(String message) {
                    mainHandler.post(() -> callback.onError(message));
                }
            });
        });
    }

    interface TestCallback {
        void onSuccess(String replyPreview, long elapsedMs);
        void onError(String error);
    }

    private void appendAssistantAndSpeak(
            String replyText,
            String emotion,
            String meta,
            boolean speak,
            long turnGen,
            DebugSnapshot debug) {
        currentEmotion = emotion;
        lastDebug = debug;
        synchronized (this) {
            entries.add(new ChatEntry(idSeq.getAndIncrement(), false, replyText, emotion, meta));
        }
        notifyMessages();
        OfflineVoiceEngine voiceEngine = OfflineVoiceEngine.get(appContext);
        if (speak && voiceEngine.inspectModels().ttsReady && voiceEngine.inspectModels().refsReady) {
            notifyState(true, "正在合成艾莲语音…", emotion);
            voiceEngine.speakAsync(replyText, emotion, new OfflineVoiceEngine.SpeakCallback() {
                @Override
                public void onStatus(String status) {
                    if (activeTurnGen.get() == turnGen) {
                        notifyState(true, status, emotion);
                    }
                }

                @Override
                public void onChunkPlaying(int[] lipSyncFrames) {}

                @Override
                public void onComplete(long firstChunkMs, long totalMs, float audioSeconds) {
                    if (activeTurnGen.get() == turnGen) {
                        notifyState(false, String.format("朗读完成（首块 %.1fs）", firstChunkMs / 1000.0), emotion);
                    }
                }

                @Override
                public void onError(String error) {
                    if (activeTurnGen.get() == turnGen) {
                        notifyState(false, error, emotion);
                    }
                }
            });
        } else {
            notifyState(false, meta, emotion);
        }
    }

    private static String fastCommandAck(String motion) {
        return switch (motion) {
            case "relaxed" -> "行，抱臂歇一会儿。";
            case "thinking" -> "嗯……让我想想。";
            case "curious" -> "怎么了，有事叫我？";
            case "campus" -> "好了，站好了。";
            case "auto" -> "行，那我自己随便动了。";
            default -> "收到。";
        };
    }

    private void notifyMessages() {
        List<ChatEntry> snap = snapshotEntries();
        mainHandler.post(() -> {
            for (Listener l : listeners) {
                l.onMessagesChanged(snap);
            }
        });
    }

    private void notifyState(boolean nextBusy, String nextStatus, String nextEmotion) {
        this.busy = nextBusy;
        this.statusText = nextStatus != null ? nextStatus : "";
        this.currentEmotion = nextEmotion != null ? nextEmotion : "calm";
        final String st = this.statusText;
        final String emo = this.currentEmotion;
        mainHandler.post(() -> {
            for (Listener l : listeners) {
                l.onStateChanged(nextBusy, st, emo);
            }
        });
    }
}
