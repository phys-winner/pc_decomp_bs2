package org.bioshock2.port;

public final class LoadingTipsGeometryTest {
    private static void check(int expected, float x, float y, int w, int h, float density) {
        int got = LoadingTips.hit(x, y, w, h, density);
        if (got != expected) throw new AssertionError(x + "," + y + ": " + got + " != " + expected);
    }
    public static void main(String[] args) {
        // 16:9 and 20:9 with a centered 1280x720 stage, density=3.
        check(-1, 253, 623, 1280, 720, 1);
        check(1, 1024, 623, 1280, 720, 1);
        check(-1, 240 + 253 * 1.5f, 623 * 1.5f, 2400, 1080, 3);
        check(1, 240 + 1024 * 1.5f, 623 * 1.5f, 2400, 1080, 3);
        check(-1, 240 + 253 * 1.5f - 70, 623 * 1.5f, 2400, 1080, 3);
        check(1, 240 + 1024 * 1.5f + 70, 623 * 1.5f, 2400, 1080, 3);
        // Observed stretched-screen prompts still fall within the bottom thirds.
        check(-1, 472, 935, 2400, 1080, 3);
        check(1, 1920, 935, 2400, 1080, 3);
        check(-1, 476, 624.125f * 1.5f - 70, 2400, 1080, 3);
        check(1, 1922, 623.225f * 1.5f - 70, 2400, 1080, 3);
        check(0, 1200, 935, 2400, 1080, 3);
        check(0, 500, 300, 2400, 1080, 3);
        check(0, 0, 0, 0, 0, 1);
        System.out.println("LoadingTips geometry: PASS");
    }
}
