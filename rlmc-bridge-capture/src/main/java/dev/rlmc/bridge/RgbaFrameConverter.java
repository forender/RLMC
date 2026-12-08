package dev.rlmc.bridge;

import java.nio.ByteBuffer;
import java.util.Arrays;

/**
 * Converts color readbacks from Minecraft's RGBA8 RenderTarget into the top-down RGBA8 layout
 * expected by ReShade's RGBA8 texture upload. The readback is a byte stream: it must not be
 * decoded through ByteBuffer.getInt(), because that makes channel/alpha interpretation depend on
 * ByteBuffer byte order. OpenGL readback rows are bottom-up, so color rows are reversed here.
 *
 * RGB values are intentionally not multiplied or divided by alpha. Minecraft's transparent
 * render target already contains premultiplied RGB from normal alpha blending, and the overlay
 * shader uses premultiplied-alpha compositing. Pixels with alpha zero are sanitized to RGB zero.
 */
public final class RgbaFrameConverter {
    private RgbaFrameConverter() {}

    public static void convertGlRgbaReadbackToTopDownInPlace(byte[] rgba, int width, int height) {
        validateArray(rgba, width, height, "rgba");
        flipRowsInPlace(rgba, width, height);
        clearRgbForTransparentPixels(rgba);
    }

    /**
     * Downsample a bottom-up RGBA8 OpenGL readback to a top-down RGBA8 destination.
     * Channel extraction is byte-wise and therefore independent of ByteBuffer.order().
     */
    public static void downsampleGlRgbaReadbackToTopDown(
        ByteBuffer source,
        int sourceWidth,
        int sourceHeight,
        int destinationWidth,
        int destinationHeight,
        byte[] destination
    ) {
        if (source == null) throw new IllegalArgumentException("source must not be null");
        validateDimensions(sourceWidth, sourceHeight, "source");
        validateDimensions(destinationWidth, destinationHeight, "destination");
        validateArray(destination, destinationWidth, destinationHeight, "destination");

        long expectedSourceBytes = (long) sourceWidth * sourceHeight * 4L;
        if (expectedSourceBytes > Integer.MAX_VALUE || source.remaining() < expectedSourceBytes) {
            throw new IllegalArgumentException("source buffer is shorter than sourceWidth*sourceHeight*4");
        }
        Arrays.fill(destination, (byte) 0);
        ByteBuffer pixels = source.duplicate();
        final int sourceBase = pixels.position();

        for (int y = 0; y < destinationHeight; y++) {
            int syTop0 = (int) ((long) y * sourceHeight / destinationHeight);
            int syTop1 = Math.min(sourceHeight,
                Math.max(syTop0 + 1, (int) ((long) (y + 1) * sourceHeight / destinationHeight)));
            for (int x = 0; x < destinationWidth; x++) {
                int sx0 = (int) ((long) x * sourceWidth / destinationWidth);
                int sx1 = Math.min(sourceWidth,
                    Math.max(sx0 + 1, (int) ((long) (x + 1) * sourceWidth / destinationWidth)));

                long sumR = 0, sumG = 0, sumB = 0, sumA = 0;
                int count = 0;
                for (int syTop = syTop0; syTop < syTop1; syTop++) {
                    int syBottom = sourceHeight - 1 - syTop;
                    for (int sx = sx0; sx < sx1; sx++) {
                        int offset = sourceBase + (sx + syBottom * sourceWidth) * 4;
                        int a = pixels.get(offset + 3) & 0xFF;
                        sumA += a;
                        // Transparent pixels contribute premultiplied black, even if stale RGB
                        // bytes happen to be present in the source texture.
                        if (a != 0) {
                            sumR += pixels.get(offset) & 0xFF;
                            sumG += pixels.get(offset + 1) & 0xFF;
                            sumB += pixels.get(offset + 2) & 0xFF;
                        }
                        count++;
                    }
                }
                int out = (x + y * destinationWidth) * 4;
                destination[out] = (byte) ((sumR + count / 2) / count);
                destination[out + 1] = (byte) ((sumG + count / 2) / count);
                destination[out + 2] = (byte) ((sumB + count / 2) / count);
                destination[out + 3] = (byte) ((sumA + count / 2) / count);
            }
        }
    }

    private static void flipRowsInPlace(byte[] rgba, int width, int height) {
        int rowBytes = Math.multiplyExact(width, 4);
        byte[] tempRow = new byte[rowBytes];
        for (int yTop = 0, yBottom = height - 1; yTop < yBottom; yTop++, yBottom--) {
            int topOffset = yTop * rowBytes;
            int bottomOffset = yBottom * rowBytes;
            System.arraycopy(rgba, topOffset, tempRow, 0, rowBytes);
            System.arraycopy(rgba, bottomOffset, rgba, topOffset, rowBytes);
            System.arraycopy(tempRow, 0, rgba, bottomOffset, rowBytes);
        }
    }

    private static void clearRgbForTransparentPixels(byte[] rgba) {
        for (int i = 0; i < rgba.length; i += 4) {
            if (rgba[i + 3] == 0) {
                rgba[i] = 0;
                rgba[i + 1] = 0;
                rgba[i + 2] = 0;
            }
        }
    }

    private static void validateArray(byte[] data, int width, int height, String label) {
        validateDimensions(width, height, label);
        long expected = (long) width * height * 4L;
        if (expected > Integer.MAX_VALUE || data == null || data.length != expected) {
            throw new IllegalArgumentException(label + " must contain exactly width*height*4 bytes");
        }
    }

    private static void validateDimensions(int width, int height, String label) {
        if (width <= 0 || height <= 0) throw new IllegalArgumentException(label + " dimensions must be positive");
    }
}
