package cc.iccmc.epass.cast;

import android.graphics.PixelFormat;
import android.media.Image;
import android.media.ImageReader;
import java.io.IOException;
import java.nio.ByteBuffer;

final class SoftwareEncoder implements AutoCloseable {
    static { System.loadLibrary("castencoder"); }
    private static native long open();
    private static native byte[] frame(long handle, ByteBuffer rgba, int rowStride, int pixelStride);
    private static native void close(long handle);

    final ImageReader reader;
    private final long handle;

    SoftwareEncoder() throws IOException {
        reader = ImageReader.newInstance(720, 1280, PixelFormat.RGBA_8888, 2);
        handle = open();
        if (handle == 0) {
            reader.close();
            throw DisplayStream.incompatible("软件编码器启动失败");
        }
    }

    void sendLatest(DisplayStream sender) throws IOException {
        try (Image image = reader.acquireLatestImage()) {
            if (image == null) return;
            Image.Plane plane = image.getPlanes()[0];
            byte[] data = frame(handle, plane.getBuffer().slice(), plane.getRowStride(), plane.getPixelStride());
            if (data == null) throw DisplayStream.incompatible("无法编码采集的画面");
            if (data.length > 0) sender.accept(ByteBuffer.wrap(data));
        }
    }

    @Override public void close() { reader.close(); close(handle); }
}
