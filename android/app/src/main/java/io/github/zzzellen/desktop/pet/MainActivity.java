package io.github.zzzellen.desktop.pet;

import android.Manifest;
import android.app.Activity;
import android.app.AlertDialog;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.graphics.Insets;
import android.graphics.Outline;
import android.graphics.Typeface;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.provider.MediaStore;
import android.provider.Settings;
import android.view.Gravity;
import android.view.View;
import android.view.ViewOutlineProvider;
import android.view.WindowInsets;
import android.view.inputmethod.EditorInfo;
import android.widget.EditText;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.Switch;
import android.widget.TextView;

import java.util.List;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

public final class MainActivity extends Activity {
    private static final int REQUEST_NOTIFICATIONS = 1;
    private static final int REQUEST_RECORD_AUDIO = 2;
    private static final int REQUEST_CAMERA_PERMISSION = 3;
    private static final int REQUEST_PICK_IMAGE = 101;
    private static final int REQUEST_TAKE_PHOTO = 102;
    private static final String NOTIFICATION_PROMPTED = "notification_prompted";

    private final Runnable overlayStatusChanged = this::refreshOverlayControls;
    private final VoiceRecorder recorder = new VoiceRecorder();
    private final ExecutorService imageExecutor = Executors.newSingleThreadExecutor(r -> new Thread(r, "ellen-image"));

    private TextView status;
    private TextView llmBadge;
    private TextView togglePet;
    private Switch voiceToggle;
    private Switch actionDockToggle;
    private TextView renderStandard;
    private TextView renderEnhanced;
    private TextView schoolOutfit;
    private TextView maidOutfit;
    private TextView standingPose;
    private TextView seatedPose;
    private Switch watermelonHelmet;
    private PetOverlayService.Appearance appearance;
    private TextView emotionBadge;
    private ScrollView chatScroll;
    private LinearLayout chatContainer;
    private TextView voiceLiveStatus;
    private View imagePreviewBar;
    private ImageView imagePreviewThumb;
    private TextView imagePreviewInfo;
    private LinearLayout voiceTalkButton;
    private TextView voiceTalkLabel;
    private EditText chatInput;
    private View sendOrStopButton;
    private ImageView sendOrStopIcon;

    private boolean conversationBusy;
    private EllenImageUtils.CompressedImage pendingImage;
    private Uri pendingCameraUri;

    private final EllenConversationManager.Listener conversationListener = new EllenConversationManager.Listener() {
        @Override
        public void onMessagesChanged(List<EllenConversationManager.ChatEntry> messages) {
            renderChatMessages(messages);
        }

        @Override
        public void onStateChanged(boolean busy, String statusText, String currentEmotion) {
            conversationBusy = busy;
            emotionBadge.setText(EllenReplyParser.emotionLabelZh(currentEmotion));
            if (!recorder.isRecording()) {
                if (statusText == null || statusText.isEmpty()) {
                    voiceLiveStatus.setVisibility(View.GONE);
                } else {
                    voiceLiveStatus.setVisibility(View.VISIBLE);
                    voiceLiveStatus.setText(statusText);
                }
            }
            refreshComposerButton();
        }
    };

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        setContentView(R.layout.activity_main);

        if (Build.VERSION.SDK_INT >= 30) {
            getWindow().setDecorFitsSystemWindows(false);
            findViewById(R.id.content).setOnApplyWindowInsetsListener((view, insets) -> {
                Insets safe = insets.getInsets(
                        WindowInsets.Type.systemBars()
                                | WindowInsets.Type.displayCutout()
                                | WindowInsets.Type.ime());
                view.setPadding(safe.left, safe.top, safe.right, safe.bottom);
                return WindowInsets.CONSUMED;
            });
        }

        ImageView avatarImage = findViewById(R.id.avatar_image);
        avatarImage.setOutlineProvider(new ViewOutlineProvider() {
            @Override
            public void getOutline(View view, Outline outline) {
                outline.setOval(0, 0, view.getWidth(), view.getHeight());
            }
        });
        avatarImage.setClipToOutline(true);

        status = findViewById(R.id.status);
        llmBadge = findViewById(R.id.llm_badge);
        togglePet = findViewById(R.id.toggle_pet);
        voiceToggle = findViewById(R.id.toggle_voice);
        actionDockToggle = findViewById(R.id.toggle_action_dock);
        renderStandard = findViewById(R.id.render_standard);
        renderEnhanced = findViewById(R.id.render_enhanced);
        schoolOutfit = findViewById(R.id.outfit_school);
        maidOutfit = findViewById(R.id.outfit_maid);
        standingPose = findViewById(R.id.pose_standing);
        seatedPose = findViewById(R.id.pose_seated);
        watermelonHelmet = findViewById(R.id.accessory_helmet);
        emotionBadge = findViewById(R.id.emotion_badge);
        chatScroll = findViewById(R.id.chat_scroll);
        chatContainer = findViewById(R.id.chat_container);
        voiceLiveStatus = findViewById(R.id.voice_live_status);
        imagePreviewBar = findViewById(R.id.image_preview_bar);
        imagePreviewThumb = findViewById(R.id.image_preview_thumb);
        imagePreviewInfo = findViewById(R.id.image_preview_info);
        voiceTalkButton = findViewById(R.id.voice_talk_button);
        voiceTalkLabel = findViewById(R.id.voice_talk_label);
        chatInput = findViewById(R.id.chat_input);
        sendOrStopButton = findViewById(R.id.btn_send_or_stop);
        sendOrStopIcon = findViewById(R.id.icon_send_or_stop);

        findViewById(R.id.btn_open_settings).setOnClickListener(v -> openSettings(0));
        llmBadge.setOnClickListener(v -> openSettings(0));
        findViewById(R.id.btn_clear_chat).setOnClickListener(v -> EllenConversationManager.get(this).clearHistory());
        findViewById(R.id.btn_attach_photo).setOnClickListener(v -> showImagePickerDialog());
        findViewById(R.id.btn_clear_image).setOnClickListener(v -> clearPendingImage());

        TextView guide = findViewById(R.id.gesture_guide);
        View instructions = findViewById(R.id.gesture_instructions);
        guide.setOnClickListener(v -> {
            boolean expand = instructions.getVisibility() != View.VISIBLE;
            instructions.setVisibility(expand ? View.VISIBLE : View.GONE);
            guide.setText(expand ? R.string.hide_guide : R.string.gesture_guide);
        });

        togglePet.setOnClickListener(v -> toggleOverlay());
        schoolOutfit.setOnClickListener(v -> selectAppearance(
                new PetOverlayService.Appearance(false, appearance.helmet(), appearance.seated())));
        maidOutfit.setOnClickListener(v -> selectAppearance(
                new PetOverlayService.Appearance(true, appearance.helmet(), appearance.seated())));
        standingPose.setOnClickListener(v -> selectAppearance(
                new PetOverlayService.Appearance(appearance.maid(), appearance.helmet(), false)));
        seatedPose.setOnClickListener(v -> selectAppearance(
                new PetOverlayService.Appearance(appearance.maid(), appearance.helmet(), true)));
        watermelonHelmet.setOnClickListener(v -> selectAppearance(
                new PetOverlayService.Appearance(appearance.maid(), watermelonHelmet.isChecked(), appearance.seated())));
        refreshAppearance(PetOverlayService.getAppearance(this));

        voiceToggle.setChecked(PetOverlayService.isVoiceEnabled(this));
        voiceToggle.setOnCheckedChangeListener((buttonView, isChecked) ->
                PetOverlayService.setVoiceEnabled(this, isChecked));

        actionDockToggle.setChecked(PetOverlayService.isActionDockEnabled(this));
        actionDockToggle.setOnCheckedChangeListener((buttonView, isChecked) ->
                PetOverlayService.setActionDockEnabled(this, isChecked));

        Switch bubbleToggle = findViewById(R.id.toggle_bubble);
        bubbleToggle.setChecked(PetOverlayService.isBubbleEnabled(this));
        bubbleToggle.setOnCheckedChangeListener((buttonView, isChecked) ->
                PetOverlayService.setBubbleEnabled(this, isChecked));

        renderStandard.setOnClickListener(v -> selectRenderMode(false));
        renderEnhanced.setOnClickListener(v -> selectRenderMode(true));
        refreshRenderModeButtons(PetOverlayService.isEnhancedRendering(this));
        TextView[] caps = {findViewById(R.id.fps_30), findViewById(R.id.fps_60), findViewById(R.id.fps_120)};
        int[] rates = {30, 60, 120};
        int currentCap = PetOverlayService.getFrameRateCap(this);
        for (int i = 0; i < caps.length; i++) {
            int fps = rates[i];
            caps[i].setText(getString(R.string.fps_option, fps));
            styleChip(caps[i], fps == currentCap);
            caps[i].setOnClickListener(v -> {
                PetOverlayService.setFrameRateCap(this, fps);
                for (TextView cap : caps) styleChip(cap, cap == v);
            });
        }

        voiceTalkButton.setOnClickListener(v -> toggleVoiceTalk());
        sendOrStopButton.setOnClickListener(v -> onSendOrStopClicked());
        chatInput.setOnEditorActionListener((v, actionId, event) -> {
            if (actionId == EditorInfo.IME_ACTION_SEND) {
                sendTypedMessage();
                return true;
            }
            return false;
        });
    }

    @Override
    protected void onStart() {
        super.onStart();
        LocalOllamaManager.get(this).onMainActivityActive(true);
        PetOverlayService.observeStatus(overlayStatusChanged);
        EllenConversationManager.get(this).addListener(conversationListener);
    }

    @Override
    protected void onResume() {
        super.onResume();
        refreshOverlayControls();
        refreshLlmBadge();
    }

    @Override
    protected void onStop() {
        PetOverlayService.removeStatusObserver(overlayStatusChanged);
        EllenConversationManager.get(this).removeListener(conversationListener);
        super.onStop();
    }

    @Override
    protected void onDestroy() {
        recorder.stop();
        imageExecutor.shutdownNow();
        if (!isChangingConfigurations()) {
            LocalOllamaManager.get(this).onMainActivityActive(false);
        }
        super.onDestroy();
    }

    private void openSettings(int initialTab) {
        Intent intent = new Intent(this, SettingsDebugActivity.class);
        intent.putExtra(SettingsDebugActivity.EXTRA_INITIAL_TAB, initialTab);
        startActivity(intent);
    }

    private void refreshLlmBadge() {
        EllenLlmConfig cfg = EllenLlmConfig.load(this);
        llmBadge.setText(cfg.shortBadgeLabel());
        if (cfg.isReady()) {
            llmBadge.setBackgroundResource(R.drawable.bg_badge_ice);
            llmBadge.setTextColor(Color.parseColor("#7DD3FC"));
        } else {
            llmBadge.setBackgroundResource(R.drawable.bg_badge_soft);
            llmBadge.setTextColor(Color.parseColor("#FF8FA3"));
        }
    }

    private void refreshOverlayControls() {
        if (!Settings.canDrawOverlays(this)) {
            status.setText(R.string.permission_needed);
            togglePet.setText(R.string.allow_overlay);
        } else {
            status.setText(PetOverlayService.status());
            togglePet.setText(PetOverlayService.isShowing() ? R.string.hide_pet : R.string.show_pet);
        }
    }

    private void selectAppearance(PetOverlayService.Appearance next) {
        if (next.equals(appearance)) return;
        PetOverlayService.setAppearance(this, next);
        refreshAppearance(next);
    }

    private void refreshAppearance(PetOverlayService.Appearance next) {
        appearance = next;
        styleChip(schoolOutfit, !appearance.maid());
        styleChip(maidOutfit, appearance.maid());
        styleChip(standingPose, !appearance.seated());
        styleChip(seatedPose, appearance.seated());
        watermelonHelmet.setChecked(appearance.helmet());
    }

    private void selectRenderMode(boolean enhanced) {
        PetOverlayService.setEnhancedRendering(this, enhanced);
        refreshRenderModeButtons(enhanced);
    }

    private void refreshRenderModeButtons(boolean enhanced) {
        styleChip(renderStandard, !enhanced);
        styleChip(renderEnhanced, enhanced);
    }

    private static void styleChip(TextView chip, boolean active) {
        chip.setSelected(active);
        chip.setBackgroundResource(active ? R.drawable.bg_chip_active : R.drawable.bg_chip_inactive);
        chip.setTextColor(Color.parseColor(active ? "#2B141D" : "#B8A8BE"));
        chip.setTypeface(null, active ? Typeface.BOLD : Typeface.NORMAL);
    }

    private void refreshComposerButton() {
        if (conversationBusy) {
            sendOrStopIcon.setImageResource(R.drawable.ic_stop);
            sendOrStopButton.setBackgroundResource(R.drawable.bg_pill_listening);
        } else {
            sendOrStopIcon.setImageResource(R.drawable.ic_send);
            sendOrStopButton.setBackgroundResource(R.drawable.bg_pill_secondary);
        }
    }

    private void onSendOrStopClicked() {
        if (conversationBusy || recorder.isRecording()) {
            recorder.stop();
            refreshTalkButton(false);
            EllenConversationManager.get(this).cancelActive();
            return;
        }
        sendTypedMessage();
    }

    private void sendTypedMessage() {
        String text = chatInput.getText() != null ? chatInput.getText().toString().trim() : "";
        EllenImageUtils.CompressedImage img = pendingImage;
        if (text.isEmpty() && img == null) {
            return;
        }
        chatInput.setText("");
        clearPendingImage();
        EllenConversationManager.get(this).sendUserMessage(text, "文字", true, img);
    }

    private void showImagePickerDialog() {
        String[] choices = {"拍照给艾莲看", "从相册选择图片"};
        new AlertDialog.Builder(this, android.R.style.Theme_Material_Dialog_Alert)
                .setTitle("发图片给艾莲（自动压缩后传给 LLM）")
                .setItems(choices, (dialog, which) -> {
                    if (which == 0) {
                        launchCameraCapture();
                    } else {
                        launchGalleryPicker();
                    }
                })
                .show();
    }

    private void launchGalleryPicker() {
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.setType("image/*");
        try {
            startActivityForResult(intent, REQUEST_PICK_IMAGE);
        } catch (ActivityNotFoundException | SecurityException e) {
            showLiveStatus("无法打开系统相册");
        }
    }

    private void launchCameraCapture() {
        if (checkSelfPermission(Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(new String[] {Manifest.permission.CAMERA}, REQUEST_CAMERA_PERMISSION);
            return;
        }
        try {
            pendingCameraUri = EllenPhotoProvider.createCaptureUri(this);
            Intent intent = new Intent(MediaStore.ACTION_IMAGE_CAPTURE);
            intent.putExtra(MediaStore.EXTRA_OUTPUT, pendingCameraUri);
            intent.addFlags(Intent.FLAG_GRANT_WRITE_URI_PERMISSION | Intent.FLAG_GRANT_READ_URI_PERMISSION);
            startActivityForResult(intent, REQUEST_TAKE_PHOTO);
        } catch (Exception e) {
            showLiveStatus("无法启动相机：" + e.getMessage());
        }
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (resultCode != RESULT_OK) {
            return;
        }
        Uri targetUri = null;
        if (requestCode == REQUEST_PICK_IMAGE && data != null) {
            targetUri = data.getData();
        } else if (requestCode == REQUEST_TAKE_PHOTO) {
            targetUri = pendingCameraUri;
        }
        if (targetUri == null) {
            return;
        }
        final Uri uriToCompress = targetUri;
        showLiveStatus("正在压缩图片…");
        imageExecutor.execute(() -> {
            try {
                EllenImageUtils.CompressedImage compressed = EllenImageUtils.compressFromUri(this, uriToCompress);
                runOnUiThread(() -> {
                    pendingImage = compressed;
                    imagePreviewThumb.setImageBitmap(compressed.preview);
                    imagePreviewInfo.setText(compressed.summary() + " · 点发送或说话即可发给艾莲");
                    imagePreviewBar.setVisibility(View.VISIBLE);
                    showLiveStatus("图片已压缩（" + compressed.summary() + "）");
                });
            } catch (Exception e) {
                runOnUiThread(() -> showLiveStatus("图片处理失败：" + e.getMessage()));
            }
        });
    }

    private void clearPendingImage() {
        pendingImage = null;
        imagePreviewThumb.setImageDrawable(null);
        imagePreviewBar.setVisibility(View.GONE);
    }

    private void toggleVoiceTalk() {
        if (recorder.isRecording()) {
            recorder.stop();
            refreshTalkButton(false);
            showLiveStatus("正在识别语音…");
            return;
        }
        if (checkSelfPermission(Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(new String[] {Manifest.permission.RECORD_AUDIO}, REQUEST_RECORD_AUDIO);
            return;
        }
        OfflineVoiceEngine engine = OfflineVoiceEngine.get(this);
        if (!engine.inspectModels().sttReady) {
            showLiveStatus("未检测到离线 STT 模型，请在「设置 → 调试台」查看模型目录");
            return;
        }
        EllenConversationManager.get(this).cancelActiveSilently();
        refreshTalkButton(true);
        showLiveStatus("正在聆听…（说完自动停，或再点一次停止）");

        recorder.start(true, new VoiceRecorder.Listener() {
            @Override
            public void onLevel(float normalizedRms) {}

            @Override
            public void onFinished(float[] samples16k, boolean hasSpeech) {
                runOnUiThread(() -> {
                    refreshTalkButton(false);
                    if (!hasSpeech || samples16k.length < VoiceRecorder.SAMPLE_RATE / 4) {
                        showLiveStatus("没有听到明显语音");
                        return;
                    }
                    showLiveStatus("离线语音识别中…");
                    engine.transcribeAsync(samples16k, new OfflineVoiceEngine.TranscribeCallback() {
                        @Override
                        public void onResult(String text, long elapsedMs) {
                            if (text == null || text.trim().isEmpty()) {
                                showLiveStatus("没听清，再说一次吧");
                                return;
                            }
                            EllenImageUtils.CompressedImage img = pendingImage;
                            clearPendingImage();
                            EllenConversationManager.get(MainActivity.this)
                                    .sendUserMessage(text, "语音 · " + elapsedMs + "ms", true, img);
                        }

                        @Override
                        public void onError(String error) {
                            showLiveStatus(error);
                        }
                    });
                });
            }

            @Override
            public void onError(String message) {
                runOnUiThread(() -> {
                    refreshTalkButton(false);
                    showLiveStatus(message);
                });
            }
        });
    }

    private void refreshTalkButton(boolean listening) {
        voiceTalkButton.setBackgroundResource(listening ? R.drawable.bg_pill_listening : R.drawable.bg_pill_primary);
        voiceTalkLabel.setText(listening ? R.string.voice_listening : R.string.voice_talk);
        voiceTalkLabel.setTextColor(Color.parseColor(listening ? "#FAF5F8" : "#2B141D"));
    }

    private void showLiveStatus(String text) {
        if (text == null || text.isEmpty()) {
            voiceLiveStatus.setVisibility(View.GONE);
        } else {
            voiceLiveStatus.setVisibility(View.VISIBLE);
            voiceLiveStatus.setText(text);
        }
    }

    private void renderChatMessages(List<EllenConversationManager.ChatEntry> messages) {
        chatContainer.removeAllViews();
        float d = getResources().getDisplayMetrics().density;
        int dp4 = Math.round(4 * d);
        int dp8 = Math.round(8 * d);
        int dp10 = Math.round(10 * d);
        int dp12 = Math.round(12 * d);
        int dp40 = Math.round(40 * d);
        int maxBubbleTextWidth = Math.round(getResources().getDisplayMetrics().widthPixels * 0.72f);

        for (EllenConversationManager.ChatEntry entry : messages) {
            LinearLayout row = new LinearLayout(this);
            row.setOrientation(LinearLayout.VERTICAL);
            LinearLayout.LayoutParams rowLp = new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
            rowLp.bottomMargin = dp10;
            row.setLayoutParams(rowLp);
            row.setGravity(entry.isUser ? Gravity.END : Gravity.START);

            LinearLayout bubble = new LinearLayout(this);
            bubble.setOrientation(LinearLayout.VERTICAL);
            bubble.setBackgroundResource(entry.isUser ? R.drawable.bg_bubble_user : R.drawable.bg_bubble_ellen);
            bubble.setPadding(dp12, dp8, dp12, dp8);
            LinearLayout.LayoutParams bubbleLp = new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
            if (entry.isUser) {
                bubbleLp.leftMargin = dp40;
            } else {
                bubbleLp.rightMargin = dp40;
            }
            bubble.setLayoutParams(bubbleLp);

            if (!entry.isUser) {
                LinearLayout header = new LinearLayout(this);
                header.setOrientation(LinearLayout.HORIZONTAL);
                header.setGravity(Gravity.CENTER_VERTICAL);

                TextView emoTag = new TextView(this);
                emoTag.setText(EllenReplyParser.emotionLabelZh(entry.emotion));
                emoTag.setTextSize(10f);
                emoTag.setTextColor(Color.parseColor("#FF8FA3"));
                emoTag.setBackgroundResource(R.drawable.bg_badge_soft);
                emoTag.setPadding(Math.round(6 * d), Math.round(1 * d), Math.round(6 * d), Math.round(1 * d));
                header.addView(emoTag);

                if (entry.meta != null && !entry.meta.isEmpty()) {
                    TextView meta = new TextView(this);
                    meta.setText(entry.meta);
                    meta.setTextSize(10f);
                    meta.setTextColor(Color.parseColor("#8A7A93"));
                    LinearLayout.LayoutParams mlp = new LinearLayout.LayoutParams(
                            LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
                    mlp.leftMargin = dp8;
                    meta.setLayoutParams(mlp);
                    header.addView(meta);
                }

                LinearLayout.LayoutParams hlp = new LinearLayout.LayoutParams(
                        LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
                hlp.bottomMargin = dp4;
                header.setLayoutParams(hlp);
                bubble.addView(header);
            }

            if (entry.imageThumb != null) {
                ImageView thumb = new ImageView(this);
                thumb.setImageBitmap(entry.imageThumb);
                thumb.setAdjustViewBounds(true);
                thumb.setMaxWidth(Math.round(190 * d));
                thumb.setMaxHeight(Math.round(190 * d));
                thumb.setScaleType(ImageView.ScaleType.FIT_CENTER);
                thumb.setOutlineProvider(new ViewOutlineProvider() {
                    @Override
                    public void getOutline(View view, Outline outline) {
                        outline.setRoundRect(0, 0, view.getWidth(), view.getHeight(), Math.round(10 * d));
                    }
                });
                thumb.setClipToOutline(true);
                LinearLayout.LayoutParams tlp = new LinearLayout.LayoutParams(
                        LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
                tlp.bottomMargin = dp8;
                thumb.setLayoutParams(tlp);
                bubble.addView(thumb);
            }

            TextView body = new TextView(this);
            body.setText(entry.text);
            body.setTextSize(14f);
            body.setMaxWidth(maxBubbleTextWidth);
            body.setLineSpacing(Math.round(3 * d), 1.0f);
            body.setTextColor(Color.parseColor("#FAF5F8"));
            body.setLayoutParams(new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT));
            bubble.addView(body);

            if (entry.isUser && entry.meta != null && !entry.meta.isEmpty()) {
                TextView meta = new TextView(this);
                meta.setText(entry.meta);
                meta.setTextSize(10f);
                meta.setTextColor(Color.parseColor("#B8A8BE"));
                LinearLayout.LayoutParams mlp = new LinearLayout.LayoutParams(
                        LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
                mlp.topMargin = dp4;
                mlp.gravity = Gravity.END;
                meta.setLayoutParams(mlp);
                bubble.addView(meta);
            }

            row.addView(bubble);
            chatContainer.addView(row);
        }

        chatScroll.post(() -> chatScroll.fullScroll(View.FOCUS_DOWN));
    }

    private void toggleOverlay() {
        if (!Settings.canDrawOverlays(this)) {
            Intent settings = new Intent(
                    Settings.ACTION_MANAGE_OVERLAY_PERMISSION,
                    Uri.parse("package:" + getPackageName()));
            try {
                startActivity(settings);
            } catch (ActivityNotFoundException | SecurityException unavailable) {
                try {
                    startActivity(new Intent(Settings.ACTION_MANAGE_OVERLAY_PERMISSION));
                } catch (ActivityNotFoundException | SecurityException fallbackFailed) {
                    status.setText(R.string.overlay_failed);
                }
            }
            return;
        }

        if (PetOverlayService.isShowing()) {
            stopService(new Intent(this, PetOverlayService.class));
            return;
        }

        if (Build.VERSION.SDK_INT >= 33
                && checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS)
                        != PackageManager.PERMISSION_GRANTED
                && !getPreferences(MODE_PRIVATE).getBoolean(NOTIFICATION_PROMPTED, false)) {
            getPreferences(MODE_PRIVATE).edit().putBoolean(NOTIFICATION_PROMPTED, true).apply();
            requestPermissions(
                    new String[] {Manifest.permission.POST_NOTIFICATIONS}, REQUEST_NOTIFICATIONS);
            return;
        }
        showOverlay();
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] results) {
        super.onRequestPermissionsResult(requestCode, permissions, results);
        if (requestCode == REQUEST_NOTIFICATIONS && Settings.canDrawOverlays(this)) {
            showOverlay();
        } else if (requestCode == REQUEST_RECORD_AUDIO
                && results.length > 0 && results[0] == PackageManager.PERMISSION_GRANTED) {
            toggleVoiceTalk();
        } else if (requestCode == REQUEST_CAMERA_PERMISSION
                && results.length > 0 && results[0] == PackageManager.PERMISSION_GRANTED) {
            launchCameraCapture();
        }
    }

    private void showOverlay() {
        try {
            startForegroundService(new Intent(this, PetOverlayService.class));
        } catch (IllegalStateException | SecurityException startFailed) {
            status.setText(R.string.overlay_failed);
        }
    }
}
