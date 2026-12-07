package io.cineview.app;

import android.Manifest;
import android.annotation.SuppressLint;
import android.app.Activity;
import android.content.ContentValues;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.graphics.Insets;
import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CameraManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.provider.MediaStore;
import android.util.Base64;
import android.util.SizeF;
import android.view.DisplayCutout;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.webkit.JavascriptInterface;
import android.webkit.PermissionRequest;
import android.webkit.ValueCallback;
import android.webkit.WebChromeClient;
import android.webkit.WebResourceRequest;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.OutputStream;
import java.util.Locale;

public class MainActivity extends Activity {
    private static final int REQ_CAMERA = 1001;
    static final int REQ_FILE_PICKER = 1002;

    private WebView webView;
    ValueCallback<Uri[]> filePathCallback;

    volatile float safeTopDp = 0f;
    volatile float safeRightDp = 0f;
    volatile float safeBottomDp = 0f;
    volatile float safeLeftDp = 0f;

    @SuppressLint("SetJavaScriptEnabled")
    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        applyImmersiveMode();

        webView = new WebView(this);
        webView.setBackgroundColor(0xFF06080C);
        webView.setLayerType(View.LAYER_TYPE_HARDWARE, null);

        WebSettings ws = webView.getSettings();
        ws.setJavaScriptEnabled(true);
        ws.setDomStorageEnabled(true);
        ws.setAllowFileAccess(false);
        ws.setAllowFileAccessFromFileURLs(false);
        ws.setAllowUniversalAccessFromFileURLs(false);
        ws.setAllowContentAccess(true);
        ws.setMediaPlaybackRequiresUserGesture(false);

        webView.addJavascriptInterface(new CineviewBridge(this), "CineviewNative");
        webView.setWebViewClient(new WebViewClient() {
            @Override
            public boolean shouldOverrideUrlLoading(WebView view, WebResourceRequest request) {
                Uri u = request != null ? request.getUrl() : null;
                if (u != null && "file".equals(u.getScheme())
                        && u.getPath() != null
                        && u.getPath().startsWith("/android_asset/www/")) {
                    return false;
                }
                return true;
            }

            @Override
            public void onPageFinished(WebView view, String url) {
                super.onPageFinished(view, url);
                pushSafeInsetsToWeb();
            }
        });
        webView.setWebChromeClient(new CineviewWebChromeClient(this));

        webView.setOnApplyWindowInsetsListener((v, insets) -> {
            float density = Math.max(1f, getResources().getDisplayMetrics().density);
            int topPx = 0;
            int rightPx = 0;
            int bottomPx = 0;
            int leftPx = 0;

            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                Insets cutout = insets.getInsets(WindowInsets.Type.displayCutout());
                topPx = cutout.top;
                rightPx = cutout.right;
                bottomPx = cutout.bottom;
                leftPx = cutout.left;
            } else if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
                DisplayCutout cutout = insets.getDisplayCutout();
                if (cutout != null) {
                    topPx = cutout.getSafeInsetTop();
                    rightPx = cutout.getSafeInsetRight();
                    bottomPx = cutout.getSafeInsetBottom();
                    leftPx = cutout.getSafeInsetLeft();
                }
            }

            safeTopDp = topPx / density;
            safeRightDp = rightPx / density;
            safeBottomDp = bottomPx / density;
            safeLeftDp = leftPx / density;
            pushSafeInsetsToWeb();
            return insets;
        });

        setContentView(webView);
        webView.requestApplyInsets();

        if (checkSelfPermission(Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(new String[]{Manifest.permission.CAMERA}, REQ_CAMERA);
        } else {
            loadApp();
        }
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) {
            applyImmersiveMode();
        }
    }

    @SuppressWarnings("deprecation")
    private void applyImmersiveMode() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            getWindow().setDecorFitsSystemWindows(false);
            WindowInsetsController controller = getWindow().getInsetsController();
            if (controller != null) {
                controller.hide(WindowInsets.Type.statusBars() | WindowInsets.Type.navigationBars());
                controller.setSystemBarsBehavior(
                        WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            }
        } else {
            getWindow().getDecorView().setSystemUiVisibility(
                    View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                            | View.SYSTEM_UI_FLAG_FULLSCREEN
                            | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                            | View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                            | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                            | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION);
        }
    }

    private void pushSafeInsetsToWeb() {
        if (webView == null) return;
        final String js = String.format(
                Locale.US,
                "window.CineviewApplySafeInsets && window.CineviewApplySafeInsets(%.1f, %.1f, %.1f, %.1f);",
                safeTopDp, safeRightDp, safeBottomDp, safeLeftDp);
        webView.post(() -> webView.evaluateJavascript(js, null));
    }

    private void loadApp() {
        webView.loadUrl("file:///android_asset/www/index.html");
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        if (requestCode == REQ_CAMERA) {
            loadApp();
        }
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode == REQ_FILE_PICKER && filePathCallback != null) {
            Uri[] results = null;
            if (resultCode == Activity.RESULT_OK && data != null && data.getData() != null) {
                results = new Uri[]{data.getData()};
            }
            filePathCallback.onReceiveValue(results);
            filePathCallback = null;
        }
    }

    @SuppressWarnings("deprecation")
    @Override
    public void onBackPressed() {
        if (webView != null && webView.canGoBack()) {
            webView.goBack();
        } else {
            super.onBackPressed();
        }
    }
}

class PermissionGrantRunnable implements Runnable {
    private final PermissionRequest request;

    PermissionGrantRunnable(PermissionRequest request) {
        this.request = request;
    }

    @Override
    public void run() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.LOLLIPOP) {
            Uri origin = request.getOrigin();
            boolean trustedOrigin = origin != null && "file".equals(origin.getScheme());
            if (!trustedOrigin) {
                request.deny();
                return;
            }
            String[] requested = request.getResources();
            boolean wantsCamera = false;
            if (requested != null) {
                for (String r : requested) {
                    if (PermissionRequest.RESOURCE_VIDEO_CAPTURE.equals(r)) {
                        wantsCamera = true;
                    }
                }
            }
            if (wantsCamera) {
                request.grant(new String[]{PermissionRequest.RESOURCE_VIDEO_CAPTURE});
            } else {
                request.deny();
            }
        }
    }
}

class CineviewWebChromeClient extends WebChromeClient {
    private final MainActivity activity;

    CineviewWebChromeClient(MainActivity activity) {
        this.activity = activity;
    }

    @Override
    public void onPermissionRequest(final PermissionRequest request) {
        activity.runOnUiThread(new PermissionGrantRunnable(request));
    }

    @Override
    public boolean onShowFileChooser(
            WebView view,
            ValueCallback<Uri[]> callback,
            FileChooserParams fileChooserParams) {
        if (activity.filePathCallback != null) {
            activity.filePathCallback.onReceiveValue(null);
        }
        activity.filePathCallback = callback;
        Intent intent = new Intent(Intent.ACTION_GET_CONTENT);
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.setType("*/*");
        try {
            activity.startActivityForResult(
                    Intent.createChooser(intent, "Select .cube LUT"),
                    MainActivity.REQ_FILE_PICKER);
        } catch (Exception e) {
            activity.filePathCallback = null;
            return false;
        }
        return true;
    }
}

class CineviewBridge {
    private final MainActivity activity;

    CineviewBridge(MainActivity activity) {
        this.activity = activity;
    }

    @JavascriptInterface
    public String getDeviceName() {
        String mfg = Build.MANUFACTURER != null ? Build.MANUFACTURER.trim() : "";
        String mdl = Build.MODEL != null ? Build.MODEL.trim() : "Android";
        if (!mfg.isEmpty() && !mdl.toLowerCase().startsWith(mfg.toLowerCase())) {
            return mfg + " " + mdl;
        }
        return mdl;
    }

    @JavascriptInterface
    public String getSafeInsetsJson() {
        return String.format(
                Locale.US,
                "{\"top\":%.1f,\"right\":%.1f,\"bottom\":%.1f,\"left\":%.1f}",
                activity.safeTopDp, activity.safeRightDp, activity.safeBottomDp, activity.safeLeftDp);
    }

    @JavascriptInterface
    public String getCameraListJson() {
        JSONArray arr = new JSONArray();
        try {
            CameraManager cm = (CameraManager) activity.getSystemService(Context.CAMERA_SERVICE);
            if (cm != null) {
                for (String id : cm.getCameraIdList()) {
                    CameraCharacteristics cc = cm.getCameraCharacteristics(id);
                    Integer facing = cc.get(CameraCharacteristics.LENS_FACING);
                    SizeF phys = cc.get(CameraCharacteristics.SENSOR_INFO_PHYSICAL_SIZE);
                    float[] focals = cc.get(CameraCharacteristics.LENS_INFO_AVAILABLE_FOCAL_LENGTHS);
                    double eq35 = 24.0;
                    if (phys != null && phys.getWidth() > 0.1f && focals != null && focals.length > 0) {
                        eq35 = 36.0 * focals[0] / phys.getWidth();
                    }
                    JSONObject obj = new JSONObject();
                    obj.put("id", id);
                    obj.put("facing", facing != null ? facing : -1);
                    obj.put("sensorWidthMm", phys != null ? phys.getWidth() : 0.0);
                    obj.put("focalMm", (focals != null && focals.length > 0) ? focals[0] : 0.0);
                    obj.put("equiv35mm", eq35);
                    arr.put(obj);
                }
            }
        } catch (Exception ignored) {
        }
        return arr.toString();
    }

    @JavascriptInterface
    public boolean savePhoto(String dataUrl, String filename) {
        try {
            if (dataUrl == null || dataUrl.length() > 32 * 1024 * 1024) return false;
            String rawName = (filename != null && !filename.trim().isEmpty()) ? filename.trim() : "Cineview_SHOT.png";
            String safeName = rawName.replaceAll("[^a-zA-Z0-9._-]", "_");
            if (safeName.length() > 120) safeName = safeName.substring(0, 120);
            if (!safeName.toLowerCase(Locale.US).endsWith(".png")) safeName = safeName + ".png";

            int comma = dataUrl.indexOf(',');
            String b64 = comma >= 0 ? dataUrl.substring(comma + 1) : dataUrl;
            byte[] bytes = Base64.decode(b64, Base64.DEFAULT);

            ContentValues cv = new ContentValues();
            cv.put(MediaStore.Images.Media.DISPLAY_NAME, safeName);
            cv.put(MediaStore.Images.Media.MIME_TYPE, "image/png");
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                cv.put(MediaStore.Images.Media.RELATIVE_PATH, Environment.DIRECTORY_PICTURES + "/Cineview");
            }

            Uri uri = activity.getContentResolver().insert(MediaStore.Images.Media.EXTERNAL_CONTENT_URI, cv);
            if (uri == null) return false;
            try (OutputStream os = activity.getContentResolver().openOutputStream(uri)) {
                if (os == null) return false;
                os.write(bytes);
            }
            return true;
        } catch (Exception e) {
            return false;
        }
    }
}
