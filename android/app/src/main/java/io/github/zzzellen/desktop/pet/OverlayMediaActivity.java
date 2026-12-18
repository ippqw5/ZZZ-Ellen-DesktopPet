package io.github.zzzellen.desktop.pet;

import android.Manifest;
import android.app.Activity;
import android.app.AlertDialog;
import android.content.ActivityNotFoundException;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.net.Uri;
import android.os.Bundle;
import android.provider.MediaStore;
import android.view.WindowManager;

/**
 * Lightweight translucent proxy activity launched from Ellen's floating overlay photo button.
 * Lets the user snap a photo or pick an image from gallery without leaving their current app,
 * compresses it off the UI thread, and sends it straight to Ellen.
 */
public final class OverlayMediaActivity extends Activity {
    private static final int REQUEST_CAMERA_PERMISSION = 201;
    private static final int REQUEST_TAKE_PHOTO = 202;
    private static final int REQUEST_PICK_IMAGE = 203;
    private static final String STATE_WAITING = "waiting";
    private static final String STATE_CAMERA_URI = "camera_uri";

    private boolean waitingForResult;
    private Uri pendingCameraUri;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        if (savedInstanceState != null) {
            waitingForResult = savedInstanceState.getBoolean(STATE_WAITING, false);
            String uriStr = savedInstanceState.getString(STATE_CAMERA_URI);
            if (uriStr != null && !uriStr.isEmpty()) {
                pendingCameraUri = Uri.parse(uriStr);
            }
        }
        if (!waitingForResult) {
            showPickerDialog();
        }
    }

    @Override
    protected void onSaveInstanceState(Bundle outState) {
        super.onSaveInstanceState(outState);
        outState.putBoolean(STATE_WAITING, waitingForResult);
        if (pendingCameraUri != null) {
            outState.putString(STATE_CAMERA_URI, pendingCameraUri.toString());
        }
    }

    private void showPickerDialog() {
        String[] choices = {"拍照给艾莲看", "从相册上传图片"};
        AlertDialog dialog = new AlertDialog.Builder(this, android.R.style.Theme_Material_Dialog_Alert)
                .setTitle("发图片给艾莲")
                .setItems(choices, (d, which) -> {
                    waitingForResult = true;
                    if (which == 0) {
                        launchCamera();
                    } else {
                        launchGallery();
                    }
                })
                .setNegativeButton("取消", (d, which) -> finishQuietly())
                .create();
        dialog.setOnCancelListener(d -> finishQuietly());
        try {
            dialog.show();
        } catch (WindowManager.BadTokenException e) {
            finishQuietly();
        }
    }

    private void launchCamera() {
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
            PetOverlayService.showFloatingBubbleText("无法启动相机：" + e.getMessage(), true);
            finishQuietly();
        }
    }

    private void launchGallery() {
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.setType("image/*");
        try {
            startActivityForResult(intent, REQUEST_PICK_IMAGE);
        } catch (ActivityNotFoundException | SecurityException e) {
            PetOverlayService.showFloatingBubbleText("无法打开系统相册", true);
            finishQuietly();
        }
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        if (requestCode == REQUEST_CAMERA_PERMISSION) {
            if (grantResults.length > 0 && grantResults[0] == PackageManager.PERMISSION_GRANTED) {
                launchCamera();
            } else {
                PetOverlayService.showFloatingBubbleText("未授予相机权限，无法拍照", true);
                finishQuietly();
            }
        }
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (resultCode != RESULT_OK) {
            finishQuietly();
            return;
        }
        Uri targetUri = null;
        String metaLabel = "悬浮图片";
        if (requestCode == REQUEST_TAKE_PHOTO) {
            targetUri = pendingCameraUri;
            metaLabel = "悬浮拍照";
        } else if (requestCode == REQUEST_PICK_IMAGE && data != null) {
            targetUri = data.getData();
            metaLabel = "悬浮选图";
        }
        if (targetUri == null) {
            finishQuietly();
            return;
        }

        final Context appCtx = getApplicationContext();
        final Uri uriToProcess = targetUri;
        final String sourceMeta = metaLabel;
        PetOverlayService.showFloatingBubbleText("正在压缩图片发给艾莲…", false);
        new Thread(() -> {
            try {
                EllenImageUtils.CompressedImage compressed =
                        EllenImageUtils.compressFromUri(appCtx, uriToProcess);
                EllenConversationManager.get(appCtx).sendUserMessage(
                        "帮我看看这张图。", sourceMeta, true, compressed);
            } catch (Exception e) {
                PetOverlayService.showFloatingBubbleText("图片处理失败：" + e.getMessage(), true);
            }
        }, "ellen-overlay-media").start();
        finishQuietly();
    }

    private void finishQuietly() {
        finish();
        overridePendingTransition(0, 0);
    }
}
