package io.cineview.app;

import android.Manifest;
import android.annotation.SuppressLint;
import android.app.Activity;
import android.content.ContentValues;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CameraManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.provider.MediaStore;
import android.util.Base64;
import android.util.SizeF;
import android.view.View;
import android.webkit.JavascriptInterface;
import android.webkit.PermissionRequest;
import android.webkit.ValueCallback;
import android.webkit.WebChromeClient;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.OutputStream;

public class MainActivity extends Activity {
    private static final int REQ_CAMERA = 1001;
    static final int REQ_FILE_PICKER = 1002;

    private WebView webView;
    ValueCallback<Uri[]> filePathCallback;

    @SuppressLint("SetJavaScriptEnabled")
    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        webView = new WebView(this);
        webView.setBackgroundColor(0xFF090B0F);
        webView.setLayerType(View.LAYER_TYPE_HARDWARE, null);

        WebSettings ws = webView.getSettings();
        ws.setJavaScriptEnabled(true);
        ws.setDomStorageEnabled(true);
        ws.setAllowFileAccess(true);
        ws.setAllowFileAccessFromFileURLs(true);
        ws.setAllowUniversalAccessFromFileURLs(true);
        ws.setMediaPlaybackRequiresUserGesture(false);

        webView.addJavascriptInterface(new CineviewBridge(this), "CineviewNative");
        webView.setWebViewClient(new WebViewClient());
        webView.setWebChromeClient(new CineviewWebChromeClient(this));

        setContentView(webView);

        if (checkSelfPermission(Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(new String[]{Manifest.permission.CAMERA}, REQ_CAMERA);
        } else {
            loadApp();
        }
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
            request.grant(request.getResources());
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
    private final Context context;

    CineviewBridge(Context context) {
        this.context = context;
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
    public String getCameraListJson() {
        JSONArray arr = new JSONArray();
        try {
            CameraManager cm = (CameraManager) context.getSystemService(Context.CAMERA_SERVICE);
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
            int comma = dataUrl.indexOf(',');
            String b64 = comma >= 0 ? dataUrl.substring(comma + 1) : dataUrl;
            byte[] bytes = Base64.decode(b64, Base64.DEFAULT);

            ContentValues cv = new ContentValues();
            cv.put(MediaStore.Images.Media.DISPLAY_NAME, filename);
            cv.put(MediaStore.Images.Media.MIME_TYPE, "image/png");
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                cv.put(MediaStore.Images.Media.RELATIVE_PATH, Environment.DIRECTORY_PICTURES + "/Cineview");
            }

            Uri uri = context.getContentResolver().insert(MediaStore.Images.Media.EXTERNAL_CONTENT_URI, cv);
            if (uri == null) return false;
            try (OutputStream os = context.getContentResolver().openOutputStream(uri)) {
                if (os == null) return false;
                os.write(bytes);
            }
            return true;
        } catch (Exception e) {
            return false;
        }
    }
}
