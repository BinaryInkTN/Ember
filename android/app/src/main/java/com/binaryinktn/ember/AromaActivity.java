package com.binaryinktn.ember;

import android.annotation.TargetApi;
import android.app.Activity;
import android.app.NativeActivity;
import android.content.Intent;
import android.graphics.Bitmap;
import android.graphics.Color;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;

public class AromaActivity extends NativeActivity {
    public static final int REQ_PERMISSION_CB = 1001;
    public static final int REQ_PICK_IMAGE = 2001;
    public static final int REQ_CAPTURE_PHOTO = 2002;
    public static final int REQ_OPEN_DOCUMENT = 2003;
    public static final int REQ_PICK_CONTACT = 2005;
    private static native void nativeOnPermissionResult(int requestCode, String[] permissions, int[] grantResults);
    private static native void nativeOnTextInput(String text);
    private static native void nativeOnBackspace();
    private static native void nativeOnEditorDone();
    private static native boolean nativeOnBackPressed();
    private static native void nativeOnActivityResult(int requestCode, int resultCode, String data, String extra);

    public static void imeText(String text) {
        try {
            nativeOnTextInput(text);
        } catch (UnsatisfiedLinkError e) {
        }
    }

    public static void imeBackspace() {
        try {
            nativeOnBackspace();
        } catch (UnsatisfiedLinkError e) {
        }
    }

    public static void imeDone() {
        try {
            nativeOnEditorDone();
        } catch (UnsatisfiedLinkError e) {
        }
    }

    private boolean handleNativeBack() {
        try {
            return nativeOnBackPressed();
        } catch (UnsatisfiedLinkError e) {
            return false;
        }
    }

    @Override
    public void onBackPressed() {
        if (!handleNativeBack()) {
            super.onBackPressed();
        }
    }

    @TargetApi(Build.VERSION_CODES.TIRAMISU)
    private static final class Api33Back {
        static void register(final AromaActivity activity) {
            activity.getOnBackInvokedDispatcher().registerOnBackInvokedCallback(
                    android.window.OnBackInvokedDispatcher.PRIORITY_DEFAULT,
                    new android.window.OnBackInvokedCallback() {
                        @Override
                        public void onBackInvoked() {
                            if (!activity.handleNativeBack()) {
                                activity.finish();
                            }
                        }
                    });
        }
    }

    private void registerPredictiveBack() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            try {
                Api33Back.register(this);
            } catch (Throwable t) {
            }
        }
    }

    private void configureEdgeToEdge() {
        Window window = getWindow();
        if (window == null) return;
        window.addFlags(WindowManager.LayoutParams.FLAG_DRAWS_SYSTEM_BAR_BACKGROUNDS);
        window.clearFlags(WindowManager.LayoutParams.FLAG_TRANSLUCENT_STATUS
                | WindowManager.LayoutParams.FLAG_TRANSLUCENT_NAVIGATION);
        try {
            window.setStatusBarColor(Color.TRANSPARENT);
            window.setNavigationBarColor(Color.TRANSPARENT);
        } catch (Throwable t) {
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            window.setDecorFitsSystemWindows(false);
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            window.setStatusBarContrastEnforced(false);
            window.setNavigationBarContrastEnforced(false);
        }
        View decor = window.getDecorView();
        if (decor == null) return;
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            WindowInsetsController controller = window.getInsetsController();
            if (controller != null) {
                controller.setSystemBarsAppearance(
                        0,
                        WindowInsetsController.APPEARANCE_LIGHT_STATUS_BARS
                                | WindowInsetsController.APPEARANCE_LIGHT_NAVIGATION_BARS);
            }
        } else {
            decor.setSystemUiVisibility(
                    View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                            | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                            | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION);
        }
        decor.setOnApplyWindowInsetsListener(new View.OnApplyWindowInsetsListener() {
            @Override
            public WindowInsets onApplyWindowInsets(View v, WindowInsets insets) {
                AromaHelper.updateWindowInsets(insets);
                return insets;
            }
        });
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        AromaHelper.setActivity(this);
        configureEdgeToEdge();
        super.onCreate(savedInstanceState);
        registerPredictiveBack();
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        try {
            nativeOnPermissionResult(requestCode, permissions, grantResults);
        } catch (UnsatisfiedLinkError e) {
        }
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        String out = null;
        boolean ok = resultCode == Activity.RESULT_OK;
        if (requestCode == REQ_CAPTURE_PHOTO) {
            Uri pending = AromaHelper.takeCaptureOutputUri();
            if (ok && pending != null) {
                out = AromaHelper.copyUriToCache(this, pending, "aroma_capture_");
                // A camera that wrote a partial frame before dying leaves a
                // truncated file that decodes to "left half image, right half
                // black". Only accept complete JPEGs.
                if (out != null && !AromaHelper.isCompleteJpeg(new java.io.File(out))) {
                    new java.io.File(out).delete();
                    out = null;
                }
            }
            // Thumbnail fallback for cameras that ignore EXTRA_OUTPUT.
            if (ok && out == null && data != null && data.getExtras() != null) {
                Object bmp = data.getExtras().get("data");
                if (bmp instanceof Bitmap) {
                    out = AromaHelper.saveBitmapToCache(this, (Bitmap) bmp, "aroma_capture_");
                }
            }
            AromaHelper.discardCaptureOutputFile();
        } else if (ok && data != null
                && (requestCode == REQ_PICK_IMAGE || requestCode == REQ_OPEN_DOCUMENT)) {
            Uri uri = data.getData();
            if (uri != null) {
                if (requestCode == REQ_OPEN_DOCUMENT) {
                    try {
                        getContentResolver().takePersistableUriPermission(
                                uri, Intent.FLAG_GRANT_READ_URI_PERMISSION);
                    } catch (Exception e) {
                    }
                }
                out = AromaHelper.copyUriToCache(
                        this, uri,
                        requestCode == REQ_PICK_IMAGE ? "aroma_pick_" : "aroma_doc_");
            }
        }

        try {
            nativeOnActivityResult(requestCode, resultCode, out, null);
        } catch (UnsatisfiedLinkError e) {
        }
    }
}
