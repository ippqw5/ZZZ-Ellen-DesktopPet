package io.github.zzzellen.desktop.pet;

import android.accessibilityservice.AccessibilityService;
import android.content.ComponentName;
import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.ColorSpace;
import android.hardware.HardwareBuffer;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.provider.Settings;
import android.util.Log;
import android.view.Display;
import android.view.accessibility.AccessibilityEvent;

import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * Minimal-privilege AccessibilityService dedicated strictly to on-demand screen capture
 * (Android 11+ takeScreenshot). Does not inspect UI trees, read keystrokes, or monitor apps.
 */
public final class EllenScreenService extends AccessibilityService {
    private static final String TAG = "EllenScreenService";

    interface CaptureCallback {
        void onCaptured(EllenImageUtils.CompressedImage image);
        void onError(String message);
    }

    private static volatile EllenScreenService activeInstance;
    private static final Handler MAIN_HANDLER = new Handler(Looper.getMainLooper());
    private static final ExecutorService CAPTURE_EXECUTOR =
            Executors.newSingleThreadExecutor(r -> new Thread(r, "ellen-screen-cap"));

    @Override
    protected void onServiceConnected() {
        super.onServiceConnected();
        activeInstance = this;
        Log.i(TAG, "EllenScreenService connected (on-demand takeScreenshot ready)");
    }

    @Override
    public void onAccessibilityEvent(AccessibilityEvent event) {
        // Intentionally empty: we never listen to UI events or user input.
    }

    @Override
    public void onInterrupt() {}

    @Override
    public boolean onUnbind(android.content.Intent intent) {
        if (activeInstance == this) {
            activeInstance = null;
        }
        return super.onUnbind(intent);
    }

    @Override
    public void onDestroy() {
        if (activeInstance == this) {
            activeInstance = null;
        }
        super.onDestroy();
    }

    static boolean isSupported() {
        return Build.VERSION.SDK_INT >= Build.VERSION_CODES.R;
    }

    static boolean isConnected() {
        return activeInstance != null;
    }

    static boolean isEnabledInSettings(Context context) {
        try {
            String enabled = Settings.Secure.getString(
                    context.getContentResolver(), Settings.Secure.ENABLED_ACCESSIBILITY_SERVICES);
            if (enabled == null || enabled.isEmpty()) {
                return false;
            }
            String full = new ComponentName(context, EllenScreenService.class).flattenToString();
            String shortName = new ComponentName(context, EllenScreenService.class).flattenToShortString();
            return enabled.contains(full) || enabled.contains(shortName);
        } catch (Throwable ignored) {
            return false;
        }
    }

    static void captureScreenAsync(CaptureCallback callback) {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.R) {
            MAIN_HANDLER.post(() -> callback.onError("当前 Android 版本低于 11，不支持无障碍截屏"));
            return;
        }
        EllenScreenService service = activeInstance;
        if (service == null) {
            MAIN_HANDLER.post(() -> callback.onError("尚未在系统「无障碍」中开启艾莲看屏幕服务"));
            return;
        }
        try {
            service.takeScreenshot(
                    Display.DEFAULT_DISPLAY,
                    CAPTURE_EXECUTOR,
                    new TakeScreenshotCallback() {
                        @Override
                        public void onSuccess(ScreenshotResult result) {
                            HardwareBuffer buffer = result.getHardwareBuffer();
                            ColorSpace colorSpace = result.getColorSpace();
                            Bitmap hw = null;
                            Bitmap soft = null;
                            try {
                                hw = Bitmap.wrapHardwareBuffer(buffer, colorSpace);
                                if (hw == null) {
                                    throw new IllegalStateException("无法读取屏幕帧缓冲");
                                }
                                soft = hw.copy(Bitmap.Config.ARGB_8888, false);
                                if (soft == null) {
                                    throw new IllegalStateException("屏幕图像复制失败");
                                }
                                EllenImageUtils.CompressedImage compressed =
                                        EllenImageUtils.compressBitmap(soft);
                                Log.i(TAG, "Captured & compressed screen: " + compressed.summary());
                                MAIN_HANDLER.post(() -> callback.onCaptured(compressed));
                            } catch (Throwable t) {
                                Log.w(TAG, "Failed to process screenshot", t);
                                String msg = t.getMessage() != null ? t.getMessage() : t.getClass().getSimpleName();
                                MAIN_HANDLER.post(() -> callback.onError("截屏处理失败：" + msg));
                            } finally {
                                if (soft != null && !soft.isRecycled()) {
                                    soft.recycle();
                                }
                                if (hw != null && !hw.isRecycled()) {
                                    hw.recycle();
                                }
                                try {
                                    buffer.close();
                                } catch (Throwable ignored) {
                                }
                            }
                        }

                        @Override
                        public void onFailure(int errorCode) {
                            String reason = switch (errorCode) {
                                case ERROR_TAKE_SCREENSHOT_INTERVAL_TIME_SHORT ->
                                        "截屏太频繁，请稍等 1 秒再试";
                                case ERROR_TAKE_SCREENSHOT_NO_ACCESSIBILITY_ACCESS ->
                                        "未授予无障碍截屏权限";
                                case ERROR_TAKE_SCREENSHOT_INVALID_DISPLAY ->
                                        "当前屏幕不可截取";
                                default -> "系统拒绝截屏（错误码 " + errorCode + "，可能处于受保护页面）";
                            };
                            Log.w(TAG, "takeScreenshot failed: code=" + errorCode);
                            MAIN_HANDLER.post(() -> callback.onError(reason));
                        }
                    });
        } catch (Throwable t) {
            Log.w(TAG, "takeScreenshot threw", t);
            String msg = t.getMessage() != null ? t.getMessage() : t.getClass().getSimpleName();
            MAIN_HANDLER.post(() -> callback.onError("截屏失败：" + msg));
        }
    }
}
