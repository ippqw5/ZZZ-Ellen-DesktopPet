package io.github.zzzellen.desktop.pet;

import android.Manifest;
import android.app.Activity;
import android.app.AlertDialog;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.graphics.Insets;
import android.graphics.Typeface;
import android.os.Build;
import android.os.Bundle;
import android.provider.Settings;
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

    private static final String[][] RECOMMENDED_OLLAMA_MODELS = {
            {"qwen2.5:1.5b", "极速推荐 · 约 986 MB"},
            {"qwen2.5:3b", "中文更自然 · 约 1.9 GB"},
            {"gemma3:4b", "支持看图 · 约 3.3 GB"},
    };

    private final VoiceRecorder debugRecorder = new VoiceRecorder();
    private final Map<String, TextView> presetChips = new LinkedHashMap<>();
    private final Map<String, TextView> emotionChips = new LinkedHashMap<>();
    private final Map<String, EllenLlmClient.OllamaModel> installedOllamaModels = new LinkedHashMap<>();

    private TextView tabBtnSettings;
    private TextView tabBtnDebug;
    private View tabSettingsContainer;
    private View tabDebugContainer;

    // Settings tab views
    private Switch switchLlmEnabled;
    private Switch switchLlmAutoSpeak;
    private View deepseekSectionContainer;
    private Switch switchDeepseekWebSearch;
    private TextView btnDsFlash;
    private TextView btnDsPro;
    private View ollamaSectionContainer;
    private LinearLayout ollamaModelsTable;
    private TextView btnOllamaRefresh;
    private TextView btnOllamaStop;
    private View apiKeyContainer;
    private EditText inputBaseUrl;
    private EditText inputModel;
    private EditText inputApiKey;
    private EditText inputCallName;
    private TextView llmTestStatus;
    private Switch switchScreenCapture;
    private TextView screenServiceStatus;
    private TextView qualityFast;
    private TextView qualityBalanced;
    private TextView qualityHigh;
    private TextView speedSlow;
    private TextView speedNormal;
    private TextView speedFast;
    private TextView memoryTitle;
    private LinearLayout memoryListContainer;
    private TextView memoryEmptyHint;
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
        findViewById(R.id.btn_about).setOnClickListener(v -> AboutDialog.show(this));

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

    private boolean ollamaTableLoaded;
    private LocalOllamaManager.PullState currentPullState =
            new LocalOllamaManager.PullState(false, "", "", 0, false, false, false);

    private final LocalOllamaManager.PullListener pullListener = state -> {
        boolean wasPulling = currentPullState.pulling;
        currentPullState = state;
        refreshOllamaStopButton();
        renderOllamaModelTable();
        if (state.completed && wasPulling) {
            showLlmTestStatus("下载完成：" + state.modelName, false);
            refreshOllamaModelTableFromServer(false);
        } else if (state.failed) {
            showLlmTestStatus(state.statusText, true);
        } else if (state.paused) {
            showLlmTestStatus(state.modelName + "：" + state.statusText, false);
        }
    };

    @Override
    protected void onStart() {
        super.onStart();
        LocalOllamaManager.get(this).addPullListener(pullListener);
    }

    @Override
    protected void onResume() {
        super.onResume();
        refreshOllamaStopButton();
        refreshScreenCaptureStatus();
        if (EllenLlmConfig.Preset.OLLAMA.id.equals(selectedPresetId) && !ollamaTableLoaded) {
            refreshOllamaModelTableFromServer(false);
        } else {
            renderOllamaModelTable();
        }
        refreshMemories();
        refreshDebugDiagnostics();
    }

    @Override
    protected void onStop() {
        LocalOllamaManager.get(this).removePullListener(pullListener);
        super.onStop();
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
        deepseekSectionContainer = findViewById(R.id.deepseek_section_container);
        switchDeepseekWebSearch = findViewById(R.id.switch_deepseek_web_search);
        btnDsFlash = findViewById(R.id.btn_ds_flash);
        btnDsPro = findViewById(R.id.btn_ds_pro);
        ollamaSectionContainer = findViewById(R.id.ollama_section_container);
        ollamaModelsTable = findViewById(R.id.ollama_models_table);
        btnOllamaRefresh = findViewById(R.id.btn_ollama_refresh);
        btnOllamaStop = findViewById(R.id.btn_ollama_stop);
        apiKeyContainer = findViewById(R.id.api_key_container);
        inputBaseUrl = findViewById(R.id.input_llm_base_url);
        inputModel = findViewById(R.id.input_llm_model);
        inputApiKey = findViewById(R.id.input_llm_api_key);
        inputCallName = findViewById(R.id.input_user_call_name);
        llmTestStatus = findViewById(R.id.llm_test_status);

        EllenLlmConfig cfg = EllenLlmConfig.load(this);
        selectedPresetId = cfg.presetId;
        switchLlmEnabled.setChecked(cfg.enabled);
        switchLlmAutoSpeak.setChecked(cfg.autoSpeak);
        switchDeepseekWebSearch.setChecked(cfg.webSearch);
        inputBaseUrl.setText(cfg.baseUrl);
        String displayModel = (EllenLlmConfig.Preset.DEEPSEEK.id.equals(cfg.presetId)
                && "deepseek-flash".equalsIgnoreCase(cfg.model))
                ? "deepseek-v4.1-flash"
                : cfg.model;
        inputModel.setText(displayModel);
        inputApiKey.setText(cfg.apiKey);
        inputCallName.setText(cfg.userCallName);

        switchDeepseekWebSearch.setOnCheckedChangeListener((btn, checked) -> {
            collectLlmConfig().save(this);
            showLlmTestStatus(checked ? "已开启 DeepSeek 联网搜索" : "已关闭 DeepSeek 联网搜索", false);
        });
        btnDsFlash.setOnClickListener(v -> selectDeepSeekModel("deepseek-v4.1-flash"));
        btnDsPro.setOnClickListener(v -> selectDeepSeekModel("deepseek-v4-pro"));

        btnOllamaRefresh.setOnClickListener(v -> refreshOllamaModelTableFromServer(true));
        btnOllamaStop.setOnClickListener(v -> {
            if (!LocalOllamaManager.get(this).isManagedProcessAlive()) {
                showLlmTestStatus("本机 Ollama 当前未运行", false);
                return;
            }
            showLlmTestStatus("正在停止内置 Ollama 并释放内存…", false);
            LocalOllamaManager.get(this).stopAsync((running, msg) -> {
                showLlmTestStatus(msg, false);
                refreshOllamaStopButton();
            });
        });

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
            // Switching away from managed local Ollama immediately frees RAM (unless pulling).
            if ((!next.isOllamaNative() || !LocalOllamaManager.isManagedLocalUrl(next.baseUrl))
                    && !LocalOllamaManager.get(this).isPulling()) {
                LocalOllamaManager.get(this).stopAsync(null);
            }
            refreshOllamaStopButton();
            renderOllamaModelTable();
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
                    refreshOllamaStopButton();
                    showLlmTestStatus("连接成功（" + elapsedMs + " ms）：" + replyPreview, false);
                }

                @Override
                public void onError(String error) {
                    refreshOllamaStopButton();
                    showLlmTestStatus(error, true);
                }
            });
        });

        switchScreenCapture = findViewById(R.id.switch_screen_capture);
        screenServiceStatus = findViewById(R.id.screen_service_status);
        switchScreenCapture.setChecked(EllenLlmConfig.isScreenCaptureAllowed(this));
        switchScreenCapture.setOnCheckedChangeListener((btn, checked) -> {
            EllenLlmConfig.setScreenCaptureAllowed(this, checked);
            refreshScreenCaptureStatus();
        });
        findViewById(R.id.btn_open_accessibility).setOnClickListener(v -> {
            try {
                startActivity(new Intent(Settings.ACTION_ACCESSIBILITY_SETTINGS));
            } catch (ActivityNotFoundException | SecurityException e) {
                screenServiceStatus.setText("无法打开系统无障碍设置，请手动在系统设置中开启");
            }
        });
        findViewById(R.id.btn_test_screenshot).setOnClickListener(v -> {
            screenServiceStatus.setText("正在测试截取当前屏幕…");
            EllenScreenService.captureScreenAsync(new EllenScreenService.CaptureCallback() {
                @Override
                public void onCaptured(EllenImageUtils.CompressedImage image) {
                    screenServiceStatus.setTextColor(Color.parseColor("#7DD3FC"));
                    screenServiceStatus.setText("截屏成功：" + image.summary()
                            + " · 以后随时对艾莲说「看看屏幕」即可自动看图");
                }

                @Override
                public void onError(String message) {
                    screenServiceStatus.setTextColor(Color.parseColor("#FF8FA3"));
                    screenServiceStatus.setText(message);
                }
            });
        });
        refreshScreenCaptureStatus();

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
        memoryListContainer = findViewById(R.id.memory_list_container);
        memoryEmptyHint = findViewById(R.id.memory_empty_hint);
        findViewById(R.id.btn_add_memory).setOnClickListener(v -> showMemoryEditorDialog(null));
        findViewById(R.id.btn_clear_memory).setOnClickListener(v -> {
            List<EllenMemoryStore.Item> cur = EllenMemoryStore.get(this).list();
            if (cur.isEmpty()) {
                return;
            }
            new AlertDialog.Builder(this, android.R.style.Theme_Material_Dialog_Alert)
                    .setTitle("确认清空长期记忆？")
                    .setMessage("将删除全部 " + cur.size() + " 条长期记忆，删除后艾莲将不再记得这些内容。")
                    .setNegativeButton("取消", null)
                    .setPositiveButton("清空", (dialog, which) -> {
                        EllenMemoryStore.get(this).clear();
                        refreshMemories();
                    })
                    .show();
        });
        refreshMemories();
    }

    private void applyPreset(EllenLlmConfig.Preset preset) {
        // Save current preset fields before switching so keys are never lost.
        collectLlmConfig().save(this);
        selectedPresetId = preset.id;
        EllenLlmConfig.PresetValues saved = EllenLlmConfig.loadPresetValues(this, preset);
        inputBaseUrl.setText(saved.baseUrl);
        String displayModel = (preset == EllenLlmConfig.Preset.DEEPSEEK
                && "deepseek-flash".equalsIgnoreCase(saved.model))
                ? "deepseek-v4.1-flash"
                : saved.model;
        inputModel.setText(displayModel);
        inputApiKey.setText(saved.apiKey);
        refreshPresetChips();
    }

    private void refreshPresetChips() {
        for (Map.Entry<String, TextView> entry : presetChips.entrySet()) {
            styleChip(entry.getValue(), entry.getKey().equals(selectedPresetId));
        }
        boolean isDeepSeekPreset = EllenLlmConfig.Preset.DEEPSEEK.id.equals(selectedPresetId);
        boolean isOllamaPreset = EllenLlmConfig.Preset.OLLAMA.id.equals(selectedPresetId);
        deepseekSectionContainer.setVisibility(isDeepSeekPreset ? View.VISIBLE : View.GONE);
        ollamaSectionContainer.setVisibility(isOllamaPreset ? View.VISIBLE : View.GONE);
        if (apiKeyContainer != null) {
            apiKeyContainer.setVisibility(isOllamaPreset ? View.GONE : View.VISIBLE);
        }
        if (isDeepSeekPreset) {
            refreshDeepSeekModelChips();
        }
        refreshOllamaStopButton();
        if (isOllamaPreset) {
            renderOllamaModelTable();
            refreshOllamaModelTableFromServer(false);
        }
    }

    private void selectDeepSeekModel(String modelName) {
        inputModel.setText(modelName);
        collectLlmConfig().save(this);
        refreshDeepSeekModelChips();
        showLlmTestStatus("已切换 DeepSeek 模型：" + modelName, false);
    }

    private void refreshDeepSeekModelChips() {
        String cur = textOf(inputModel).toLowerCase();
        boolean isPro = cur.contains("pro");
        styleChip(btnDsFlash, !isPro);
        styleChip(btnDsPro, isPro);
    }

    private void refreshOllamaStopButton() {
        if (btnOllamaStop == null) return;
        boolean alive = LocalOllamaManager.get(this).isManagedProcessAlive();
        btnOllamaStop.setText(alive ? "停止释存" : "已停止");
        btnOllamaStop.setTextColor(Color.parseColor(alive ? "#FF8FA3" : "#7C6D85"));
    }

    private void refreshOllamaModelTableFromServer(boolean showFeedback) {
        String url = textOf(inputBaseUrl);
        if (url.isEmpty()) {
            url = EllenLlmConfig.Preset.OLLAMA.defaultBaseUrl;
            inputBaseUrl.setText(url);
        }
        if (showFeedback) {
            showLlmTestStatus("正在刷新本机模型列表…", false);
        }
        EllenConversationManager.get(this).listOllamaModelsAsync(url, new EllenLlmClient.ModelsCallback() {
            @Override
            public void onModels(List<EllenLlmClient.OllamaModel> models) {
                ollamaTableLoaded = true;
                installedOllamaModels.clear();
                for (EllenLlmClient.OllamaModel m : models) {
                    installedOllamaModels.put(m.name, m);
                }
                refreshOllamaStopButton();
                renderOllamaModelTable();
                if (showFeedback) {
                    showLlmTestStatus("已刷新：本机共有 " + models.size() + " 个已下载模型", false);
                }
            }

            @Override
            public void onError(String message) {
                refreshOllamaStopButton();
                renderOllamaModelTable();
                if (showFeedback) {
                    showLlmTestStatus(message, true);
                }
            }
        });
    }

    private void renderOllamaModelTable() {
        if (isDestroyed() || ollamaModelsTable == null
                || !EllenLlmConfig.Preset.OLLAMA.id.equals(selectedPresetId)) {
            return;
        }
        ollamaModelsTable.removeAllViews();

        // Merge installed models first + recommended catalog (preserving order without duplicates).
        LinkedHashMap<String, String> rows = new LinkedHashMap<>();
        for (String[] rec : RECOMMENDED_OLLAMA_MODELS) {
            rows.put(rec[0], rec[1]);
        }
        for (String installedName : installedOllamaModels.keySet()) {
            if (!rows.containsKey(installedName)) {
                rows.put(installedName, "本地自定义模型");
            }
        }

        String activeModel = textOf(inputModel);
        String targetUrl = textOf(inputBaseUrl);
        if (targetUrl.isEmpty()) {
            targetUrl = LocalOllamaManager.LOCAL_ORIGIN;
        }
        final String baseUrlForActions = targetUrl;
        boolean canDownloadLocally = LocalOllamaManager.get(this).isBundled()
                && LocalOllamaManager.isManagedLocalUrl(baseUrlForActions);

        float d = getResources().getDisplayMetrics().density;
        int dp4 = Math.round(4 * d);
        int dp6 = Math.round(6 * d);
        int dp8 = Math.round(8 * d);
        int dp10 = Math.round(10 * d);
        int dp28 = Math.round(28 * d);

        int idx = 0;
        for (Map.Entry<String, String> entry : rows.entrySet()) {
            if (idx++ > 0) {
                View div = new View(this);
                LinearLayout.LayoutParams dlp = new LinearLayout.LayoutParams(
                        LinearLayout.LayoutParams.MATCH_PARENT, Math.max(1, Math.round(d)));
                dlp.topMargin = dp6;
                dlp.bottomMargin = dp6;
                div.setLayoutParams(dlp);
                div.setBackgroundColor(Color.parseColor("#342840"));
                ollamaModelsTable.addView(div);
            }

            final String modelName = entry.getKey();
            final String defaultDesc = entry.getValue();
            final EllenLlmClient.OllamaModel installed = installedOllamaModels.get(modelName);
            boolean isInstalled = installed != null;
            boolean isActive = modelName.equals(activeModel);
            boolean isPullingThis = currentPullState.pulling && modelName.equals(currentPullState.modelName);
            boolean isPausedThis = !currentPullState.pulling && currentPullState.paused
                    && modelName.equals(currentPullState.modelName);

            LinearLayout row = new LinearLayout(this);
            row.setOrientation(LinearLayout.HORIZONTAL);
            row.setGravity(Gravity.CENTER_VERTICAL);
            row.setPadding(0, dp4, 0, dp4);

            LinearLayout infoCol = new LinearLayout(this);
            infoCol.setOrientation(LinearLayout.VERTICAL);
            LinearLayout.LayoutParams icLp = new LinearLayout.LayoutParams(
                    0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
            icLp.rightMargin = dp8;
            infoCol.setLayoutParams(icLp);

            TextView title = new TextView(this);
            title.setText(modelName);
            title.setTextSize(13f);
            title.setTypeface(null, isActive ? Typeface.BOLD : Typeface.NORMAL);
            title.setTextColor(Color.parseColor(isActive ? "#FF8FA3" : "#FAF5F8"));
            infoCol.addView(title);

            TextView sub = new TextView(this);
            sub.setTextSize(11f);
            if (isPullingThis) {
                sub.setText(currentPullState.statusText);
                sub.setTextColor(Color.parseColor("#7DD3FC"));
            } else if (isPausedThis) {
                sub.setText(currentPullState.statusText);
                sub.setTextColor(Color.parseColor("#FF8FA3"));
            } else if (isInstalled) {
                String sizePart = installed.summary.startsWith(modelName)
                        ? installed.summary.substring(modelName.length()).trim()
                        : "";
                sub.setText("已下载 " + sizePart);
                sub.setTextColor(Color.parseColor("#7DD3FC"));
            } else {
                sub.setText("未下载 · " + defaultDesc);
                sub.setTextColor(Color.parseColor("#8A7A93"));
            }
            infoCol.addView(sub);
            row.addView(infoCol);

            // Right-side action buttons
            if (isPullingThis) {
                TextView pauseBtn = makeTableActionChip("暂停", true, dp10, dp28);
                pauseBtn.setOnClickListener(v -> LocalOllamaManager.get(this).pausePull());
                row.addView(pauseBtn);
            } else if (isInstalled) {
                TextView useBtn = makeTableActionChip(isActive ? "使用中" : "选用", isActive, dp10, dp28);
                LinearLayout.LayoutParams ulp = (LinearLayout.LayoutParams) useBtn.getLayoutParams();
                ulp.rightMargin = dp6;
                useBtn.setOnClickListener(v -> {
                    inputModel.setText(modelName);
                    collectLlmConfig().save(this);
                    renderOllamaModelTable();
                    showLlmTestStatus("已切换模型：" + modelName, false);
                });
                row.addView(useBtn);

                TextView delBtn = makeTableActionChip("删除", false, dp10, dp28);
                delBtn.setTextColor(Color.parseColor("#FF8FA3"));
                delBtn.setOnClickListener(v -> confirmDeleteOllamaModel(baseUrlForActions, installed));
                row.addView(delBtn);
            } else if (canDownloadLocally) {
                TextView dlBtn = makeTableActionChip(isPausedThis ? "继续" : "下载", false, dp10, dp28);
                dlBtn.setBackgroundResource(R.drawable.bg_badge_ice);
                dlBtn.setTextColor(Color.parseColor("#7DD3FC"));
                dlBtn.setOnClickListener(v -> {
                    inputBaseUrl.setText(LocalOllamaManager.LOCAL_ORIGIN);
                    LocalOllamaManager.get(this).startOrResumePull(modelName);
                });
                row.addView(dlBtn);
            }

            ollamaModelsTable.addView(row);
        }
    }

    private TextView makeTableActionChip(String label, boolean active, int padH, int heightPx) {
        TextView btn = new TextView(this);
        btn.setText(label);
        btn.setTextSize(11.5f);
        btn.setGravity(Gravity.CENTER);
        btn.setPadding(padH, 0, padH, 0);
        btn.setLayoutParams(new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, heightPx));
        styleChip(btn, active);
        return btn;
    }

    private void confirmDeleteOllamaModel(String baseUrl, EllenLlmClient.OllamaModel model) {
        if (isFinishing() || isDestroyed()) return;
        new AlertDialog.Builder(this, android.R.style.Theme_Material_Dialog_Alert)
                .setTitle("确认删除模型？")
                .setMessage("将从手机删除 " + model.summary + " 并释放对应存储空间，之后需要时可重新下载。")
                .setNegativeButton("取消", null)
                .setPositiveButton("删除", (d, w) -> {
                    showLlmTestStatus("正在删除 " + model.name + "…", false);
                    EllenConversationManager.get(this).deleteOllamaModelAsync(
                            baseUrl, model.name, new EllenLlmClient.DeleteCallback() {
                                @Override
                                public void onDeleted(String deletedName) {
                                    installedOllamaModels.remove(deletedName);
                                    if (deletedName.equals(textOf(inputModel))) {
                                        String nextModel = installedOllamaModels.isEmpty()
                                                ? "" : installedOllamaModels.keySet().iterator().next();
                                        inputModel.setText(nextModel);
                                        collectLlmConfig().save(SettingsDebugActivity.this);
                                    }
                                    showLlmTestStatus("已删除模型并释放空间：" + deletedName, false);
                                    renderOllamaModelTable();
                                    refreshOllamaStopButton();
                                }

                                @Override
                                public void onError(String message) {
                                    showLlmTestStatus(message, true);
                                }
                            });
                })
                .show();
    }

    private EllenLlmConfig collectLlmConfig() {
        return new EllenLlmConfig(
                switchLlmEnabled.isChecked(),
                selectedPresetId,
                textOf(inputBaseUrl),
                textOf(inputModel),
                textOf(inputApiKey),
                textOf(inputCallName),
                switchLlmAutoSpeak.isChecked(),
                switchDeepseekWebSearch.isChecked());
    }

    private void showLlmTestStatus(String msg, boolean isError) {
        llmTestStatus.setVisibility(View.VISIBLE);
        llmTestStatus.setText(msg);
        llmTestStatus.setTextColor(Color.parseColor(isError ? "#FF8FA3" : "#7DD3FC"));
    }

    private void refreshScreenCaptureStatus() {
        if (screenServiceStatus == null) return;
        if (!EllenScreenService.isSupported()) {
            screenServiceStatus.setTextColor(Color.parseColor("#FF8FA3"));
            screenServiceStatus.setText("需要 Android 11 及以上版本才支持无障碍截屏");
            return;
        }
        boolean connected = EllenScreenService.isConnected();
        boolean allowed = EllenLlmConfig.isScreenCaptureAllowed(this);
        if (connected && allowed) {
            screenServiceStatus.setTextColor(Color.parseColor("#7DD3FC"));
            screenServiceStatus.setText("无障碍截屏服务：✓ 已就绪（长按艾莲说「看看屏幕」即可直接看图）");
        } else if (connected) {
            screenServiceStatus.setTextColor(Color.parseColor("#B8A8BE"));
            screenServiceStatus.setText("无障碍服务已授权，但上方应用内开关已关闭");
        } else {
            screenServiceStatus.setTextColor(Color.parseColor("#B8A8BE"));
            screenServiceStatus.setText("无障碍服务未开启（仅用于按需截屏，不读输入；侧载安装首次需在应用详情里允许「受限制的设置」）");
        }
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
        memoryListContainer.removeAllViews();
        if (items.isEmpty()) {
            memoryListContainer.setVisibility(View.GONE);
            memoryEmptyHint.setVisibility(View.VISIBLE);
            memoryEmptyHint.setText(R.string.memory_empty);
            return;
        }

        memoryEmptyHint.setVisibility(View.GONE);
        memoryListContainer.setVisibility(View.VISIBLE);

        float d = getResources().getDisplayMetrics().density;
        int dp4 = Math.round(4 * d);
        int dp6 = Math.round(6 * d);
        int dp8 = Math.round(8 * d);
        int dp10 = Math.round(10 * d);
        int dp28 = Math.round(28 * d);

        for (int i = 0; i < items.size(); i++) {
            if (i > 0) {
                View div = new View(this);
                LinearLayout.LayoutParams dlp = new LinearLayout.LayoutParams(
                        LinearLayout.LayoutParams.MATCH_PARENT, Math.max(1, Math.round(d)));
                dlp.topMargin = dp6;
                dlp.bottomMargin = dp6;
                div.setLayoutParams(dlp);
                div.setBackgroundColor(Color.parseColor("#342840"));
                memoryListContainer.addView(div);
            }

            final EllenMemoryStore.Item item = items.get(i);
            LinearLayout row = new LinearLayout(this);
            row.setOrientation(LinearLayout.HORIZONTAL);
            row.setGravity(Gravity.CENTER_VERTICAL);
            row.setPadding(0, dp4, 0, dp4);

            LinearLayout infoCol = new LinearLayout(this);
            infoCol.setOrientation(LinearLayout.VERTICAL);
            LinearLayout.LayoutParams icLp = new LinearLayout.LayoutParams(
                    0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
            icLp.rightMargin = dp8;
            infoCol.setLayoutParams(icLp);

            LinearLayout keyRow = new LinearLayout(this);
            keyRow.setOrientation(LinearLayout.HORIZONTAL);
            keyRow.setGravity(Gravity.CENTER_VERTICAL);

            TextView keyTv = new TextView(this);
            keyTv.setText(item.key);
            keyTv.setTextSize(13f);
            keyTv.setTypeface(null, Typeface.BOLD);
            keyTv.setTextColor(Color.parseColor("#FAF5F8"));
            keyRow.addView(keyTv);

            boolean isManual = "user".equalsIgnoreCase(item.source);
            TextView srcTv = new TextView(this);
            srcTv.setText(isManual ? "手动" : "艾莲");
            srcTv.setTextSize(10f);
            srcTv.setTextColor(Color.parseColor(isManual ? "#7DD3FC" : "#FF8FA3"));
            LinearLayout.LayoutParams srcLp = new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
            srcLp.leftMargin = dp6;
            srcTv.setLayoutParams(srcLp);
            keyRow.addView(srcTv);
            infoCol.addView(keyRow);

            TextView valTv = new TextView(this);
            valTv.setText(item.value);
            valTv.setTextSize(12f);
            valTv.setTextColor(Color.parseColor("#B8A8BE"));
            valTv.setPadding(0, Math.round(2 * d), 0, 0);
            infoCol.addView(valTv);
            row.addView(infoCol);

            TextView editBtn = makeTableActionChip("编辑", false, dp10, dp28);
            LinearLayout.LayoutParams elp = (LinearLayout.LayoutParams) editBtn.getLayoutParams();
            elp.rightMargin = dp6;
            editBtn.setOnClickListener(v -> showMemoryEditorDialog(item));
            row.addView(editBtn);

            TextView delBtn = makeTableActionChip("删除", false, dp10, dp28);
            delBtn.setTextColor(Color.parseColor("#FF8FA3"));
            delBtn.setOnClickListener(v -> {
                EllenMemoryStore.get(this).deleteById(item.id);
                refreshMemories();
            });
            row.addView(delBtn);

            memoryListContainer.addView(row);
        }
    }

    private void showMemoryEditorDialog(EllenMemoryStore.Item existing) {
        if (isFinishing() || isDestroyed()) return;
        float d = getResources().getDisplayMetrics().density;
        int padH = Math.round(20 * d);
        int padV = Math.round(12 * d);
        int dp8 = Math.round(8 * d);

        LinearLayout form = new LinearLayout(this);
        form.setOrientation(LinearLayout.VERTICAL);
        form.setPadding(padH, padV, padH, dp8);

        TextView keyLabel = new TextView(this);
        keyLabel.setText("标题 / 键名");
        keyLabel.setTextSize(12f);
        keyLabel.setTextColor(Color.parseColor("#B8A8BE"));
        form.addView(keyLabel);

        EditText keyInput = new EditText(this);
        keyInput.setHint("例如：饮品偏好、工作作息、对我的称呼");
        keyInput.setSingleLine(true);
        keyInput.setTextColor(Color.parseColor("#FAF5F8"));
        keyInput.setHintTextColor(Color.parseColor("#7C6D85"));
        if (existing != null) {
            keyInput.setText(existing.key);
        }
        form.addView(keyInput);

        TextView valLabel = new TextView(this);
        valLabel.setText("记忆内容");
        valLabel.setTextSize(12f);
        valLabel.setTextColor(Color.parseColor("#B8A8BE"));
        LinearLayout.LayoutParams vlLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        vlLp.topMargin = dp8;
        valLabel.setLayoutParams(vlLp);
        form.addView(valLabel);

        EditText valInput = new EditText(this);
        valInput.setHint("例如：喜欢喝无糖冰美式，晚上十点后提醒早点睡");
        valInput.setMinLines(2);
        valInput.setMaxLines(4);
        valInput.setTextColor(Color.parseColor("#FAF5F8"));
        valInput.setHintTextColor(Color.parseColor("#7C6D85"));
        if (existing != null) {
            valInput.setText(existing.value);
        }
        form.addView(valInput);

        new AlertDialog.Builder(this, android.R.style.Theme_Material_Dialog_Alert)
                .setTitle(existing == null ? "新增长期记忆" : "编辑长期记忆")
                .setView(form)
                .setNegativeButton("取消", null)
                .setPositiveButton("保存", (dialog, which) -> {
                    String k = textOf(keyInput);
                    String v = textOf(valInput);
                    if (k.isEmpty() && v.isEmpty()) {
                        return;
                    }
                    if (k.isEmpty()) {
                        k = "个人偏好";
                    }
                    if (v.isEmpty()) {
                        v = k;
                    }
                    EllenMemoryStore store = EllenMemoryStore.get(this);
                    if (existing == null) {
                        store.upsert(k, v, "user");
                    } else {
                        store.updateById(existing.id, k, v, "user");
                    }
                    refreshMemories();
                })
                .show();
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
