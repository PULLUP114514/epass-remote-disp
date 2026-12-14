package cc.iccmc.epass.cast;

import android.Manifest;
import android.app.Activity;
import android.app.AlertDialog;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.graphics.Typeface;
import android.media.projection.MediaProjectionManager;
import android.os.Build;
import android.os.Bundle;
import android.view.Gravity;
import android.text.InputType;
import android.view.View;
import android.widget.*;
import com.google.zxing.integration.android.IntentIntegrator;
import com.google.zxing.integration.android.IntentResult;
import com.google.zxing.BarcodeFormat;
import com.google.zxing.Result;
import com.google.zxing.client.result.WifiParsedResult;
import com.google.zxing.client.result.WifiResultParser;
import java.nio.charset.StandardCharsets;

public final class MainActivity extends Activity {
    private static final int WIFI = 10, CAPTURE = 11, NOTIFY = 12;
    private CastApp app;
    private TextView status;
    private Button scan, action, manual, disconnect;
    private boolean consent;
    private final Runnable render = this::refresh;

    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        app = (CastApp) getApplication();
        consent = state != null && state.getBoolean("consent") && app.session != null;
        ScrollView scroll = new ScrollView(this);
        scroll.setFillViewport(true);
        LinearLayout panel = new LinearLayout(this);
        panel.setGravity(Gravity.CENTER_VERTICAL);
        panel.setOrientation(LinearLayout.VERTICAL);
        int padding = Math.round(24 * getResources().getDisplayMetrics().density);
        panel.setPadding(padding, padding, padding, padding);
        scroll.addView(panel);
        scroll.setOnApplyWindowInsetsListener((v, insets) -> {
            v.setPadding(insets.getSystemWindowInsetLeft(), insets.getSystemWindowInsetTop(),
                    insets.getSystemWindowInsetRight(), insets.getSystemWindowInsetBottom());
            return insets;
        });
        TextView title = new TextView(this);
        title.setText("ePass 无线投屏");
        title.setTextSize(30);
        title.setTypeface(Typeface.DEFAULT, Typeface.BOLD);
        panel.addView(title);
        status = new TextView(this);
        status.setTextSize(17);
        status.setPadding(0, padding, 0, padding);
        status.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);
        panel.addView(status);
        action = button(panel, "", v -> {
            if (app.casting) ProjectionService.stop(this);
            else if (!app.ready) connect();
            else if (app.canStart()) {
                consent = true;
                refresh();
                if (Build.VERSION.SDK_INT >= 33 && !app.notificationAsked &&
                        checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED) {
                    app.notificationAsked = true;
                    requestPermissions(new String[]{Manifest.permission.POST_NOTIFICATIONS}, NOTIFY);
                } else requestCapture();
            }
        });
        scan = button(panel, "扫码连接", v -> new IntentIntegrator(this)
                .setDesiredBarcodeFormats(IntentIntegrator.QR_CODE)
                .setPrompt("扫描配对码、热点码或设备地址码").setBeepEnabled(false)
                .setBarcodeImageEnabled(false).initiateScan());
        manual = button(panel, "手动连接", v -> manualDialog(""));
        disconnect = button(panel, "断开配对", v -> {
            app.reset();
            app.show("已断开连接，可扫描新的配对码。");
        });
        setContentView(scroll);
        if (state == null) handle(getIntent());
        refresh();
    }

    private Button button(LinearLayout layout, String label, View.OnClickListener listener) {
        Button button = new Button(this);
        button.setText(label);
        button.setOnClickListener(listener);
        layout.addView(button);
        return button;
    }

    @Override protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        handle(intent);
    }

    private void handle(Intent intent) {
        if (Intent.ACTION_VIEW.equals(intent.getAction()) && !consent && app.accept(intent.getDataString())) connect();
        setIntent(new Intent(this, MainActivity.class));
    }

    private void connect() {
        if (app.joinSsid != null && app.network == null) {
            String permission = Build.VERSION.SDK_INT >= 33
                    ? Manifest.permission.NEARBY_WIFI_DEVICES : Manifest.permission.ACCESS_FINE_LOCATION;
            if (checkSelfPermission(permission) != PackageManager.PERMISSION_GRANTED) {
                String[] permissions = Build.VERSION.SDK_INT >= 33 ? new String[]{permission}
                        : new String[]{Manifest.permission.ACCESS_COARSE_LOCATION, permission};
                requestPermissions(permissions, WIFI);
                return;
            }
        }
        app.connect();
    }

    private void requestCapture() {
        startActivityForResult(getSystemService(MediaProjectionManager.class).createScreenCaptureIntent(), CAPTURE);
    }

    @Override public void onRequestPermissionsResult(int request, String[] permissions, int[] results) {
        super.onRequestPermissionsResult(request, permissions, results);
        if (request == NOTIFY) {
            if (consent && app.canStart()) requestCapture();
            else { consent = false; refresh(); }
            return;
        }
        if (request != WIFI) return;
        if (results.length > 0 && results[results.length - 1] == PackageManager.PERMISSION_GRANTED) app.connect();
        else app.show("连接热点需要系统 Wi-Fi 权限。允许后点「重试连接」。");
    }

    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (request == CAPTURE) {
            consent = false;
            if (result == RESULT_OK && data != null && app.canStart()) {
                app.casting = true;
                app.show("正在连接无线副屏…");
                startForegroundService(new Intent(this, ProjectionService.class).putExtra("capture", data));
            } else if (result != RESULT_OK) app.show("已取消屏幕共享。");
            refresh();
            return;
        }
        IntentResult scanned = IntentIntegrator.parseActivityResult(request, result, data);
        if (scanned != null && scanned.getContents() != null) scanResult(scanned.getContents());
    }

    private void scanResult(String raw) {
        if (raw.startsWith("WIFI:")) {
            WifiParsedResult wifi = new WifiResultParser().parse(new Result(raw, null, null, BarcodeFormat.QR_CODE));
            if (wifi == null || !"WPA".equals(wifi.getNetworkEncryption()) || wifi.getSsid().isEmpty()
                    || wifi.getSsid().getBytes(StandardCharsets.UTF_8).length > 32
                    || wifi.getPassword() == null || !wifi.getPassword().matches("[ -~]{8,63}")) {
                app.show("热点码无效，请扫描 ePass 的 WPA 热点码。");
                return;
            }
            app.hotspotOnly(wifi.getSsid(), wifi.getPassword());
            connect();
        } else if (raw.startsWith("https://epnext.iccmc.cc/")) {
            if (app.accept(raw)) connect();
        } else {
            try { manualDialog(PairCode.privateOrigin(raw).toString()); }
            catch (IllegalArgumentException e) { app.show("无法识别此码，请扫描 ePass 屏幕上的二维码。"); }
        }
    }

    private void manualDialog(String origin) {
        LinearLayout fields = new LinearLayout(this);
        fields.setOrientation(LinearLayout.VERTICAL);
        int margin = Math.round(24 * getResources().getDisplayMetrics().density);
        fields.setPadding(margin, 0, margin, 0);
        EditText address = new EditText(this);
        address.setSingleLine();
        address.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI);
        address.setHint("设备地址，如 http://192.168.4.1");
        address.setText(origin);
        fields.addView(address);
        EditText token = new EditText(this);
        token.setSingleLine();
        token.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_PASSWORD);
        token.setSaveEnabled(false);
        token.setImportantForAutofill(View.IMPORTANT_FOR_AUTOFILL_NO);
        token.setHint("32 位手动连接令牌");
        fields.addView(token);
        AlertDialog dialog = new AlertDialog.Builder(this).setTitle("手动连接")
                .setMessage("手机连到 ePass 所在网络后，输入无线副屏等待页上的地址和令牌。")
                .setView(fields).setPositiveButton("连接", null).setNegativeButton("取消", null).create();
        dialog.setOnShowListener(d -> dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener(v -> {
            String url = address.getText().toString().trim();
            if (!url.contains("://")) url = "http://" + url;
            try { PairCode.privateOrigin(url); }
            catch (IllegalArgumentException e) { address.setError("请输入私有 IPv4 设备地址"); return; }
            try { app.manual(url, token.getText().toString().trim()); }
            catch (IllegalArgumentException e) { token.setError("请输入屏幕上两行合起来的 32 位十六进制令牌"); return; }
            dialog.dismiss();
        }));
        dialog.show();
        if (!origin.isEmpty()) token.requestFocus();
    }

    private void refresh() {
        status.setText(app.message);
        action.setText(app.casting ? "停止投屏" : app.ready ? "开始投屏" : "重试连接");
        action.setVisibility(app.casting || app.session != null || app.pending != null
                || app.joinSsid != null && app.network == null ? View.VISIBLE : View.GONE);
        action.setEnabled(!app.busy && !consent);
        scan.setEnabled(!app.casting && !app.busy && !consent);
        manual.setEnabled(scan.isEnabled());
        disconnect.setVisibility(!app.casting && !consent && (app.pending != null || app.session != null || app.joinSsid != null)
                ? View.VISIBLE : View.GONE);
    }

    @Override protected void onStart() { super.onStart(); app.observer = render; refresh(); }
    @Override protected void onStop() { if (app.observer == render) app.observer = null; super.onStop(); }
    @Override protected void onSaveInstanceState(Bundle state) {
        state.putBoolean("consent", consent);
        super.onSaveInstanceState(state);
    }
    @Override protected void onDestroy() {
        if (isFinishing() && !app.casting) {
            app.reset();
            app.show("请扫描 ePass 无线副屏上的配对码。");
        }
        super.onDestroy();
    }
}
