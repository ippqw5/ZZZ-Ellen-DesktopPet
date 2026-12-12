package io.github.zzzellen.desktop.pet;

import android.Manifest;
import android.app.Activity;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.content.res.ColorStateList;
import android.graphics.Color;
import android.graphics.Insets;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.provider.Settings;
import android.view.WindowInsets;
import android.widget.Button;
import android.widget.Switch;
import android.widget.TextView;

public final class MainActivity extends Activity {
    private static final int REQUEST_NOTIFICATIONS = 1;
    private static final String NOTIFICATION_PROMPTED = "notification_prompted";

    private final Runnable overlayStatusChanged = this::refreshControls;
    private TextView status;
    private Button toggle;
    private Button renderStandard;
    private Button renderEnhanced;
    private Switch voiceToggle;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        setContentView(R.layout.activity_main);

        if (Build.VERSION.SDK_INT >= 30) {
            getWindow().setDecorFitsSystemWindows(false);
            findViewById(R.id.content).setOnApplyWindowInsetsListener((view, insets) -> {
                Insets safe = insets.getInsets(
                        WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
                view.setPadding(safe.left, safe.top, safe.right, safe.bottom);
                return WindowInsets.CONSUMED;
            });
        }

        status = findViewById(R.id.status);
        toggle = findViewById(R.id.toggle_pet);
        toggle.setOnClickListener(view -> toggleOverlay());
        voiceToggle = findViewById(R.id.toggle_voice);
        voiceToggle.setChecked(PetOverlayService.isVoiceEnabled(this));
        voiceToggle.setOnCheckedChangeListener((buttonView, isChecked) ->
                PetOverlayService.setVoiceEnabled(this, isChecked));
        renderStandard = findViewById(R.id.render_standard);
        renderEnhanced = findViewById(R.id.render_enhanced);
        renderStandard.setOnClickListener(view -> selectRenderMode(false));
        renderEnhanced.setOnClickListener(view -> selectRenderMode(true));
        refreshRenderModeButtons(PetOverlayService.isEnhancedRendering(this));
    }

    @Override
    protected void onStart() {
        super.onStart();
        PetOverlayService.observeStatus(overlayStatusChanged);
    }

    @Override
    protected void onResume() {
        super.onResume();
        refreshControls();
    }

    @Override
    protected void onStop() {
        PetOverlayService.removeStatusObserver(overlayStatusChanged);
        super.onStop();
    }

    private void selectRenderMode(boolean enhanced) {
        PetOverlayService.setEnhancedRendering(this, enhanced);
        refreshRenderModeButtons(enhanced);
    }

    private void refreshRenderModeButtons(boolean enhanced) {
        styleRenderModeButton(renderStandard, !enhanced);
        styleRenderModeButton(renderEnhanced, enhanced);
    }

    private static void styleRenderModeButton(Button button, boolean active) {
        button.setBackgroundTintList(ColorStateList.valueOf(
                Color.parseColor(active ? "#FFAEAE" : "#3A2C35")));
        button.setTextColor(Color.parseColor(active ? "#2B1820" : "#D3C3CD"));
    }

    private void refreshControls() {
        if (!Settings.canDrawOverlays(this)) {
            status.setText(R.string.permission_needed);
            toggle.setText(R.string.allow_overlay);
        } else {
            status.setText(PetOverlayService.status());
            toggle.setText(PetOverlayService.isShowing() ? R.string.hide_pet : R.string.show_pet);
        }
    }

    private void toggleOverlay() {
        if (!Settings.canDrawOverlays(this)) {
            Intent settings = new Intent(
                    Settings.ACTION_MANAGE_OVERLAY_PERMISSION,
                    Uri.parse("package:" + getPackageName()));
            try {
                startActivity(settings);
            } catch (ActivityNotFoundException unavailable) {
                status.setText(R.string.overlay_failed);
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
