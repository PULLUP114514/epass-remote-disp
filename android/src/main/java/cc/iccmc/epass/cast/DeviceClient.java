package cc.iccmc.epass.cast;

import android.net.Network;
import android.os.SystemClock;
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;
import java.io.*;
import java.net.*;
import java.nio.charset.StandardCharsets;
import javax.net.ssl.*;

final class DeviceClient {
    static final class Problem extends IOException {
        final boolean rescan;
        Problem(String message, boolean rescan) {
            super(message);
            this.rescan = rescan;
        }
    }

    static final class Session {
        final URI origin;
        final String id, token;
        final long expires;
        Session(PairCode code, String token, long seconds) {
            origin = code.origin;
            id = code.id;
            this.token = token;
            expires = SystemClock.elapsedRealtime() + seconds * 1000;
        }
        Session(URI origin, String token) {
            if (!token.matches("[0-9a-f]{32}")) throw new IllegalArgumentException();
            this.origin = origin;
            this.token = token;
            id = origin.getRawAuthority();
            expires = Long.MAX_VALUE;
        }
    }

    static Session pair(Network network, PairCode code) throws IOException, JSONException {
        byte[] body = new JSONObject().put("id", code.id).put("ticket", code.ticket)
                .toString().getBytes(StandardCharsets.UTF_8);
        byte[] bytes = request(network, code.origin, "/v1/pair", null, body);
        JSONObject result = new JSONObject(new String(bytes, StandardCharsets.UTF_8));
        if (!code.id.equals(result.getString("id"))) throw new Problem("设备标识不一致，请从目标设备重新扫码。", true);
        String token = result.getString("access_token");
        long ttl = result.getLong("expires_in");
        JSONArray scopes = result.getJSONArray("scopes");
        boolean info = false, display = false;
        for (int i = 0; i < scopes.length(); i++) {
            info |= "info".equals(scopes.optString(i));
            display |= "display".equals(scopes.optString(i));
        }
        if (!info || !display || ttl < 1 || ttl > Integer.MAX_VALUE
                || !token.matches("[A-Za-z0-9._~+/=-]{1,512}"))
            throw new Problem("设备返回的投屏授权无效，请重新扫码。", true);
        return new Session(code, token, ttl);
    }

    static void status(Network network, Session session) throws IOException {
        byte[] data = request(network, session.origin, "/v1/status", session.token, null);
        // BMC 的 app_ota_status_t 使用 8 个小端 uint32_t，首字是 APP_OTA_MAGIC。
        if (data.length != 32 || data[0] != 'B' || data[1] != 'P' || data[2] != 'U' || data[3] != '1')
            throw new Problem("设备状态格式不受支持。", false);
    }

    private static byte[] request(Network network, URI origin, String path, String token, byte[] body)
            throws IOException {
        HttpURLConnection c = (HttpURLConnection) network.openConnection(origin.resolve(path).toURL(), Proxy.NO_PROXY);
        try {
            c.setInstanceFollowRedirects(false);
            c.setConnectTimeout(5000);
            c.setReadTimeout(5000);
            c.setUseCaches(false);
            if (token != null) c.setRequestProperty("Authorization", "Bearer " + token);
            if (body != null) {
                c.setRequestMethod("POST");
                c.setDoOutput(true);
                c.setFixedLengthStreamingMode(body.length);
                c.setRequestProperty("Content-Type", "application/json");
                try (OutputStream out = c.getOutputStream()) { out.write(body); }
            }
            int status = c.getResponseCode();
            if (status != 200) {
                String reason = "";
                if (status >= 400) {
                    try (InputStream in = c.getErrorStream()) {
                        if (in != null) reason = new JSONObject(new String(readBody(in), StandardCharsets.UTF_8))
                                .optString("error");
                    } catch (JSONException ignored) {}
                }
                throw problem(status, reason);
            }
            try (InputStream in = c.getInputStream()) { return readBody(in); }
        } finally { c.disconnect(); }
    }

    private static byte[] readBody(InputStream in) throws IOException {
        ByteArrayOutputStream body = new ByteArrayOutputStream();
        byte[] buffer = new byte[1024];
        for (int n; (n = in.read(buffer)) != -1;) {
            if (body.size() + n > 8192) throw new Problem("设备响应过长。", false);
            body.write(buffer, 0, n);
        }
        return body.toByteArray();
    }

    static Problem problem(int status, String reason) {
        if (status >= 300 && status < 400) return new Problem("设备返回重定向，已停止连接。请核对设备后重新扫码。", true);
        if (reason.equals("ticket_used")) return new Problem("这张码已兑换，请在 ePass 上刷新配对码。", true);
        if (status == 410) return new Problem("配对码已过期，请在 ePass 上刷新配对码。", true);
        if (reason.equals("device_mismatch")) return new Problem("设备标识不匹配，请从目标设备重新扫码。", true);
        if (reason.equals("invalid_ticket")) return new Problem("配对票据无效，请在 ePass 上刷新配对码。", true);
        if (status == 400) return new Problem("配对请求无效，请重新扫码。", true);
        if (status == 401 || status == 403) return new Problem("设备授权已失效，请重新扫码。", true);
        if (status == 409) return new Problem("请在 ePass 打开「无线副屏」，结束其他投屏后重试。", false);
        return new Problem("设备请求失败（HTTP " + status + "）。", false);
    }

    static Socket connectStream(Network network, Session session, Socket socket) throws IOException {
        if (SystemClock.elapsedRealtime() >= session.expires) throw problem(401, "");
        URI origin = session.origin;
        boolean tls = origin.getScheme().equals("https");
        int port = origin.getPort() == -1 ? (tls ? 443 : 80) : origin.getPort();
        network.bindSocket(socket);
        socket.setSendBufferSize(32768);
        socket.connect(new InetSocketAddress(origin.getHost(), port), 5000);
        socket.setSoTimeout(5000);
        socket.setTcpNoDelay(true);
        if (tls) {
            SSLSocketFactory factory = (SSLSocketFactory) SSLSocketFactory.getDefault();
            SSLSocket secure = (SSLSocket) factory.createSocket(socket, origin.getHost(), port, true);
            SSLParameters params = secure.getSSLParameters();
            params.setEndpointIdentificationAlgorithm("HTTPS");
            secure.setSSLParameters(params);
            secure.startHandshake();
            socket = secure;
        }
        upgrade(socket.getInputStream(), socket.getOutputStream(), origin.getRawAuthority(), session.token);
        return socket;
    }

    static void upgrade(InputStream in, OutputStream out, String authority, String token) throws IOException {
        // C3 从普通的空 POST 切换到裸流。请求中的 Upgrade 会被 ESP HTTP 服务器提前处理。
        String request = "POST /v1/stream/display HTTP/1.1\r\nHost: " + authority
                + "\r\nAuthorization: Bearer " + token + "\r\nContent-Length: 0\r\n\r\n";
        out.write(request.getBytes(StandardCharsets.US_ASCII));
        ByteArrayOutputStream header = new ByteArrayOutputStream();
        int tail = 0;
        while (tail != 0x0d0a0d0a) {
            int b = in.read();
            if (b < 0 || header.size() >= 4096) throw new IOException();
            header.write(b);
            tail = (tail << 8) | b;
        }
        String[] lines = header.toString("US-ASCII").split("\r\n");
        if (!lines[0].matches("HTTP/1\\.[01] [0-9]{3}( .*)?")) throw new IOException();
        int status = Integer.parseInt(lines[0].substring(9, 12));
        if (status == 400) throw new Problem("设备拒绝投屏握手，请检查无线副屏版本。", false);
        if (status != 101) throw problem(status, "");
        for (String line : lines) {
            int i = line.indexOf(':');
            if (i > 0 && line.substring(0, i).equalsIgnoreCase("Upgrade")
                    && line.substring(i + 1).trim().equalsIgnoreCase("epass-display/1")) return;
        }
        throw new Problem("设备返回了无法识别的投屏协议。", false);
    }
}
