package org.bioshock2.port;
/** Host stand-in: what Bs2TouchControls asks of its view. */
class GameControls {
    int invalidated;
    boolean shown;   // setting "touchEnabled": the player keeps the buttons
    boolean touchShown() { return shown; }
    void invalidate() { ++invalidated; }
    void postInvalidateOnAnimation() {}
    int getWidth() { return 2780; }
    int getHeight() { return 1264; }
    long bs2Context() { return 2; }
    void saveBs2Preset(int p) {}
    void bs2MenuPointer() {}
    String bs2ButtonLabel(String s) { return s; }
    String bs2WheelLabel(int c,int i) { return ""; }
}
