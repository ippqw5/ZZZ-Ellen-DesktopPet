package io.github.zzzellen.desktop.pet;

import android.content.Context;
import android.content.pm.ApplicationInfo;
import android.content.res.AssetManager;
import android.graphics.Color;
import android.net.Uri;
import android.webkit.JavascriptInterface;
import android.webkit.RenderProcessGoneDetail;
import android.webkit.WebResourceError;
import android.webkit.WebResourceRequest;
import android.webkit.WebResourceResponse;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;

import java.io.IOException;
import java.util.Collections;
import java.util.function.Consumer;
import java.util.regex.Pattern;

final class PetWebView extends WebView {
    private static final String HOST = "appassets.androidplatform.net";
    private static final String ENTRY_URL = "https://" + HOST + "/assets/pet/index.html";
    private static final Pattern MATERIAL_PNG =
            Pattern.compile("/assets/pet/materials/[A-Za-z0-9-]+\\.png");

    private boolean paused;
    private boolean held;
    private float yaw, pitch;
    private boolean enhancedRendering = true;
    private int frameRateCap = 30;
    private String motion = "auto";
    private PetOverlayService.Appearance appearance = new PetOverlayService.Appearance(false, false, false);

    PetWebView(Context context, Runnable onFailure, Consumer<String> onIdleChanged) {
        super(context);
        if ((context.getApplicationInfo().flags & ApplicationInfo.FLAG_DEBUGGABLE) != 0) {
            setWebContentsDebuggingEnabled(true);
        }
        setBackgroundColor(Color.TRANSPARENT);
        setVerticalScrollBarEnabled(false);
        setHorizontalScrollBarEnabled(false);
        setOverScrollMode(OVER_SCROLL_NEVER);
        setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);

        WebSettings settings = getSettings();
        settings.setJavaScriptEnabled(true);
        settings.setAllowFileAccess(false);
        settings.setAllowContentAccess(false);
        settings.setMixedContentMode(WebSettings.MIXED_CONTENT_NEVER_ALLOW);
        addJavascriptInterface(new NativeBridge(onIdleChanged), "ellenNative");
        setWebViewClient(new LocalClient(context.getAssets(), onFailure));
    }

    void loadPet() {
        loadUrl(ENTRY_URL);
    }

    void setPetPaused(boolean paused) {
        if (this.paused == paused) {
            return;
        }
        this.paused = paused;
        syncRendererPause();
        if (paused) {
            onPause();
            setVisibility(INVISIBLE);
        } else {
            setVisibility(VISIBLE);
            onResume();
        }
    }

    void setPetHeld(boolean held) {
        if (this.held == held) {
            return;
        }
        this.held = held;
        syncRendererHeld();
    }

    void setFrameRateCap(int fps) {
        frameRateCap = fps;
        syncFrameRateCap();
    }

    private void syncFrameRateCap() {
        evaluateJavascript("window.ellenPet && window.ellenPet.setFrameRateCap(" + frameRateCap + ")", null);
    }

    void setEnhancedRendering(boolean enhanced) {
        if (this.enhancedRendering == enhanced) {
            return;
        }
        this.enhancedRendering = enhanced;
        syncRendererMode();
    }

    void setMotion(String nextMotion) {
        String clean = (nextMotion == null || nextMotion.isEmpty()) ? "auto" : nextMotion.toLowerCase();
        if (!clean.matches("auto|campus|relaxed|thinking|curious")) {
            return;
        }
        this.motion = clean;
        syncRendererMotion();
    }

    void setCamera(float yaw, float pitch) {
        this.yaw = yaw;
        this.pitch = pitch;
        evaluateJavascript("window.ellenPet && window.ellenPet.setCamera(" + yaw + "," + pitch + ")", null);
    }

    void setAppearance(PetOverlayService.Appearance appearance) {
        this.appearance = appearance;
        syncRendererAppearance();
    }

    void startLipSync(String voiceId) {
        if (voiceId == null || !voiceId.matches("[A-Za-z0-9_-]+")) {
            return;
        }
        evaluateJavascript("window.ellenPet && window.ellenPet.startLipSync('" + voiceId + "')", null);
    }

    void startLipSyncFrames(int[] frames) {
        if (frames == null || frames.length < 5) {
            return;
        }
        StringBuilder sb = new StringBuilder(frames.length * 4 + 64);
        sb.append("window.ellenPet && window.ellenPet.startLipSyncFrames([");
        for (int i = 0; i < frames.length; i++) {
            if (i > 0) {
                sb.append(',');
            }
            sb.append(frames[i]);
        }
        sb.append("])");
        evaluateJavascript(sb.toString(), null);
    }

    void stopLipSync() {
        evaluateJavascript("window.ellenPet && window.ellenPet.stopLipSync()", null);
    }

    private void syncRendererPause() {
        evaluateJavascript("window.ellenPet && window.ellenPet.setPaused(" + paused + ")", null);
    }

    private void syncRendererHeld() {
        evaluateJavascript("window.ellenPet && window.ellenPet.setHeld(" + held + ")", null);
    }

    private void syncRendererMode() {
        evaluateJavascript("window.ellenPet && window.ellenPet.setEnhancedRendering(" + enhancedRendering + ")", null);
    }

    private void syncRendererMotion() {
        evaluateJavascript("window.ellenPet && window.ellenPet.setMotion && window.ellenPet.setMotion('" + motion + "')", null);
    }

    private void syncRendererAppearance() {
        evaluateJavascript("window.ellenPet && window.ellenPet.setAppearance("
                + appearance.maid() + "," + appearance.helmet() + "," + appearance.seated() + ")", null);
    }

    private final class NativeBridge {
        private final Consumer<String> onIdleChanged;

        NativeBridge(Consumer<String> onIdleChanged) {
            this.onIdleChanged = onIdleChanged;
        }

        @JavascriptInterface
        public void onIdleChanged(String clipName) {
            if (onIdleChanged != null && clipName != null) {
                post(() -> onIdleChanged.accept(clipName));
            }
        }
    }

    private final class LocalClient extends WebViewClient {
        private final AssetManager assets;
        private final Runnable onFailure;

        LocalClient(AssetManager assets, Runnable onFailure) {
            this.assets = assets;
            this.onFailure = onFailure;
        }

        @Override
        public WebResourceResponse shouldInterceptRequest(WebView view, WebResourceRequest request) {
            Uri url = request.getUrl();
            String path = url.getEncodedPath();
            if ("GET".equals(request.getMethod()) && "https".equals(url.getScheme())
                    && HOST.equals(url.getAuthority()) && path != null) {
                String mimeType = switch (path) {
                    case "/assets/pet/index.html" -> "text/html";
                    case "/assets/pet/renderer.js" -> "text/javascript";
                    case "/assets/pet/School.glb", "/assets/pet/Maid.glb",
                            "/assets/pet/School-Seated.glb", "/assets/pet/Maid-Seated.glb",
                            "/assets/pet/watermelon_helmet.glb" -> "model/gltf-binary";
                    case "/assets/pet/voices/lipsync.json" -> "application/json";
                    default -> MATERIAL_PNG.matcher(path).matches() ? "image/png" : null;
                };
                if (mimeType != null) {
                    String encoding = mimeType.startsWith("text/") ? "UTF-8" : null;
                    try {
                        return new WebResourceResponse(mimeType, encoding,
                                assets.open(path.substring("/assets/".length())));
                    } catch (IOException missingAsset) {
                        return notFound();
                    }
                }
            }
            return notFound();
        }

        private WebResourceResponse notFound() {
            return new WebResourceResponse("text/plain", "UTF-8", 404, "Not Found",
                    Collections.emptyMap(), null);
        }

        @Override
        public boolean shouldOverrideUrlLoading(WebView view, WebResourceRequest request) {
            return !ENTRY_URL.equals(request.getUrl().toString());
        }

        @Override
        public void onPageFinished(WebView view, String url) {
            syncRendererPause();
            syncRendererHeld();
            syncRendererMode();
            syncFrameRateCap();
            syncRendererMotion();
            syncRendererAppearance();
            setCamera(yaw, pitch);
        }

        @Override
        public void onReceivedError(WebView view, WebResourceRequest request, WebResourceError error) {
            if (request.isForMainFrame()) {
                onFailure.run();
            }
        }

        @Override
        public boolean onRenderProcessGone(WebView view, RenderProcessGoneDetail detail) {
            onFailure.run();
            return true;
        }
    }
}
