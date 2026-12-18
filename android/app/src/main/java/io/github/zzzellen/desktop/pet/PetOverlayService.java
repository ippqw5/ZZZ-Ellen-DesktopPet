package io.github.zzzellen.desktop.pet;

import android.Manifest;
import android.app.Dialog;
import android.app.AppOpsManager;
import android.app.KeyguardManager;
import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.content.pm.ServiceInfo;
import android.content.res.Configuration;
import android.graphics.Color;
import android.graphics.Insets;
import android.graphics.PixelFormat;
import android.graphics.Point;
import android.hardware.display.DisplayManager;
import android.hardware.input.InputManager;
import android.os.Build;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.PowerManager;
import android.provider.Settings;
import android.graphics.drawable.ColorDrawable;
import android.graphics.drawable.InsetDrawable;
import android.text.TextUtils;
import android.util.Log;
import android.view.Display;
import android.view.Gravity;
import android.view.HapticFeedbackConstants;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewConfiguration;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowManager;
import android.view.WindowMetrics;
import android.view.inputmethod.EditorInfo;
import android.widget.EditText;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.util.List;

public final class PetOverlayService extends Service {
    private static final String STOP = "io.github.zzzellen.desktop.pet.STOP";
    private static final String VOICE_LISTEN = "io.github.zzzellen.desktop.pet.VOICE_LISTEN";
    private static final String CHANNEL_ID = "pet_overlay";
    private static final int NOTIFICATION_ID = 1;
    private static final String POSITION_X = "position_x";
    private static final String POSITION_Y = "position_y";
    private static final String SCALE = "scale";
    static final String PREFS_NAME = "overlay";
    static final String VOICE_ENABLED = "voice_enabled";
    static final String ENHANCED_RENDERING = "enhanced_rendering";
    private static final String FRAME_RATE_CAP = "frame_rate_cap";
    static final String ACTION_DOCK_ENABLED = "action_dock_enabled";
    private static final String BUBBLE_ENABLED = "bubble_enabled";
    private static final String MAID_OUTFIT = "maid_outfit";
    private static final String WATERMELON_HELMET = "watermelon_helmet";
    private static final String SEATED = "seated";
    private static final float BASE_HEIGHT_DP = 240f;
    private static final float ASPECT = 0.6f;
    private static final float MIN_SCALE = 0.55f;
    private static final float MAX_SCALE = 2.0f;
    private static final float MAX_HEIGHT_FRACTION = 0.85f;
    private static final float MAX_WIDTH_FRACTION = 0.95f;
    private static final int DOCK_BUTTON_DP = 30;
    private static final int DOCK_GAP_DP = 6;
    private static final long LONG_PRESS_VOICE_MS = 450L;
    private static final long BUBBLE_AUTO_HIDE_MS = 4800L;
    private static final String TAG = "EllenOverlay";

    private static int status = R.string.pet_hidden;
    private static Runnable statusObserver;
    private static PetOverlayService activeInstance;
    private static volatile boolean dynamicSpeaking;
    private static volatile String activeMotion = "auto";

    private final VoiceRecorder overlayRecorder = new VoiceRecorder();

    private SharedPreferences preferences;
    private AppOpsManager appOps;
    private boolean watchingOverlayOp;
    private boolean screenReceiverRegistered;
    private KeyguardManager keyguard;
    private PowerManager power;
    private WindowManager windows;
    private WindowManager.LayoutParams params;
    private PetWebView pet;
    private TextView bubbleView;
    private WindowManager.LayoutParams bubbleParams;
    private LinearLayout actionDock;
    private WindowManager.LayoutParams dockParams;
    private Dialog inputDialog;
    private PetVoicePlayer voice;
    private boolean dragVoiceTriggered;
    private boolean longPressTriggered;
    private int maxX;
    private int maxY;
    private int baseHeight;
    private int touchSlop;
    private float density;
    private float scale = 1.0f;
    private float originX;
    private float originY;
    private int originWindowX;
    private int originWindowY;
    private boolean dragging;
    private boolean pinching;
    private int pinchPointer0 = MotionEvent.INVALID_POINTER_ID;
    private int pinchPointer1 = MotionEvent.INVALID_POINTER_ID;
    private enum Gesture { UNDECIDED, ZOOM, ORBIT }
    private Gesture gesture;
    private boolean twoFingerGesture;
    private float yaw, pitch;
    private float startYaw, startPitch;
    private float pinchStartSpan;
    private float pinchStartScale;
    private float pinchStartMidX;
    private float pinchStartMidY;
    private float pinchStartCenterX;
    private float pinchStartCenterY;

    private final Handler mainHandler = new Handler(Looper.getMainLooper());
    private final Runnable hideBubbleRunnable = this::hideFloatingBubble;
    private final Runnable longPressVoiceRunnable = () -> {
        if (pet == null || dragging || pinching) {
            return;
        }
        longPressTriggered = true;
        pet.performHapticFeedback(HapticFeedbackConstants.LONG_PRESS);
        triggerOverlayVoiceListen();
    };
    private final EllenConversationManager.Listener overlayChatListener = new EllenConversationManager.Listener() {
        @Override
        public void onMessagesChanged(List<EllenConversationManager.ChatEntry> messages) {
            if (pet == null || messages == null || messages.isEmpty()) {
                return;
            }
            EllenConversationManager.ChatEntry last = messages.get(messages.size() - 1);
            if (!last.isUser && last.text != null && !last.text.isEmpty() && !"…".equals(last.text)) {
                String emo = EllenReplyParser.emotionLabelZh(last.emotion);
                showFloatingBubble("[" + emo + "] " + last.text, false);
            }
        }

        @Override
        public void onStateChanged(boolean busy, String statusText, String currentEmotion) {
            if (pet == null) {
                return;
            }
            if (busy && statusText != null
                    && (statusText.contains("思考") || statusText.contains("看图")
                            || statusText.contains("看屏") || statusText.contains("截屏"))) {
                showFloatingBubble(statusText, false);
            } else if (!busy && bubbleView != null && bubbleView.getVisibility() == View.VISIBLE) {
                scheduleBubbleHide(BUBBLE_AUTO_HIDE_MS);
            }
        }
    };
    private final AppOpsManager.OnOpChangedListener overlayPermissionWatcher =
            (op, packageName) -> mainHandler.post(() -> {
                if (!Settings.canDrawOverlays(this)) {
                    stopSelf();
                }
            });

    private final BroadcastReceiver screenStateReceiver = new BroadcastReceiver() {
        @Override
        public void onReceive(Context context, Intent intent) {
            if (pet != null) {
                boolean paused = Intent.ACTION_SCREEN_OFF.equals(intent.getAction()) || !canShowPet();
                pet.setPetPaused(paused);
                if (paused && voice != null) {
                    voice.stop();
                }
                if (paused && inputDialog != null) {
                    try {
                        inputDialog.dismiss();
                    } catch (IllegalArgumentException ignored) {
                    }
                }
            }
        }
    };

    static boolean isVoiceEnabled(Context context) {
        return context.getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
                .getBoolean(VOICE_ENABLED, true);
    }

    static void setVoiceEnabled(Context context, boolean enabled) {
        context.getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
                .edit()
                .putBoolean(VOICE_ENABLED, enabled)
                .apply();
        PetOverlayService instance = activeInstance;
        if (instance != null && instance.voice != null) {
            instance.voice.setEnabled(enabled);
        }
    }

    static boolean isEnhancedRendering(Context context) {
        return context.getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
                .getBoolean(ENHANCED_RENDERING, true);
    }

    record Appearance(boolean maid, boolean helmet, boolean seated) {}

    static Appearance getAppearance(Context context) {
        SharedPreferences prefs = context.getSharedPreferences(PREFS_NAME, MODE_PRIVATE);
        return new Appearance(prefs.getBoolean(MAID_OUTFIT, false),
                prefs.getBoolean(WATERMELON_HELMET, false), prefs.getBoolean(SEATED, false));
    }

    static void setAppearance(Context context, Appearance appearance) {
        context.getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit()
                .putBoolean(MAID_OUTFIT, appearance.maid())
                .putBoolean(WATERMELON_HELMET, appearance.helmet())
                .putBoolean(SEATED, appearance.seated())
                .apply();
        PetOverlayService instance = activeInstance;
        if (instance != null && instance.pet != null) {
            instance.pet.setAppearance(appearance);
        }
    }

    static boolean isActionDockEnabled(Context context) {
        return context.getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
                .getBoolean(ACTION_DOCK_ENABLED, true);
    }

    static boolean isBubbleEnabled(Context context) {
        return context.getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
                .getBoolean(BUBBLE_ENABLED, true);
    }

    static void setBubbleEnabled(Context context, boolean enabled) {
        context.getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
                .edit()
                .putBoolean(BUBBLE_ENABLED, enabled)
                .apply();
        PetOverlayService instance = activeInstance;
        if (!enabled && instance != null) {
            instance.hideFloatingBubble();
        }
    }

    static void setActionDockEnabled(Context context, boolean enabled) {
        context.getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
                .edit()
                .putBoolean(ACTION_DOCK_ENABLED, enabled)
                .apply();
        PetOverlayService instance = activeInstance;
        if (instance != null) {
            instance.mainHandler.post(() -> {
                instance.setActionDockVisible(enabled);
                if (enabled) {
                    instance.positionActionDock();
                }
            });
        }
    }

    static int getFrameRateCap(Context context) {
        return context.getSharedPreferences(PREFS_NAME, MODE_PRIVATE).getInt(FRAME_RATE_CAP, 30);
    }

    static void setFrameRateCap(Context context, int fps) {
        context.getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit().putInt(FRAME_RATE_CAP, fps).apply();
        PetOverlayService instance = activeInstance;
        if (instance != null && instance.pet != null) {
            instance.applyFrameRateCap(fps);
            instance.updatePetLayout();
        }
    }

    private void updatePetLayout() {
        if (pet == null || params == null || windows == null || !pet.isAttachedToWindow()) {
            return;
        }
        try {
            windows.updateViewLayout(pet, params);
        } catch (IllegalArgumentException | WindowManager.BadTokenException ignored) {
        }
    }

    private void applyFrameRateCap(int fps) {
        params.preferredRefreshRate = fps == 120 ? 120f : 0f;
        pet.setFrameRateCap(fps);
    }

    static void setEnhancedRendering(Context context, boolean enhanced) {
        context.getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
                .edit()
                .putBoolean(ENHANCED_RENDERING, enhanced)
                .apply();
        PetOverlayService instance = activeInstance;
        if (instance != null && instance.pet != null) {
            instance.pet.setEnhancedRendering(enhanced);
        }
    }

    static String currentMotion() {
        return activeMotion;
    }

    static void applyMotion(String motion) {
        if (motion == null || motion.isEmpty()) {
            return;
        }
        String normalized = motion.toLowerCase();
        if ("stand".equals(normalized) || "standing".equals(normalized)) {
            normalized = "campus";
        }
        if (!normalized.matches("auto|campus|relaxed|thinking|curious")) {
            return;
        }
        activeMotion = normalized;
        final String target = normalized;
        PetOverlayService instance = activeInstance;
        if (instance == null) {
            return;
        }
        instance.mainHandler.post(() -> {
            if (instance.pet != null) {
                instance.pet.setMotion(target);
            }
        });
    }

    static void hideFloatingBubbleNow() {
        PetOverlayService instance = activeInstance;
        if (instance == null) {
            return;
        }
        instance.mainHandler.post(instance::hideFloatingBubble);
    }

    static void setActionDockVisibleNow(boolean visible) {
        PetOverlayService instance = activeInstance;
        if (instance == null) {
            return;
        }
        instance.mainHandler.post(() -> instance.setActionDockVisible(visible));
    }

    static void showFloatingBubbleText(String text, boolean autoHide) {
        PetOverlayService instance = activeInstance;
        if (instance == null) {
            return;
        }
        instance.mainHandler.post(() -> instance.showFloatingBubble(text, autoHide));
    }

    static void startDynamicLipSync(int[] frames) {
        dynamicSpeaking = true;
        PetOverlayService instance = activeInstance;
        if (instance == null) {
            return;
        }
        instance.mainHandler.post(() -> {
            if (instance.voice != null) {
                instance.voice.stop();
            }
            if (instance.pet != null && frames != null && frames.length >= 5) {
                instance.pet.startLipSyncFrames(frames);
            }
        });
    }

    static void stopDynamicLipSync() {
        dynamicSpeaking = false;
        PetOverlayService instance = activeInstance;
        if (instance == null) {
            return;
        }
        instance.mainHandler.post(() -> {
            if (instance.pet != null) {
                instance.pet.stopLipSync();
            }
        });
    }

    static int status() {
        return status;
    }

    static boolean isShowing() {
        return status == R.string.pet_visible;
    }

    // Read on the UI thread by the debug benchmark so it samples the live overlay window.
    static PetWebView activeWindow() {
        PetOverlayService instance = activeInstance;
        return instance != null ? instance.pet : null;
    }

    static void observeStatus(Runnable observer) {
        statusObserver = observer;
    }

    static void removeStatusObserver(Runnable observer) {
        if (statusObserver == observer) {
            statusObserver = null;
        }
    }

    private static void updateStatus(int message) {
        status = message;
        if (statusObserver != null) {
            statusObserver.run();
        }
    }

    @Override
    public void onCreate() {
        super.onCreate();
        activeInstance = this;
        preferences = getSharedPreferences(PREFS_NAME, MODE_PRIVATE);
        voice = new PetVoicePlayer(this,
                voiceId -> {
                    if (pet != null) {
                        pet.startLipSync(voiceId);
                    }
                },
                () -> {
                    if (pet != null) {
                        pet.stopLipSync();
                    }
                });
        voice.setEnabled(preferences.getBoolean(VOICE_ENABLED, true));
        keyguard = getSystemService(KeyguardManager.class);
        power = getSystemService(PowerManager.class);
        appOps = getSystemService(AppOpsManager.class);
        if (appOps != null) {
            try {
                appOps.startWatchingMode(AppOpsManager.OPSTR_SYSTEM_ALERT_WINDOW, getPackageName(),
                        overlayPermissionWatcher);
                watchingOverlayOp = true;
            } catch (RuntimeException e) {
                Log.w(TAG, "Cannot watch overlay AppOps mode", e);
            }
        }

        IntentFilter screenEvents = new IntentFilter();
        screenEvents.addAction(Intent.ACTION_SCREEN_OFF);
        screenEvents.addAction(Intent.ACTION_SCREEN_ON);
        screenEvents.addAction(Intent.ACTION_USER_PRESENT);
        if (Build.VERSION.SDK_INT >= 33) {
            registerReceiver(screenStateReceiver, screenEvents, Context.RECEIVER_NOT_EXPORTED);
        } else {
            registerReceiver(screenStateReceiver, screenEvents);
        }
        screenReceiverRegistered = true;
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        if (intent != null && STOP.equals(intent.getAction())) {
            stopSelf();
            return START_NOT_STICKY;
        }
        if (intent != null && VOICE_LISTEN.equals(intent.getAction())) {
            triggerOverlayVoiceListen();
            return START_NOT_STICKY;
        }

        try {
            Notification notification = createNotification();
            if (Build.VERSION.SDK_INT >= 34) {
                int fgsType = ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE;
                if (checkSelfPermission(Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED) {
                    fgsType |= ServiceInfo.FOREGROUND_SERVICE_TYPE_MICROPHONE;
                }
                startForeground(NOTIFICATION_ID, notification, fgsType);
            } else {
                startForeground(NOTIFICATION_ID, notification);
            }
        } catch (IllegalStateException | SecurityException startFailed) {
            Log.e(TAG, "Cannot start overlay foreground service", startFailed);
            updateStatus(R.string.overlay_failed);
            stopSelf();
            return START_NOT_STICKY;
        }

        if (!Settings.canDrawOverlays(this)) {
            stopSelf();
        } else if (pet == null) {
            try {
                openOverlay();
                updateStatus(R.string.pet_visible);
            } catch (RuntimeException openFailed) {
                Log.e(TAG, "Cannot open the pet overlay", openFailed);
                closeOverlay();
                updateStatus(R.string.overlay_failed);
                stopSelf();
            }
        }
        return START_NOT_STICKY;
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }

    @Override
    public void onConfigurationChanged(Configuration config) {
        super.onConfigurationChanged(config);
        if (pet != null) {
            pet.post(() -> {
                if (pet != null) {
                    resizeOverlay();
                    updatePetLayout();
                    positionFloatingBubble();
                    positionActionDock();
                }
            });
        }
    }

    @Override
    public void onDestroy() {
        if (activeInstance == this) {
            activeInstance = null;
        }
        EllenConversationManager.get(this).removeListener(overlayChatListener);
        if (screenReceiverRegistered) {
            screenReceiverRegistered = false;
            try {
                unregisterReceiver(screenStateReceiver);
            } catch (IllegalArgumentException ignored) {
            }
        }
        if (watchingOverlayOp && appOps != null) {
            watchingOverlayOp = false;
            try {
                appOps.stopWatchingMode(overlayPermissionWatcher);
            } catch (RuntimeException ignored) {
            }
        }
        mainHandler.removeCallbacksAndMessages(null);
        if (voice != null) {
            voice.stop();
            voice = null;
        }
        overlayRecorder.stop();
        OfflineVoiceEngine.get(this).stopSpeaking();
        closeOverlay();
        stopForeground(STOP_FOREGROUND_REMOVE);
        if (isShowing()) {
            updateStatus(R.string.pet_hidden);
        }
        LocalOllamaManager.get(this).onOverlayDestroyed();
        super.onDestroy();
    }

    private Notification createNotification() {
        NotificationChannel channel = new NotificationChannel(CHANNEL_ID,
                getString(R.string.notification_channel), NotificationManager.IMPORTANCE_LOW);
        getSystemService(NotificationManager.class).createNotificationChannel(channel);

        Intent controls = new Intent(this, MainActivity.class)
                .addFlags(Intent.FLAG_ACTIVITY_CLEAR_TOP | Intent.FLAG_ACTIVITY_SINGLE_TOP);
        PendingIntent openControls = PendingIntent.getActivity(this, 0, controls, PendingIntent.FLAG_IMMUTABLE);
        Intent stop = new Intent(this, PetOverlayService.class).setAction(STOP);
        PendingIntent stopOverlay = PendingIntent.getService(this, 1, stop, PendingIntent.FLAG_IMMUTABLE);
        Intent talk = new Intent(this, PetOverlayService.class).setAction(VOICE_LISTEN);
        PendingIntent talkOverlay = PendingIntent.getService(this, 2, talk, PendingIntent.FLAG_IMMUTABLE);

        return new Notification.Builder(this, CHANNEL_ID)
                .setSmallIcon(R.drawable.ic_stat_pet)
                .setContentTitle(getString(R.string.notification_title))
                .setContentText(getString(R.string.notification_text))
                .setContentIntent(openControls)
                .addAction(new Notification.Action.Builder(
                        null, getString(R.string.voice_talk), talkOverlay).build())
                .addAction(new Notification.Action.Builder(
                        null, getString(R.string.hide_pet), stopOverlay).build())
                .setOngoing(true)
                .setShowWhen(false)
                .build();
    }

    private void triggerOverlayVoiceListen() {
        if (checkSelfPermission(Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED) {
            showFloatingBubble("需要麦克风权限，正在打开应用授权…", true);
            Intent open = new Intent(this, MainActivity.class)
                    .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_SINGLE_TOP);
            try {
                startActivity(open);
            } catch (RuntimeException e) {
                Log.w(TAG, "Cannot open MainActivity for mic permission", e);
            }
            return;
        }
        OfflineVoiceEngine engine = OfflineVoiceEngine.get(this);
        if (!engine.inspectModels().sttReady) {
            showFloatingBubble("未检测到离线语音模型", true);
            return;
        }
        if (overlayRecorder.isRecording()) {
            overlayRecorder.stop();
            showFloatingBubble("正在识别语音…", false);
            return;
        }
        EllenConversationManager.get(this).cancelActiveSilently();
        if (voice != null) {
            voice.stop();
        }
        showFloatingBubble("正在聆听…（说完自动停）", false);
        overlayRecorder.start(true, new VoiceRecorder.Listener() {
            @Override
            public void onLevel(float normalizedRms) {}

            @Override
            public void onFinished(float[] samples16k, boolean hasSpeech) {
                mainHandler.post(() -> {
                    if (!hasSpeech || samples16k.length < VoiceRecorder.SAMPLE_RATE / 4) {
                        showFloatingBubble("没听清，再长按我说一遍吧", true);
                        return;
                    }
                    showFloatingBubble("离线识别中…", false);
                    engine.transcribeAsync(samples16k, new OfflineVoiceEngine.TranscribeCallback() {
                        @Override
                        public void onResult(String text, long elapsedMs) {
                            if (text == null || text.trim().isEmpty()) {
                                showFloatingBubble("没听清，再说一遍吧", true);
                                return;
                            }
                            showFloatingBubble("“" + text + "”", false);
                            EllenConversationManager.get(PetOverlayService.this)
                                    .sendUserMessage(text, "长按语音 · " + elapsedMs + "ms", true);
                        }

                        @Override
                        public void onError(String error) {
                            Log.w(TAG, error);
                            showFloatingBubble(error, true);
                        }
                    });
                });
            }

            @Override
            public void onError(String message) {
                Log.w(TAG, message);
                mainHandler.post(() -> showFloatingBubble(message, true));
            }
        });
    }

    private boolean canShowPet() {
        return (power == null || power.isInteractive())
                && (keyguard == null || !keyguard.isKeyguardLocked());
    }

    private void openOverlay() {
        DisplayManager dm = getSystemService(DisplayManager.class);
        Display display = dm != null ? dm.getDisplay(Display.DEFAULT_DISPLAY) : null;
        Context windowContext = display != null ? createDisplayContext(display) : this;
        int overlayType = WindowManager.LayoutParams.TYPE_APPLICATION_OVERLAY;
        if (Build.VERSION.SDK_INT >= 30) {
            windowContext = windowContext.createWindowContext(overlayType, null);
        }
        windows = windowContext.getSystemService(WindowManager.class);
        density = windowContext.getResources().getDisplayMetrics().density;
        touchSlop = ViewConfiguration.get(windowContext).getScaledTouchSlop();

        params = new WindowManager.LayoutParams(overlayType,
                WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE
                        | WindowManager.LayoutParams.FLAG_HARDWARE_ACCELERATED,
                PixelFormat.TRANSLUCENT);
        params.gravity = Gravity.TOP | Gravity.LEFT;
        if (Build.VERSION.SDK_INT >= 30) {
            params.setFitInsetsTypes(safeInsetTypes());
            params.setFitInsetsIgnoringVisibility(true);
        }

        pet = new PetWebView(windowContext, this::rendererFailed, clipName -> {
            if (voice != null && !dynamicSpeaking && canShowPet() && !dragging && !pinching) {
                voice.react("idle." + clipName);
            }
        });
        pet.setOnTouchListener(this::moveOverlay);
        pet.setEnhancedRendering(preferences.getBoolean(ENHANCED_RENDERING, true));
        yaw = preferences.getFloat("camera_yaw", 0);
        pitch = preferences.getFloat("camera_pitch", 0);
        pet.setCamera(yaw, pitch);
        pet.setAppearance(getAppearance(this));
        pet.setMotion(activeMotion);
        pet.setPetPaused(!canShowPet());
        resizeOverlay();
        applyFrameRateCap(getFrameRateCap(this));
        windows.addView(pet, params);
        createFloatingBubble(windowContext, overlayType);
        createActionDock(windowContext, overlayType);
        EllenConversationManager.get(this).addListener(overlayChatListener);
        pet.loadPet();
    }

    private void createActionDock(Context windowContext, int overlayType) {
        LinearLayout dock = new LinearLayout(windowContext);
        dock.setOrientation(LinearLayout.VERTICAL);
        dock.setGravity(Gravity.CENTER_HORIZONTAL);

        addDockButton(dock, R.drawable.ic_screenshot, "截屏", this::triggerOverlayScreenshot);
        addDockButton(dock, R.drawable.ic_camera, "拍照", this::triggerOverlayPhotoPicker);
        addDockButton(dock, R.drawable.ic_keyboard, getString(R.string.action_dock_input),
                () -> showOverlayInput(windowContext, overlayType));

        dock.setVisibility(isActionDockEnabled(this) ? View.VISIBLE : View.GONE);

        WindowManager.LayoutParams lp = new WindowManager.LayoutParams(
                WindowManager.LayoutParams.WRAP_CONTENT,
                WindowManager.LayoutParams.WRAP_CONTENT,
                overlayType,
                WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE
                        | WindowManager.LayoutParams.FLAG_HARDWARE_ACCELERATED,
                PixelFormat.TRANSLUCENT);
        lp.gravity = Gravity.TOP | Gravity.LEFT;
        if (Build.VERSION.SDK_INT >= 30) {
            lp.setFitInsetsTypes(safeInsetTypes());
            lp.setFitInsetsIgnoringVisibility(true);
        }
        actionDock = dock;
        dockParams = lp;
        positionActionDock();
        windows.addView(actionDock, dockParams);
    }

    private void addDockButton(LinearLayout dock, int iconRes, String contentDesc, Runnable action) {
        Context ctx = dock.getContext();
        int size = Math.round(DOCK_BUTTON_DP * density);
        LinearLayout btn = new LinearLayout(ctx);
        btn.setOrientation(LinearLayout.VERTICAL);
        btn.setGravity(Gravity.CENTER);
        btn.setBackgroundResource(R.drawable.bg_overlay_action);
        btn.setClickable(true);
        btn.setFocusable(false);
        btn.setContentDescription(contentDesc);
        btn.setOnClickListener(v -> {
            v.performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY);
            action.run();
        });

        ImageView icon = new ImageView(ctx);
        int iconSize = Math.round(15 * density);
        icon.setImageResource(iconRes);
        icon.setLayoutParams(new LinearLayout.LayoutParams(iconSize, iconSize));
        btn.addView(icon);

        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(size, size);
        if (dock.getChildCount() > 0) {
            lp.topMargin = Math.round(DOCK_GAP_DP * density);
        }
        dock.addView(btn, lp);
    }

    private void positionActionDock() {
        if (actionDock == null || dockParams == null || params == null || windows == null) {
            return;
        }
        Point space = usableArea();
        int dockW = Math.round(DOCK_BUTTON_DP * density);
        int buttonCount = actionDock.getChildCount();
        int dockH = buttonCount * dockW + (buttonCount - 1) * Math.round(DOCK_GAP_DP * density);
        int margin = Math.round(6 * density);
        int preferredX = params.x + params.width - Math.round(6 * density);
        int dx = Math.max(margin, Math.min(Math.max(margin, space.x - dockW - margin), preferredX));
        int dy = params.y + (params.height - dockH) / 2;
        dy = Math.max(margin, Math.min(Math.max(margin, space.y - dockH - margin), dy));
        dockParams.x = dx;
        dockParams.y = dy;
        if (actionDock.isAttachedToWindow()) {
            try {
                windows.updateViewLayout(actionDock, dockParams);
            } catch (IllegalArgumentException ignored) {
            }
        }
    }

    private void setActionDockVisible(boolean visible) {
        if (actionDock != null) {
            boolean show = visible && isActionDockEnabled(this);
            actionDock.setVisibility(show ? View.VISIBLE : View.GONE);
        }
    }

    private void showOverlayInput(Context windowContext, int overlayType) {
        if (inputDialog != null || !canShowPet()) {
            return;
        }
        Dialog dialog = new Dialog(windowContext, android.R.style.Theme_Material_Dialog_NoActionBar);
        dialog.setContentView(R.layout.overlay_input);
        dialog.setCanceledOnTouchOutside(true);
        EditText input = dialog.findViewById(R.id.chat_input);
        dialog.findViewById(R.id.close_input).setOnClickListener(v -> dialog.dismiss());
        dialog.setOnDismissListener(d -> inputDialog = null);

        Runnable send = () -> {
            String text = input.getText().toString().trim();
            if (text.isEmpty()) {
                return;
            }
            dialog.dismiss();
            EllenConversationManager.get(this).sendUserMessage(text, "悬浮文字", true);
        };
        input.setOnEditorActionListener((v, actionId, event) -> {
            if (actionId == EditorInfo.IME_ACTION_SEND) {
                send.run();
                return true;
            }
            return false;
        });

        Window window = dialog.getWindow();
        window.setType(overlayType);
        int inset = Math.round(12 * density);
        window.setBackgroundDrawable(new InsetDrawable(new ColorDrawable(Color.TRANSPARENT), inset));
        window.setGravity(Gravity.BOTTOM);
        window.setDimAmount(0.25f);
        window.setLayout(WindowManager.LayoutParams.MATCH_PARENT, WindowManager.LayoutParams.WRAP_CONTENT);
        window.setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_STATE_ALWAYS_VISIBLE
                | WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE);
        input.requestFocus();
        try {
            dialog.show();
        } catch (RuntimeException e) {
            Log.w(TAG, "Cannot open overlay text input", e);
            showFloatingBubble(getString(R.string.overlay_input_failed), true);
            return;
        }
        inputDialog = dialog;
        dialog.findViewById(R.id.send_input).setOnClickListener(v -> send.run());
    }

    private void triggerOverlayScreenshot() {
        if (!EllenScreenService.isSupported()) {
            showFloatingBubble("当前系统低于 Android 11，不支持无障碍截屏", true);
            return;
        }
        if (!EllenLlmConfig.isScreenCaptureAllowed(this)) {
            showFloatingBubble("看屏幕开关未开启，正在打开设置…", true);
            openSettingsFromOverlay();
            return;
        }
        if (!EllenScreenService.isConnected()) {
            showFloatingBubble("请先开启「艾莲·乔（看屏幕截屏）」无障碍服务", true);
            openSettingsFromOverlay();
            return;
        }
        EllenConversationManager.get(this).cancelActiveSilently();
        if (voice != null) {
            voice.stop();
        }
        hideFloatingBubble();
        setActionDockVisible(false);
        mainHandler.postDelayed(() -> EllenScreenService.captureScreenAsync(new EllenScreenService.CaptureCallback() {
            @Override
            public void onCaptured(EllenImageUtils.CompressedImage image) {
                setActionDockVisible(true);
                showFloatingBubble("艾莲看屏幕中…", false);
                EllenConversationManager.get(PetOverlayService.this).sendScreenImage(
                        "帮我看看当前屏幕内容。", "悬浮截屏", true, image);
            }

            @Override
            public void onError(String message) {
                setActionDockVisible(true);
                showFloatingBubble("截屏失败：" + message, true);
            }
        }), 120L);
    }

    private void triggerOverlayPhotoPicker() {
        Intent intent = new Intent(this, OverlayMediaActivity.class)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_NO_ANIMATION);
        try {
            startActivity(intent);
        } catch (RuntimeException e) {
            Log.w(TAG, "Cannot open overlay media picker", e);
            showFloatingBubble("无法打开拍照/相册入口", true);
        }
    }

    private void openSettingsFromOverlay() {
        Intent intent = new Intent(this, SettingsDebugActivity.class)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_SINGLE_TOP);
        try {
            startActivity(intent);
        } catch (RuntimeException ignored) {
        }
    }

    private void createFloatingBubble(Context windowContext, int overlayType) {
        TextView tv = new TextView(windowContext);
        tv.setBackgroundResource(R.drawable.bg_bubble_ellen);
        tv.setTextColor(Color.parseColor("#FAF5F8"));
        tv.setTextSize(12.5f);
        tv.setMaxLines(4);
        tv.setEllipsize(TextUtils.TruncateAt.END);
        int padH = Math.round(12 * density);
        int padV = Math.round(7 * density);
        tv.setPadding(padH, padV, padH, padV);
        tv.setMaxWidth(Math.round(220 * density));
        tv.setVisibility(View.GONE);

        WindowManager.LayoutParams lp = new WindowManager.LayoutParams(
                WindowManager.LayoutParams.WRAP_CONTENT,
                WindowManager.LayoutParams.WRAP_CONTENT,
                overlayType,
                WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE
                        | WindowManager.LayoutParams.FLAG_NOT_TOUCHABLE
                        | WindowManager.LayoutParams.FLAG_HARDWARE_ACCELERATED,
                PixelFormat.TRANSLUCENT);
        lp.gravity = Gravity.TOP | Gravity.LEFT;
        if (Build.VERSION.SDK_INT >= 31) {
            InputManager inputManager = getSystemService(InputManager.class);
            float maxAlpha = inputManager != null
                    ? inputManager.getMaximumObscuringOpacityForTouch()
                    : 0.8f;
            lp.alpha = Math.min(1f, Math.max(0f, maxAlpha));
        }
        if (Build.VERSION.SDK_INT >= 30) {
            lp.setFitInsetsTypes(safeInsetTypes());
            lp.setFitInsetsIgnoringVisibility(true);
        }
        bubbleView = tv;
        bubbleParams = lp;
        positionFloatingBubble();
        windows.addView(bubbleView, bubbleParams);
    }

    private void positionFloatingBubble() {
        if (bubbleView == null || bubbleParams == null || params == null || windows == null) {
            return;
        }
        Point space = usableArea();
        int maxW = Math.round(220 * density);
        int estH = Math.round(54 * density);
        int bx = params.x + (params.width - maxW) / 2;
        bx = Math.max(Math.round(8 * density), Math.min(Math.max(0, space.x - maxW - Math.round(8 * density)), bx));
        int by = params.y - estH - Math.round(6 * density);
        if (by < Math.round(8 * density)) {
            by = Math.min(Math.max(0, space.y - estH), params.y + params.height + Math.round(6 * density));
        }
        bubbleParams.x = bx;
        bubbleParams.y = by;
        if (bubbleView.isAttachedToWindow()) {
            try {
                windows.updateViewLayout(bubbleView, bubbleParams);
            } catch (IllegalArgumentException ignored) {
            }
        }
    }

    private void showFloatingBubble(String text, boolean autoHide) {
        if (bubbleView == null || !isBubbleEnabled(this) || text == null || text.trim().isEmpty()) {
            return;
        }
        mainHandler.removeCallbacks(hideBubbleRunnable);
        bubbleView.setText(text.trim());
        bubbleView.setVisibility(View.VISIBLE);
        positionFloatingBubble();
        if (autoHide) {
            scheduleBubbleHide(BUBBLE_AUTO_HIDE_MS);
        }
    }

    private void scheduleBubbleHide(long delayMs) {
        mainHandler.removeCallbacks(hideBubbleRunnable);
        mainHandler.postDelayed(hideBubbleRunnable, delayMs);
    }

    private void hideFloatingBubble() {
        if (bubbleView != null) {
            bubbleView.setVisibility(View.GONE);
        }
    }

    private void resizeOverlay() {
        Point space = usableArea();
        density = pet.getResources().getDisplayMetrics().density;
        int defaultHeight = Math.min(Math.round(BASE_HEIGHT_DP * density), space.y / 2);
        baseHeight = Math.max(1, Math.min(defaultHeight, Math.round(space.x / ASPECT)));
        scale = clampScale(preferences.getFloat(SCALE, 1.0f));
        params.height = heightForScale(scale, space);
        params.width = Math.max(1, Math.round(params.height * ASPECT));
        scale = (float) params.height / baseHeight;
        maxX = Math.max(0, space.x - params.width);
        maxY = Math.max(0, space.y - params.height);
        params.x = Math.round(maxX * preferences.getFloat(POSITION_X, .82f));
        params.y = Math.round(maxY * preferences.getFloat(POSITION_Y, .9f));
    }

    private float clampScale(float value) {
        if (Float.isNaN(value) || Float.isInfinite(value)) {
            return 1.0f;
        }
        return Math.max(MIN_SCALE, Math.min(MAX_SCALE, value));
    }

    private int heightForScale(float targetScale, Point space) {
        int minHeight = Math.max(1, Math.round(baseHeight * MIN_SCALE));
        int maxByScreen = Math.min(
                Math.round(space.y * MAX_HEIGHT_FRACTION),
                Math.round(space.x * MAX_WIDTH_FRACTION / ASPECT));
        int maxHeight = Math.max(minHeight, Math.min(Math.round(baseHeight * MAX_SCALE), maxByScreen));
        int desired = Math.round(baseHeight * clampScale(targetScale));
        return Math.max(minHeight, Math.min(maxHeight, desired));
    }

    private Point usableArea() {
        if (Build.VERSION.SDK_INT >= 30) {
            WindowMetrics metrics = windows.getCurrentWindowMetrics();
            Insets safe = metrics.getWindowInsets().getInsetsIgnoringVisibility(safeInsetTypes());
            return new Point(metrics.getBounds().width() - safe.left - safe.right,
                    metrics.getBounds().height() - safe.top - safe.bottom);
        }

        Point size = new Point();
        windows.getDefaultDisplay().getSize(size);
        return size;
    }

    private static int safeInsetTypes() {
        return WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout();
    }

    private static float pointerRawX(MotionEvent event, int index) {
        if (Build.VERSION.SDK_INT >= 29) {
            return event.getRawX(index);
        }
        return event.getRawX() + event.getX(index) - event.getX(0);
    }

    private static float pointerRawY(MotionEvent event, int index) {
        if (Build.VERSION.SDK_INT >= 29) {
            return event.getRawY(index);
        }
        return event.getRawY() + event.getY(index) - event.getY(0);
    }

    private void beginPinch(MotionEvent event, int index0, int index1) {
        float x0 = pointerRawX(event, index0);
        float y0 = pointerRawY(event, index0);
        float x1 = pointerRawX(event, index1);
        float y1 = pointerRawY(event, index1);
        pinchPointer0 = event.getPointerId(index0);
        pinchPointer1 = event.getPointerId(index1);
        pinchStartSpan = Math.max((float) Math.hypot(x1 - x0, y1 - y0), 1f);
        pinchStartScale = scale;
        gesture = Gesture.UNDECIDED;
        twoFingerGesture = true;
        startYaw = yaw;
        startPitch = pitch;
        pinchStartMidX = (x0 + x1) * 0.5f;
        pinchStartMidY = (y0 + y1) * 0.5f;
        pinchStartCenterX = params.x + params.width * 0.5f;
        pinchStartCenterY = params.y + params.height * 0.5f;
        pinching = true;
        dragging = true;
    }

    private void updatePinch(MotionEvent event) {
        int i0 = event.findPointerIndex(pinchPointer0);
        int i1 = event.findPointerIndex(pinchPointer1);
        if (i0 < 0 || i1 < 0) {
            if (event.getPointerCount() >= 2) {
                beginPinch(event, 0, 1);
            }
            return;
        }

        float x0 = pointerRawX(event, i0);
        float y0 = pointerRawY(event, i0);
        float x1 = pointerRawX(event, i1);
        float y1 = pointerRawY(event, i1);
        float span = (float) Math.hypot(x1 - x0, y1 - y0);
        float midX = (x0 + x1) * 0.5f;
        float midY = (y0 + y1) * 0.5f;

        float dx = midX - pinchStartMidX;
        float dy = midY - pinchStartMidY;
        if (gesture == Gesture.UNDECIDED) {
            double travel = Math.hypot(dx, dy);
            float spread = Math.abs(span - pinchStartSpan);
            if (Math.max(travel, spread) < touchSlop) return;
            // Keep the first deliberate motion locked until a finger lifts.
            gesture = spread > travel ? Gesture.ZOOM : Gesture.ORBIT;
        }
        if (gesture == Gesture.ORBIT) {
            yaw = (startYaw - dx / density * 0.015f) % (float) (2 * Math.PI);
            pitch = Math.max(-0.45f, Math.min(0.85f, startPitch + dy / density * 0.009f));
            pet.setCamera(yaw, pitch);
            return;
        }

        Point space = usableArea();
        float targetScale = clampScale(pinchStartScale * (span / pinchStartSpan));
        int newHeight = heightForScale(targetScale, space);
        int newWidth = Math.max(1, Math.round(newHeight * ASPECT));
        int newMaxX = Math.max(0, space.x - newWidth);
        int newMaxY = Math.max(0, space.y - newHeight);
        float centerX = pinchStartCenterX + (midX - pinchStartMidX);
        float centerY = pinchStartCenterY + (midY - pinchStartMidY);
        int newX = Math.max(0, Math.min(newMaxX, Math.round(centerX - newWidth * 0.5f)));
        int newY = Math.max(0, Math.min(newMaxY, Math.round(centerY - newHeight * 0.5f)));

        if (newWidth != params.width || newHeight != params.height
                || newX != params.x || newY != params.y) {
            params.width = newWidth;
            params.height = newHeight;
            params.x = newX;
            params.y = newY;
            maxX = newMaxX;
            maxY = newMaxY;
            scale = (float) newHeight / Math.max(1, baseHeight);
            updatePetLayout();
            positionFloatingBubble();
            positionActionDock();
        }
    }

    private boolean moveOverlay(View view, MotionEvent event) {
        switch (event.getActionMasked()) {
            case MotionEvent.ACTION_DOWN -> {
                twoFingerGesture = false;
                originX = pointerRawX(event, 0);
                originY = pointerRawY(event, 0);
                originWindowX = params.x;
                originWindowY = params.y;
                dragging = false;
                dragVoiceTriggered = false;
                longPressTriggered = false;
                pinching = false;
                pinchPointer0 = MotionEvent.INVALID_POINTER_ID;
                pinchPointer1 = MotionEvent.INVALID_POINTER_ID;
                mainHandler.removeCallbacks(longPressVoiceRunnable);
                mainHandler.postDelayed(longPressVoiceRunnable, LONG_PRESS_VOICE_MS);
            }
            case MotionEvent.ACTION_POINTER_DOWN -> {
                mainHandler.removeCallbacks(longPressVoiceRunnable);
                if (!pinching && !longPressTriggered && event.getPointerCount() >= 2) {
                    pet.setPetHeld(false);
                    dragVoiceTriggered = false;
                    beginPinch(event, 0, 1);
                }
            }
            case MotionEvent.ACTION_MOVE -> {
                if (longPressTriggered) {
                    return true;
                }
                if (pinching && event.getPointerCount() >= 2) {
                    updatePinch(event);
                } else if (!twoFingerGesture && event.getPointerCount() == 1) {
                    int dx = Math.round(pointerRawX(event, 0) - originX);
                    int dy = Math.round(pointerRawY(event, 0) - originY);
                    boolean movedPastSlop = Math.hypot(dx, dy) > touchSlop;
                    if (movedPastSlop) {
                        mainHandler.removeCallbacks(longPressVoiceRunnable);
                    }
                    dragging = dragging || movedPastSlop;
                    if (dragging) {
                        pet.setPetHeld(true);
                        if (!dragVoiceTriggered) {
                            dragVoiceTriggered = true;
                            if (voice != null) {
                                voice.react("drag");
                            }
                        }
                        params.x = Math.max(0, Math.min(maxX, originWindowX + dx));
                        params.y = Math.max(0, Math.min(maxY, originWindowY + dy));
                        updatePetLayout();
                        positionFloatingBubble();
                        positionActionDock();
                    }
                }
            }
            case MotionEvent.ACTION_POINTER_UP -> {
                int liftedIndex = event.getActionIndex();
                int remaining = event.getPointerCount() - 1;
                if (pinching) {
                    if (remaining < 2) {
                        if (gesture == Gesture.UNDECIDED && event.getPointerCount() == 2
                                && event.getEventTime() - event.getDownTime() < 300) {
                            yaw = pitch = 0;
                            pet.setCamera(yaw, pitch);
                        }
                        int next = liftedIndex == 0 ? 1 : 0;
                        pinching = false;
                        pinchPointer0 = MotionEvent.INVALID_POINTER_ID;
                        pinchPointer1 = MotionEvent.INVALID_POINTER_ID;
                        originX = pointerRawX(event, next);
                        originY = pointerRawY(event, next);
                        originWindowX = params.x;
                        originWindowY = params.y;
                        saveOverlayState();
                    } else {
                        int liftedId = event.getPointerId(liftedIndex);
                        if (liftedId == pinchPointer0 || liftedId == pinchPointer1) {
                            int first = -1;
                            int second = -1;
                            for (int i = 0; i < event.getPointerCount(); i++) {
                                if (i == liftedIndex) {
                                    continue;
                                }
                                if (first < 0) {
                                    first = i;
                                } else {
                                    second = i;
                                    break;
                                }
                            }
                            if (first >= 0 && second >= 0) {
                                beginPinch(event, first, second);
                            }
                        }
                    }
                } else {
                    // Rebase to the remaining finger before accepting another move.
                    int next = liftedIndex == 0 ? 1 : 0;
                    originX = pointerRawX(event, next);
                    originY = pointerRawY(event, next);
                    originWindowX = params.x;
                    originWindowY = params.y;
                }
            }
            case MotionEvent.ACTION_UP -> {
                mainHandler.removeCallbacks(longPressVoiceRunnable);
                pet.setPetHeld(false);
                if (longPressTriggered) {
                    // Long-press already started/stopped voice input; suppress tap reaction.
                } else if (dragging || pinching) {
                    saveOverlayState();
                } else {
                    view.performClick();
                    if (voice != null) {
                        voice.react("head");
                    }
                }
                dragging = false;
                dragVoiceTriggered = false;
                longPressTriggered = false;
                pinching = false;
                pinchPointer0 = MotionEvent.INVALID_POINTER_ID;
                pinchPointer1 = MotionEvent.INVALID_POINTER_ID;
            }
            case MotionEvent.ACTION_CANCEL -> {
                mainHandler.removeCallbacks(longPressVoiceRunnable);
                pet.setPetHeld(false);
                if (dragging || pinching) {
                    saveOverlayState();
                }
                dragging = false;
                dragVoiceTriggered = false;
                longPressTriggered = false;
                pinching = false;
                pinchPointer0 = MotionEvent.INVALID_POINTER_ID;
                pinchPointer1 = MotionEvent.INVALID_POINTER_ID;
            }
            default -> { }
        }
        return true;
    }

    private void saveOverlayState() {
        SharedPreferences.Editor editor = preferences.edit();
        if (maxX > 0) {
            editor.putFloat(POSITION_X, (float) params.x / maxX);
        }
        if (maxY > 0) {
            editor.putFloat(POSITION_Y, (float) params.y / maxY);
        }
        editor.putFloat(SCALE, scale);
        editor.putFloat("camera_yaw", yaw);
        editor.putFloat("camera_pitch", pitch);
        editor.apply();
    }

    private void rendererFailed() {
        if (pet != null) {
            closeOverlay();
            updateStatus(R.string.renderer_failed);
            stopSelf();
        }
    }

    private void closeOverlay() {
        if (inputDialog != null) {
            try {
                inputDialog.dismiss();
            } catch (IllegalArgumentException ignored) {
            }
            inputDialog = null;
        }
        LinearLayout oldDock = actionDock;
        actionDock = null;
        dockParams = null;
        if (oldDock != null && oldDock.getParent() != null && windows != null) {
            try {
                windows.removeViewImmediate(oldDock);
            } catch (IllegalArgumentException ignored) {
            }
        }
        TextView oldBubble = bubbleView;
        bubbleView = null;
        bubbleParams = null;
        if (oldBubble != null && oldBubble.getParent() != null && windows != null) {
            try {
                windows.removeViewImmediate(oldBubble);
            } catch (IllegalArgumentException ignored) {
            }
        }
        PetWebView oldPet = pet;
        pet = null;
        if (oldPet != null) {
            if (oldPet.getParent() != null && windows != null) {
                try {
                    windows.removeViewImmediate(oldPet);
                } catch (IllegalArgumentException ignored) {
                }
            }
            oldPet.destroy();
        }
    }
}
