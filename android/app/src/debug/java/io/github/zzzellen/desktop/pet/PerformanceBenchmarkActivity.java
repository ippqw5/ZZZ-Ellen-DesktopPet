package io.github.zzzellen.desktop.pet;

import android.app.Activity;
import android.os.Bundle;
import android.view.Gravity;
import android.view.WindowManager;
import android.widget.FrameLayout;

public final class PerformanceBenchmarkActivity extends Activity {
    PetWebView pet;
    volatile boolean rendererFailed;
    private boolean benchmarkStarted;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        FrameLayout container = new FrameLayout(this);
        setContentView(container);
        String suite = getIntent().getStringExtra("suite");
        if ("voice".equals(suite) || "overlay".equals(suite)) return;
        pet = new PetWebView(this, () -> rendererFailed = true, null);
        pet.setMotion("campus");
        container.addView(pet, new FrameLayout.LayoutParams(0, 0, Gravity.CENTER));
        setPetScale(1);
        pet.loadPet();
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (!benchmarkStarted) {
            benchmarkStarted = true;
            new Thread(new PerformanceBenchmark(this), "ellen-performance").start();
        }
    }

    void setPetScale(int scale) {
        float density = getResources().getDisplayMetrics().density;
        FrameLayout.LayoutParams size = (FrameLayout.LayoutParams) pet.getLayoutParams();
        size.width = Math.round(144 * scale * density);
        size.height = Math.round(240 * scale * density);
        pet.setLayoutParams(size);
    }

    @Override
    protected void onDestroy() {
        if (pet != null) {
            ((FrameLayout) pet.getParent()).removeView(pet);
            pet.destroy();
        }
        super.onDestroy();
    }
}
