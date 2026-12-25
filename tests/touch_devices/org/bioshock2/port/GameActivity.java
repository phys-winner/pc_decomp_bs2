package org.bioshock2.port;
class GameActivity {
    static int resets;
    static void nativeTouch(float x,float y,float dx,float dy,int held,long context) {}
    static void nativeTouchReset() { ++resets; }
    static void nativeBs2Select(int c,int s,long context) {}
    static void nativeGamepad(boolean p,boolean ps,int k,float l,float r,float lx,float ly,float rx,float ry) {}
    static int nativeRumble() { return 0; }
}
