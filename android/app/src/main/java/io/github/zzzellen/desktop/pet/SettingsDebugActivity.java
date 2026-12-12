package io.github.zzzellen.desktop.pet;

import android.Manifest;
import android.app.Activity;
import android.app.AlertDialog;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.graphics.Insets;
import android.graphics.Typeface;
import android.os.Build;
import android.os.Bundle;
import android.view.Gravity;
import android.view.View;
import android.view.WindowInsets;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.Switch;
import android.widget.TextView;

import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/**
 * Secondary activity hosting LLM / Voice / Memory settings (Tab 0)
 * and offline STT / TTS / LLM tag diagnostics (Tab 1).
 */
public final class SettingsDebugActivity extends Activity {
    static final String EXTRA_INITIAL_TAB = "initial_tab";
    private static final int REQUEST_RECORD_AUDIO = 10;

    private final VoiceRecorder debugRecorder = new VoiceRecorder();
    private final Map<String, TextView> presetChips = new LinkedHashMap<>();
    private final Map<String, TextView> emotionChips = new LinkedHashMap<>();

    private TextView tabBtnSettings;
    private TextView tabBtnDebug;
    private View tabSettingsContainer;
    private View tabDebugContainer;

    // Settings tab views
    private Switch switchLlmEnabled;
    private Switch switchLlmAutoSpeak;
    private TextView ollamaHintText;
    private TextView btnOllamaModels;
    private EditText inputBaseUrl;
    private EditText inputModel;
    private EditText inputApiKey;
    private EditText inputCallName;
    private TextView llmTestStatus;
    private TextView qualityFast;
    private TextView qualityBalanced;
    private TextView qualityHigh;
    private TextView speedSlow;
    private TextView speedNormal;
    private TextView speedFast;
    private TextView memoryTitle;
    private TextView memoryPreview;
    private String selectedPresetId = EllenLlmConfig.Preset.DEEPSEEK.id;

    // Debug tab views
    private TextView debugModelStatus;
    private EditText debugTtsInput;
    private TextView debugTtsMetrics;
    private Switch debugEchoSwitch;
    private TextView debugSttButton;
    private TextView debugSttResult;
    private TextView debugLlmLog;
    private String selectedDebugEmotion = "lazy";

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        setContentView(R.layout.activity_settings_debug);

        if (Build.VERSION.SDK_INT >= 30) {
            getWindow().setDecorFitsSystemWindows(false);
            findViewById(R.id.settings_root).setOnApplyWindowInsetsListener((view, insets) -> {
                Insets safe = insets.getInsets(
                        WindowInsets.Type.systemBars()
                                | WindowInsets.Type.displayCutout()
                                | WindowInsets.Type.ime());
                view.setPadding(safe.left, safe.top, safe.right, safe.bottom);
                return WindowInsets.CONSUMED;
            });
        }

        findViewById(R.id.btn_back).setOnClickListener(v -> finish());

        tabBtnSettings = findViewById(R.id.tab_btn_settings);
        tabBtnDebug = findViewById(R.id.tab_btn_debug);
        tabSettingsContainer = findViewById(R.id.tab_settings_container);
        tabDebugContainer = findViewById(R.id.tab_debug_container);
        tabBtnSettings.setOnClickListener(v -> switchTab(0));
        tabBtnDebug.setOnClickListener(v -> switchTab(1));

        initSettingsTab();
        initDebugTab();

        int initialTab = getIntent().getIntExtra(EXTRA_INITIAL_TAB, 0);
        switchTab(initialTab);
    }

    @Override
    protected void onResume() {
        super.onResume();
        refreshMemories();
        refreshDebugDiagnostics();
    }

    @Override
    protected void onDestroy() {
        debugRecorder.stop();
        super.onDestroy();
    }

    private void switchTab(int index) {
        boolean isDebug = (index == 1);
        tabSettingsContainer.setVisibility(isDebug ? View.GONE : View.VISIBLE);
        tabDebugContainer.setVisibility(isDebug ? View.VISIBLE : View.GONE);
        styleChip(tabBtnSettings, !isDebug);
        styleChip(tabBtnDebug, isDebug);
        if (isDebug) {
            refreshDebugDiagnostics();
        } else {
            refreshMemories();
        }
    }

    private void initSettingsTab() {
        switchLlmEnabled = findViewById(R.id.switch_llm_enabled);
        switchLlmAutoSpeak = findViewById(R.id.switch_llm_auto_speak);
        ollamaHintText = findViewById(R.id.ollama_hint_text);
        btnOllamaModels = findViewById(R.id.btn_ollama_models);
        inputBaseUrl = findViewById(R.id.input_llm_base_url);
        inputModel = findViewById(R.id.input_llm_model);
        inputApiKey = findViewById(R.id.input_llm_api_key);
        inputCallName = findViewById(R.id.input_user_call_name);
        llmTestStatus = findViewById(R.id.llm_test_status);

        EllenLlmConfig cfg = EllenLlmConfig.load(this);
        selectedPresetId = cfg.presetId;
        switchLlmEnabled.setChecked(cfg.enabled);
        switchLlmAutoSpeak.setChecked(cfg.autoSpeak);
        inputBaseUrl.setText(cfg.baseUrl);
        inputModel.setText(cfg.model);
        inputApiKey.setText(cfg.apiKey);
        inputCallName.setText(cfg.userCallName);

        btnOllamaModels.setOnClickListener(v -> fetchOllamaModels());

        LinearLayout presetContainer = findViewById(R.id.preset_container);
        float d = getResources().getDisplayMetrics().density;
        for (EllenLlmConfig.Preset preset : EllenLlmConfig.Preset.values()) {
            TextView chip = new TextView(this);
            chip.setText(preset.labelZh);
            chip.setTextSize(12f);
            chip.setGravity(Gravity.CENTER);
            chip.setPadding(Math.round(12 * d), 0, Math.round(12 * d), 0);
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.WRAP_CONTENT, Math.round(34 * d));
            lp.rightMargin = Math.round(6 * d);
            chip.setLayoutParams(lp);
            chip.setOnClickListener(v -> applyPreset(preset));
            presetContainer.addView(chip);
            presetChips.put(preset.id, chip);
        }
        refreshPresetChips();

        findViewById(R.id.btn_llm_save).setOnClickListener(v -> {
            EllenLlmConfig next = collectLlmConfig();
            next.save(this);
            showLlmTestStatus(next.isReady()
                    ? "已保存配置（" + next.shortBadgeLabel() + " · " + next.model + "）"
                    : "已保存配置（当前未填写 API Key，聊天将回退离线规则）", false);
        });

        findViewById(R.id.btn_llm_test).setOnClickListener(v -> {
            EllenLlmConfig next = collectLlmConfig();
            next.save(this);
            if (!next.isReady()) {
                showLlmTestStatus("请先填写 API 地址、模型名和 API Key（本地模型可留空 Key）", true);
                return;
            }
            showLlmTestStatus("正在测试连接 " + next.model + "…", false);
            EllenConversationManager.get(this).testConnectionAsync(next, new EllenConversationManager.TestCallback() {
                @Override
                public void onSuccess(String replyPreview, long elapsedMs) {
                    showLlmTestStatus("连接成功（" + elapsedMs + " ms）：" + replyPreview, false);
                }

                @Override
                public void onError(String error) {
                    showLlmTestStatus(error, true);
                }
            });
        });

        qualityFast = findViewById(R.id.quality_fast);
        qualityBalanced = findViewById(R.id.quality_balanced);
        qualityHigh = findViewById(R.id.quality_high);
        qualityFast.setOnClickListener(v -> {
            OfflineVoiceEngine.get(this).setQualityTier(OfflineVoiceEngine.QualityTier.FAST);
            refreshVoicePrefChips();
        });
        qualityBalanced.setOnClickListener(v -> {
            OfflineVoiceEngine.get(this).setQualityTier(OfflineVoiceEngine.QualityTier.BALANCED);
            refreshVoicePrefChips();
        });
        qualityHigh.setOnClickListener(v -> {
            OfflineVoiceEngine.get(this).setQualityTier(OfflineVoiceEngine.QualityTier.HIGH);
            refreshVoicePrefChips();
        });

        speedSlow = findViewById(R.id.speed_slow);
        speedNormal = findViewById(R.id.speed_normal);
        speedFast = findViewById(R.id.speed_fast);
        speedSlow.setOnClickListener(v -> {
            OfflineVoiceEngine.get(this).setSpeedMultiplier(0.84f);
            refreshVoicePrefChips();
        });
        speedNormal.setOnClickListener(v -> {
            OfflineVoiceEngine.get(this).setSpeedMultiplier(0.92f);
            refreshVoicePrefChips();
        });
        speedFast.setOnClickListener(v -> {
            OfflineVoiceEngine.get(this).setSpeedMultiplier(1.0f);
            refreshVoicePrefChips();
        });
        refreshVoicePrefChips();

        memoryTitle = findViewById(R.id.memory_title);
        memoryPreview = findViewById(R.id.memory_preview);
        findViewById(R.id.btn_clear_memory).setOnClickListener(v -> {
            EllenMemoryStore.get(this).clear();
            refreshMemories();
        });
        refreshMemories();
    }

    private void applyPreset(EllenLlmConfig.Preset preset) {
        // Save current preset fields before switching so keys are never lost.
        collectLlmConfig().save(this);
        selectedPresetId = preset.id;
        EllenLlmConfig.PresetValues saved = EllenLlmConfig.loadPresetValues(this, preset);
        inputBaseUrl.setText(saved.baseUrl);
        inputModel.setText(saved.model);
        inputApiKey.setText(saved.apiKey);
        refreshPresetChips();
    }

    private void refreshPresetChips() {
        for (Map.Entry<String, TextView> entry : presetChips.entrySet()) {
            styleChip(entry.getValue(), entry.getKey().equals(selectedPresetId));
        }
        boolean isOllama = EllenLlmConfig.Preset.OLLAMA.id.equals(selectedPresetId)
                || EllenLlmConfig.Preset.CUSTOM.id.equals(selectedPresetId);
        ollamaHintText.setVisibility(EllenLlmConfig.Preset.OLLAMA.id.equals(selectedPresetId)
                ? View.VISIBLE : View.GONE);
        btnOllamaModels.setVisibility(isOllama ? View.VISIBLE : View.GONE);
    }

    private void fetchOllamaModels() {
        String url = textOf(inputBaseUrl);
        if (url.isEmpty()) {
            url = EllenLlmConfig.Preset.OLLAMA.defaultBaseUrl;
            inputBaseUrl.setText(url);
        }
        showLlmTestStatus("正在拉取 Ollama 模型列表…", false);
        EllenConversationManager.get(this).listOllamaModelsAsync(url, new EllenLlmClient.ModelsCallback() {
            @Override
            public void onModels(List<EllenLlmClient.OllamaModel> models) {
                if (models.isEmpty()) {
                    showLlmTestStatus("已连上 Ollama，但尚未下载任何模型（请先执行 ollama pull qwen2.5:3b）", true);
                    return;
                }
                showLlmTestStatus("已发现 " + models.size() + " 个本地 Ollama 模型", false);
                if (models.size() == 1) {
                    inputModel.setText(models.get(0).name);
                    return;
                }
                String[] labels = new String[models.size()];
                for (int i = 0; i < models.size(); i++) {
                    labels[i] = models.get(i).summary;
                }
                new AlertDialog.Builder(SettingsDebugActivity.this, android.R.style.Theme_DeviceDefault_Dialog_Alert)
                        .setTitle("选择本地 Ollama 模型")
                        .setItems(labels, (d, which) -> {
                            inputModel.setText(models.get(which).name);
                            showLlmTestStatus("已选择模型：" + models.get(which).name + "，点「保存配置」生效", false);
                        })
                        .show();
            }

            @Override
            public void onError(String message) {
                showLlmTestStatus(message, true);
            }
        });
    }

    private EllenLlmConfig collectLlmConfig() {
        return new EllenLlmConfig(
                switchLlmEnabled.isChecked(),
                selectedPresetId,
                textOf(inputBaseUrl),
                textOf(inputModel),
                textOf(inputApiKey),
                textOf(inputCallName),
                switchLlmAutoSpeak.isChecked());
    }

    private void showLlmTestStatus(String msg, boolean isError) {
        llmTestStatus.setVisibility(View.VISIBLE);
        llmTestStatus.setText(msg);
        llmTestStatus.setTextColor(Color.parseColor(isError ? "#FF8FA3" : "#7DD3FC"));
    }

    private void refreshVoicePrefChips() {
        OfflineVoiceEngine engine = OfflineVoiceEngine.get(this);
        OfflineVoiceEngine.QualityTier tier = engine.getQualityTier();
        styleChip(qualityFast, tier == OfflineVoiceEngine.QualityTier.FAST);
        styleChip(qualityBalanced, tier == OfflineVoiceEngine.QualityTier.BALANCED);
        styleChip(qualityHigh, tier == OfflineVoiceEngine.QualityTier.HIGH);

        float spd = engine.getSpeedMultiplier();
        styleChip(speedSlow, spd < 0.88f);
        styleChip(speedNormal, spd >= 0.88f && spd < 0.96f);
        styleChip(speedFast, spd >= 0.96f);
    }

    private void refreshMemories() {
        List<EllenMemoryStore.Item> items = EllenMemoryStore.get(this).list();
        memoryTitle.setText("艾莲长期记忆（" + items.size() + " 条）");
        if (items.isEmpty()) {
            memoryPreview.setText(R.string.memory_empty);
        } else {
            StringBuilder sb = new StringBuilder();
            for (int i = 0; i < items.size(); i++) {
                if (i > 0) sb.append('\n');
                EllenMemoryStore.Item item = items.get(i);
                sb.append("• ").append(item.key).append("：").append(item.value);
            }
            memoryPreview.setText(sb.toString());
        }
    }

    private void initDebugTab() {
        debugModelStatus = findViewById(R.id.debug_model_status);
        debugTtsInput = findViewById(R.id.debug_tts_input);
        debugTtsMetrics = findViewById(R.id.debug_tts_metrics);
        debugEchoSwitch = findViewById(R.id.debug_echo_switch);
        debugSttButton = findViewById(R.id.debug_stt_button);
        debugSttResult = findViewById(R.id.debug_stt_result);
        debugLlmLog = findViewById(R.id.debug_llm_log);

        emotionChips.put("calm", findViewById(R.id.emo_calm));
        emotionChips.put("lazy", findViewById(R.id.emo_lazy));
        emotionChips.put("happy", findViewById(R.id.emo_happy));
        emotionChips.put("tsundere", findViewById(R.id.emo_tsundere));
        emotionChips.put("serious", findViewById(R.id.emo_serious));
        for (Map.Entry<String, TextView> e : emotionChips.entrySet()) {
            String emo = e.getKey();
            e.getValue().setOnClickListener(v -> {
                selectedDebugEmotion = emo;
                refreshDebugEmotionChips();
            });
        }
        refreshDebugEmotionChips();

        findViewById(R.id.debug_tts_speak).setOnClickListener(v -> runDirectTtsTest());
        findViewById(R.id.debug_tts_stop).setOnClickListener(v -> {
            debugRecorder.stop();
            OfflineVoiceEngine.get(this).stopSpeaking();
            debugTtsMetrics.setText("已停止播放");
        });
        debugSttButton.setOnClickListener(v -> toggleDebugStt());
    }

    private void refreshDebugEmotionChips() {
        for (Map.Entry<String, TextView> e : emotionChips.entrySet()) {
            styleChip(e.getValue(), e.getKey().equals(selectedDebugEmotion));
        }
    }

    private void refreshDebugDiagnostics() {
        OfflineVoiceEngine.ModelStatus ms = OfflineVoiceEngine.get(this).inspectModels();
        EllenKnowledgeBase kb = EllenKnowledgeBase.get(this);
        StringBuilder sb = new StringBuilder();
        sb.append("• SenseVoice STT：").append(ms.sttReady ? "✓ 就绪" : "✗ 缺失").append('\n');
        sb.append("• 艾莲 ZipVoice S2 TTS：").append(ms.ttsReady ? "✓ 就绪" : "✗ 缺失").append('\n');
        sb.append("• 五情绪参考音（短/全）：").append(ms.refsReady ? "✓ 就绪" : "✗ 缺失").append('\n');
        sb.append("• 共享桌面端人设：").append(kb.getPersonaText().length()).append(" 字 · ")
                .append(kb.getFileCount()).append(" 份设定 / ").append(kb.getCardCount()).append(" 张词条\n");
        sb.append("• 当前姿势状态：").append(PetOverlayService.currentMotion()).append('\n');
        sb.append("• 模型目录：").append(ms.rootDir.getAbsolutePath());
        debugModelStatus.setText(sb.toString());

        EllenConversationManager.DebugSnapshot snap = EllenConversationManager.get(this).getLastDebug();
        if (snap == null) {
            debugLlmLog.setText("尚无对话记录。在主界面和艾莲聊一句后可在此查看原始标签与检索词条。");
        } else {
            StringBuilder log = new StringBuilder();
            log.append("Model: ").append(snap.modelLabel).append(" (").append(snap.llmMs).append(" ms)\n");
            log.append("User: ").append(snap.userInput).append('\n');
            log.append("Emotion: ").append(snap.parsedEmotion).append('\n');
            log.append("Lore: ").append(snap.matchedLore.isEmpty() ? "(无命中)" : String.join(", ", snap.matchedLore)).append('\n');
            log.append("Actions: ").append(snap.actions.isEmpty() ? "(无)" : String.join(", ", snap.actions)).append('\n');
            log.append("Memories: ").append(snap.savedMemories.isEmpty() ? "(无)" : String.join(", ", snap.savedMemories)).append("\n\n");
            log.append("Raw Output:\n").append(snap.rawOutput);
            debugLlmLog.setText(log.toString());
        }
    }

    private void runDirectTtsTest() {
        String text = textOf(debugTtsInput);
        if (text.isEmpty()) {
            return;
        }
        OfflineVoiceEngine engine = OfflineVoiceEngine.get(this);
        OfflineVoiceEngine.ModelStatus ms = engine.inspectModels();
        if (!ms.ttsReady || !ms.refsReady) {
            debugTtsMetrics.setText("未检测到艾莲 TTS 模型，请先运行 push-voice-models.ps1");
            return;
        }
        engine.speakAsync(text, selectedDebugEmotion, new OfflineVoiceEngine.SpeakCallback() {
            @Override
            public void onStatus(String status) {
                debugTtsMetrics.setText(status);
            }

            @Override
            public void onChunkPlaying(int[] lipSyncFrames) {}

            @Override
            public void onComplete(long firstChunkMs, long totalMs, float audioSeconds) {
                String tier = engine.getQualityTier().labelZh;
                debugTtsMetrics.setText(String.format(
                        "合成完成 [%s / %s] · 首块 %.1fs · 总计 %.1fs（音频 %.1fs）",
                        tier,
                        EllenReplyParser.emotionLabelZh(selectedDebugEmotion),
                        firstChunkMs / 1000.0,
                        totalMs / 1000.0,
                        audioSeconds));
            }

            @Override
            public void onError(String error) {
                debugTtsMetrics.setText(error);
            }
        });
    }

    private void toggleDebugStt() {
        if (debugRecorder.isRecording()) {
            debugRecorder.stop();
            debugSttButton.setText(R.string.debug_stt_test);
            debugSttResult.setText("正在识别…");
            return;
        }
        if (checkSelfPermission(Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(new String[] {Manifest.permission.RECORD_AUDIO}, REQUEST_RECORD_AUDIO);
            return;
        }
        OfflineVoiceEngine engine = OfflineVoiceEngine.get(this);
        if (!engine.inspectModels().sttReady) {
            debugSttResult.setText("未检测到 STT 模型");
            return;
        }
        engine.stopSpeaking();
        debugSttButton.setText("正在聆听…（点此停止）");
        debugSttResult.setText("请说话，停顿后自动结束录音…");
        debugRecorder.start(true, new VoiceRecorder.Listener() {
            @Override
            public void onLevel(float normalizedRms) {}

            @Override
            public void onFinished(float[] samples16k, boolean hasSpeech) {
                runOnUiThread(() -> {
                    debugSttButton.setText(R.string.debug_stt_test);
                    if (!hasSpeech || samples16k.length < VoiceRecorder.SAMPLE_RATE / 4) {
                        debugSttResult.setText("未检测到有效语音");
                        return;
                    }
                    engine.transcribeAsync(samples16k, new OfflineVoiceEngine.TranscribeCallback() {
                        @Override
                        public void onResult(String text, long elapsedMs) {
                            debugSttResult.setText("识别耗时 " + elapsedMs + " ms："
                                    + (text.isEmpty() ? "（空）" : text));
                            if (debugEchoSwitch.isChecked() && !text.isEmpty()
                                    && engine.inspectModels().ttsReady && engine.inspectModels().refsReady) {
                                engine.speakAsync(text, selectedDebugEmotion, new OfflineVoiceEngine.SpeakCallback() {
                                    @Override
                                    public void onStatus(String status) {
                                        debugTtsMetrics.setText(status);
                                    }

                                    @Override
                                    public void onChunkPlaying(int[] lipSyncFrames) {}

                                    @Override
                                    public void onComplete(long firstChunkMs, long totalMs, float audioSeconds) {
                                        debugTtsMetrics.setText(String.format(
                                                "复读完成 · 首块 %.1fs · 总计 %.1fs（音频 %.1fs）",
                                                firstChunkMs / 1000.0, totalMs / 1000.0, audioSeconds));
                                    }

                                    @Override
                                    public void onError(String error) {
                                        debugTtsMetrics.setText(error);
                                    }
                                });
                            }
                        }

                        @Override
                        public void onError(String error) {
                            debugSttResult.setText(error);
                        }
                    });
                });
            }

            @Override
            public void onError(String message) {
                runOnUiThread(() -> {
                    debugSttButton.setText(R.string.debug_stt_test);
                    debugSttResult.setText(message);
                });
            }
        });
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] results) {
        super.onRequestPermissionsResult(requestCode, permissions, results);
        if (requestCode == REQUEST_RECORD_AUDIO
                && results.length > 0 && results[0] == PackageManager.PERMISSION_GRANTED) {
            toggleDebugStt();
        }
    }

    private static void styleChip(TextView chip, boolean active) {
        chip.setBackgroundResource(active ? R.drawable.bg_chip_active : R.drawable.bg_chip_inactive);
        chip.setTextColor(Color.parseColor(active ? "#2B141D" : "#B8A8BE"));
        chip.setTypeface(null, active ? Typeface.BOLD : Typeface.NORMAL);
    }

    private static String textOf(EditText et) {
        return et.getText() == null ? "" : et.getText().toString().trim();
    }
}
