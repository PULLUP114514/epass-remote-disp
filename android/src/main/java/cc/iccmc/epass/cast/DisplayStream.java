package cc.iccmc.epass.cast;

import java.io.*;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;

final class DisplayStream {
    private static final int MAX_AU = 1024 * 1024;
    private final DataOutputStream out;
    private final byte[][] parameters = new byte[3][];
    private boolean configured;
    int frames;

    DisplayStream(OutputStream socket) { out = new DataOutputStream(new BufferedOutputStream(socket, 16384)); }

    void accept(ByteBuffer buffer) throws IOException {
        if (buffer.remaining() > MAX_AU) throw incompatible("单帧超过 1 MiB");
        byte[] bytes = new byte[buffer.remaining()];
        buffer.get(bytes);
        ByteArrayOutputStream au = new ByteArrayOutputStream(bytes.length);
        DataOutputStream nals = new DataOutputStream(au);
        int slices = 0;
        int start = startCode(bytes, 0);
        if (start == bytes.length) throw incompatible("缺少 Annex B 起始码");
        while (start < bytes.length) {
            int body = start + (bytes[start + 2] == 1 ? 3 : 4);
            int next = startCode(bytes, body);
            int end = next;
            while (end > body && bytes[end - 1] == 0) end--;
            if (end - body < 2) throw incompatible("NAL 单元不完整");
            int type = (bytes[body] & 0x7e) >> 1;
            if (type >= 32 && type <= 34) {
                byte[] param = Arrays.copyOfRange(bytes, body, end);
                if (param.length > 65535 || configured && !Arrays.equals(parameters[type - 32], param))
                    throw incompatible("参数集发生变化");
                parameters[type - 32] = param;
            } else {
                if (type <= 31 && ++slices > 1) throw incompatible("每帧包含多个 slice");
                nals.writeInt(end - body);
                nals.write(bytes, body, end - body);
            }
            start = next;
        }
        if (slices == 0) return;
        if (!configured) {
            packet("CFG1", configuration());
            configured = true;
        }
        packet("HEV1", au.toByteArray());
        frames++;
    }

    private static int startCode(byte[] b, int from) {
        for (int i = from; i + 2 < b.length; i++) {
            if (b[i] == 0 && b[i + 1] == 0 && (b[i + 2] == 1
                    || (b[i + 2] == 0 && i + 3 < b.length && b[i + 3] == 1))) return i;
        }
        return b.length;
    }

    private byte[] configuration() throws IOException {
        for (byte[] p : parameters) if (p == null) throw incompatible("缺少 VPS、SPS 或 PPS");
        byte[] header = new byte[23], profile = new byte[13], sps = parameters[1];
        int used = 0, zeros = 0;
        for (int i = 2; i < sps.length && used < profile.length; i++) {
            if (zeros == 2 && sps[i] == 3) { zeros = 0; continue; }
            profile[used++] = sps[i];
            zeros = sps[i] == 0 ? zeros + 1 : 0;
        }
        if (used != profile.length) throw incompatible("SPS 不完整");
        System.arraycopy(profile, 1, header, 1, 12);
        header[0] = 1;
        header[13] = (byte) 0xf0;
        header[15] = (byte) 0xfc;
        header[16] = (byte) 0xfd;
        header[17] = header[18] = (byte) 0xf8;
        header[21] = (byte) (((1 + ((profile[0] >> 1) & 7)) << 3) | ((profile[0] & 1) << 2) | 3);
        header[22] = 3;
        ByteArrayOutputStream config = new ByteArrayOutputStream();
        DataOutputStream data = new DataOutputStream(config);
        data.write(header);
        for (int i = 0; i < parameters.length; i++) {
            data.writeByte(0x80 | (32 + i));
            data.writeShort(1);
            data.writeShort(parameters[i].length);
            data.write(parameters[i]);
        }
        return config.toByteArray();
    }

    static DeviceClient.Problem incompatible(String reason) {
        return new DeviceClient.Problem("手机 HEVC 编码器与副屏不兼容（" + reason + "）。", false);
    }

    void ping() throws IOException { packet("PING", new byte[0]); }
    void end() throws IOException { packet("END1", new byte[0]); }

    private void packet(String tag, byte[] payload) throws IOException {
        if (payload.length > MAX_AU) throw incompatible("单帧超过 1 MiB");
        out.write(tag.getBytes(StandardCharsets.US_ASCII));
        out.writeInt(Integer.reverseBytes(payload.length));
        out.write(payload);
        out.flush();
    }
}
