/* SPDX-License-Identifier: GPL-3.0-or-later */
import android.graphics.Canvas;
import android.graphics.PixelFormat;
import android.media.Image;
import android.media.ImageReader;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.SystemClock;
import android.view.Surface;

/** Offscreen producer for the on-device test; no install or visible activity. */
public final class HeadlessFrames {
    public static void main(String[] args) throws Exception {
        final int periodMs = Integer.parseInt(args[0]);
        final int durationMs = Integer.parseInt(args[1]);
        HandlerThread consumer = new HandlerThread("frame sink");
        consumer.start();
        try (ImageReader reader = ImageReader.newInstance(64, 64, PixelFormat.RGBA_8888, 3)) {
            reader.setOnImageAvailableListener(r -> {
                try (Image image = r.acquireLatestImage()) { /* recycle the buffer */ }
            }, new Handler(consumer.getLooper()));
            Surface surface = reader.getSurface();
            try {
                long next = SystemClock.uptimeMillis();
                long end = next + durationMs;
                int submitted = 0;
                while (SystemClock.uptimeMillis() < end) {
                    Canvas c = surface.lockHardwareCanvas();
                    c.drawColor(0xff000000 | (submitted & 0xff));
                    surface.unlockCanvasAndPost(c);
                    if (++submitted == 1) {
                        System.out.println("ready pid=" + android.os.Process.myPid() + " period_ms=" + periodMs);
                        System.out.flush();
                    }
                    next += periodMs;
                    long left = next - SystemClock.uptimeMillis();
                    if (left > 0) Thread.sleep(left);
                }
                System.out.println("submitted=" + submitted);
            } finally {
                surface.release();
                reader.setOnImageAvailableListener(null, null);
            }
        } finally {
            consumer.quitSafely();
            consumer.join(1500);
        }
    }
}
