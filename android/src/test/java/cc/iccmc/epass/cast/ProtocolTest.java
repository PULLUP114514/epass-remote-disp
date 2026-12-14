package cc.iccmc.epass.cast;

import org.junit.Test;
import static org.junit.Assert.*;
import java.io.*;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;

public class ProtocolTest {
    private static final String STA = "https://epnext.iccmc.cc/pair#v=1&mode=sta&id=ep-67bf70947f3a"
            + "&url=http%3A%2F%2F192.168.1.42&ssid=%E6%B5%8B%E8%AF%95%20Wi-Fi&ticket=EBESExQVFhcYGRobHB0eHw";

    @Test public void protocolExamplesAndEscapes() {
        PairCode sta = PairCode.parse(STA);
        assertEquals("测试 Wi-Fi", sta.ssid);
        assertNull(sta.psk);
        PairCode ap = PairCode.parse("https://epnext.iccmc.cc/pair#v=1&mode=ap&id=ep-67bf70947f3a"
                + "&url=http%3A%2F%2F192.168.4.1&ssid=ePass-7F3A&psk=DemoPass2026&ticket=AAECAwQFBgcICQoLDA0ODw");
        assertEquals("192.168.4.1", ap.origin.getHost());
        assertEquals("DemoPass2026", ap.psk);
        assertEquals("测试 +&#%2B", PairCode.parse(STA.replace("Wi-Fi", "%2B%26%23%252B")).ssid);
        assertEquals(8443, PairCode.parse(STA.replace("http%", "https%")
                .replace("192.168.1.42", "172.31.0.1%3A8443%2F")).origin.getPort());
    }

    @Test public void invalidCodesAreRejectedBeforeNetworking() {
        for (String invalid : new String[]{STA + "&id=other", STA + "&psk=12345678", STA + "&x=a&x=b",
                STA.replace("v=1", "v=2"), STA.replace("mode=sta", "mode=ap"),
                STA.replace("Hw", "Hx"), STA.replace("Hw", "Hw%3D"), STA.replace("Wi-Fi", "%ff"),
                STA.replace("Wi-Fi", "%0"), STA.replace("Wi-Fi", "A+B"), STA.replace("epnext.", "www."),
                STA.replace("192.168.1.42", "8.8.8.8"), STA.replace("192.168.1.42", "172.32.1.42"),
                STA.replace("192.168.1.42", "192.168.001.42"), STA.replace("192.168.1.42", "192.168.1.256"),
                STA.replace("192.168.1.42", "192.168.1.42%3A65536"), STA.replace("192.168.1.42", "192.168.1.42%2Fx"),
                STA.replace("192.168.1.42", "x%40192.168.1.42"), STA.replace("192.168.1.42", "192.168.1.42%3Fx")})
            assertThrows(IllegalArgumentException.class, () -> PairCode.parse(invalid));
    }

    @Test public void wireFramingAndRepeatedParameterSets() throws Exception {
        ByteArrayOutputStream output = new ByteArrayOutputStream();
        DisplayStream sender = new DisplayStream(output);
        byte[] config = {0,0,0,1,64,1,1, 0,0,1,66,1,1,1,2,3,4,5,6,7,8,9,10,11,12,
                0,0,0,1,68,1,1};
        byte[] frame = {0,0,1,38,1,(byte)128};
        sender.accept(ByteBuffer.wrap(config));
        sender.accept(ByteBuffer.wrap(frame));
        sender.accept(ByteBuffer.wrap(config));
        sender.accept(ByteBuffer.wrap(frame));
        sender.ping();
        sender.end();
        DataInputStream wire = new DataInputStream(new ByteArrayInputStream(output.toByteArray()));
        byte[] hvcc = packet(wire, "CFG1");
        assertEquals(3, hvcc[22]);
        assertEquals(3, hvcc[21] & 3);
        assertArrayEquals(Arrays.copyOfRange(config, 13, 25), Arrays.copyOfRange(hvcc, 1, 13));
        for (int i = 0; i < 2; i++)
            assertArrayEquals(new byte[]{0,0,0,3,38,1,(byte)128}, packet(wire, "HEV1"));
        assertEquals(0, packet(wire, "PING").length);
        assertEquals(0, packet(wire, "END1").length);
        assertEquals(-1, wire.read());
        assertThrows(IOException.class, () -> sender.accept(ByteBuffer.wrap(new byte[]{0,0,1,2,1,3,0,0,1,2,1,4})));
    }

    @Test public void c3AcceptsAnEmptyPostAndUpgradesInTheResponse() throws Exception {
        ByteArrayOutputStream sent = new ByteArrayOutputStream();
        String response = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: epass-display/1\r\nConnection: Upgrade\r\n\r\n";
        DeviceClient.upgrade(new ByteArrayInputStream(response.getBytes(StandardCharsets.US_ASCII)), sent,
                "192.168.4.1:80", "test");
        assertEquals("POST /v1/stream/display HTTP/1.1\r\nHost: 192.168.4.1:80\r\n"
                + "Authorization: Bearer test\r\nContent-Length: 0\r\n\r\n", sent.toString("US-ASCII"));
        for (String invalid : new String[]{response.replace("101", "302"), response.replace("display/1", "other"),
                response.substring(0, response.length() - 1)}) {
            assertThrows(IOException.class, () -> DeviceClient.upgrade(
                    new ByteArrayInputStream(invalid.getBytes(StandardCharsets.US_ASCII)), sent, "10.0.0.1", "test"));
        }
    }

    private static byte[] packet(DataInputStream wire, String tag) throws IOException {
        byte[] name = new byte[4];
        wire.readFully(name);
        assertEquals(tag, new String(name, StandardCharsets.US_ASCII));
        byte[] payload = new byte[Integer.reverseBytes(wire.readInt())];
        wire.readFully(payload);
        return payload;
    }
}
