package cc.iccmc.epass.cast;

import android.app.Application;
import android.net.*;
import android.net.wifi.WifiNetworkSpecifier;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import java.io.IOException;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import org.json.JSONException;

public final class CastApp extends Application {
    final Handler main = new Handler(Looper.getMainLooper());
    private final ExecutorService io = Executors.newSingleThreadExecutor();
    private ConnectivityManager.NetworkCallback hotspot;
    private int generation;
    String joinSsid, joinPassword;
    PairCode pending;
    DeviceClient.Session session;
    Network network;
    boolean busy, ready, casting, notificationAsked;
    String message = "打开 ePass 上的「无线副屏」，扫描等待页上的配对码。";
    Runnable observer;

    void show(String text) {
        message = text;
        if (observer != null) observer.run();
    }

    void reset() {
        generation++;
        if (hotspot != null) {
            getSystemService(ConnectivityManager.class).unregisterNetworkCallback(hotspot);
            hotspot = null;
        }
        pending = null;
        joinSsid = joinPassword = null;
        session = null;
        network = null;
        ready = busy = false;
    }

    boolean accept(String raw) {
        if (casting) return false;
        PairCode parsed;
        try { parsed = PairCode.parse(raw); }
        catch (IllegalArgumentException e) { show("二维码无效，请扫描 ePass 的配对码。"); return false; }
        if (busy || hotspot == null || network == null || parsed.psk == null || !parsed.ssid.equals(joinSsid))
            reset();
        ready = false;
        session = null;
        joinSsid = parsed.psk == null ? null : parsed.ssid;
        joinPassword = parsed.psk;
        pending = parsed;
        show("已识别 " + parsed.id);
        return true;
    }

    void hotspotOnly(String ssid, String password) {
        reset();
        joinSsid = ssid;
        joinPassword = password;
        show("已识别热点「" + ssid + "」。");
    }

    void manual(String url, String token) {
        DeviceClient.Session direct = new DeviceClient.Session(PairCode.privateOrigin(url), token);
        if (hotspot == null || network == null || busy) reset();
        pending = null;
        ready = false;
        session = direct;
        connect();
    }

    void connect() {
        if (casting || busy || (pending == null && session == null && joinSsid == null)) return;
        busy = true;
        ConnectivityManager cm = getSystemService(ConnectivityManager.class);
        int current = generation;
        if (hotspot != null && network != null) {
            exchange(current, network);
            return;
        }
        if (joinSsid == null) {
            Network active = cm.getActiveNetwork();
            NetworkCapabilities caps = active == null ? null : cm.getNetworkCapabilities(active);
            if (caps == null || caps.hasTransport(NetworkCapabilities.TRANSPORT_CELLULAR)) {
                for (Network available : cm.getAllNetworks()) {
                    NetworkCapabilities c = cm.getNetworkCapabilities(available);
                    if (c != null && c.hasTransport(NetworkCapabilities.TRANSPORT_WIFI)) { active = available; break; }
                }
            }
            if (active == null) { unreachable(); return; }
            exchange(current, active);
            return;
        }
        show("请在系统提示中加入热点「" + joinSsid + "」。");
        ConnectivityManager.NetworkCallback callback = new ConnectivityManager.NetworkCallback() {
            @Override public void onAvailable(Network selected) {
                if (current != generation || hotspot != this || network != null) return;
                network = selected;
                if (pending != null || session != null) exchange(current, selected);
                else {
                    busy = false;
                    show("已加入热点。请扫描设备地址码或配对码，也可手动输入连接信息。");
                }
            }
            @Override public void onUnavailable() {
                if (current != generation || hotspot != this) return;
                hotspot = null;
                busy = false;
                show("热点连接已取消或未找到热点，可重试连接。");
            }
            @Override public void onLost(Network lost) {
                if (current != generation || hotspot != this) return;
                reset();
                show("ePass 热点连接已断开，请重新扫码。");
                if (casting) ProjectionService.stop(CastApp.this);
            }
        };
        try {
            WifiNetworkSpecifier spec = new WifiNetworkSpecifier.Builder().setSsid(joinSsid)
                    .setWpa2Passphrase(joinPassword).build();
            NetworkRequest req = new NetworkRequest.Builder().addTransportType(NetworkCapabilities.TRANSPORT_WIFI)
                    .removeCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET).setNetworkSpecifier(spec).build();
            cm.requestNetwork(req, callback, main, 45000);
            hotspot = callback;
        } catch (IllegalArgumentException | SecurityException e) {
            busy = false;
            show("无法请求热点，请检查 Wi-Fi 是否开启和附近设备或位置权限。");
        }
    }

    private void unreachable() {
        busy = false;
        String ssid = pending == null ? null : pending.ssid;
        show("无法访问 ePass。请连接" + (ssid == null ? "可达的局域网" : "「" + ssid + "」")
                + "，检查访客网络隔离，再点「重试连接」。");
    }

    private void exchange(int current, Network selected) {
        network = selected;
        PairCode code = pending;
        DeviceClient.Session existing = session;
        show(existing == null ? "正在兑换配对码…" : "正在读取设备状态…");
        io.execute(() -> {
            try {
                DeviceClient.Session authorized = existing == null ? DeviceClient.pair(selected, code) : existing;
                // 票据只能兑换一次。状态查询失败后仍保留已签发的令牌。
                main.post(() -> {
                    if (current != generation) return;
                    session = authorized;
                    pending = null;
                });
                DeviceClient.status(selected, authorized);
                main.post(() -> {
                    if (current != generation) return;
                    busy = false;
                    ready = true;
                    show("已连接 " + authorized.id + "，设备状态已确认。");
                });
            } catch (DeviceClient.Problem e) {
                main.post(() -> { if (current == generation) failure(e); });
            } catch (JSONException e) {
                main.post(() -> {
                    if (current == generation) failure(new DeviceClient.Problem("配对响应无效，请刷新配对码。", true));
                });
            } catch (IOException e) {
                main.post(() -> { if (current == generation) unreachable(); });
            }
        });
    }

    void failure(DeviceClient.Problem e) {
        busy = false;
        if (e.rescan) reset();
        show(e.getMessage());
    }

    boolean canStart() {
        if (!ready || session == null || casting) return false;
        if (SystemClock.elapsedRealtime() < session.expires) return true;
        failure(DeviceClient.problem(401, ""));
        return false;
    }
}
