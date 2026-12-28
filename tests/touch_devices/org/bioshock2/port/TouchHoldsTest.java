package org.bioshock2.port;

import android.os.Handler;

/** Exercise masks sent to nativeTouch, including a dropped object under another finger. */
public class TouchHoldsTest implements TouchInput.Sink {
    int last, presses;
    final TouchInput input = new TouchInput(this);
    public void submit(float x,float y,float dx,float dy,int held) {
        if ((held & ~last & TouchInput.RELOAD) != 0) ++presses;
        last = held;
    }
    public boolean stick(float x,float y) { return true; }
    public void reset() { last = 0; }
    void expect(int mask) {
        if (input.held()!=mask || last!=mask) throw new AssertionError(input.held()+" / "+last+" expected "+mask);
    }
    void run() {
        final int r=TouchInput.RELOAD, fire=TouchInput.ALT, shield=TouchInput.TK_SHIELD;
        input.toggleAdamSearch();
        Handler.advance(1999); expect(r);
        Handler.advance(1); expect(0);
        input.toggleAdamSearch(); input.toggleAdamSearch(); expect(0);
        input.toggleAdamSearch();
        input.pulseDelayed(r,100);
        if (presses!=4) throw new AssertionError("reload needs a new key-down");
        Handler.advance(100); expect(0);
        input.toggleAdamSearch();
        input.down(8,50,45,r,false);
        Handler.advance(5000); expect(r);
        if (presses!=5) throw new AssertionError("transferring to a held sector should keep R down");
        input.up(8,50,45); expect(0);
        input.toggleAdamSearch(); Handler.advance(1500);
        input.cancel(); expect(0);
        input.toggleAdamSearch(); Handler.advance(501); expect(r);
        input.down(0,40,55,fire,false);
        input.down(1,20,45,shield,false); expect(r|fire|shield);
        input.up(1,20,45); expect(r|fire);
        input.down(1,20,45,shield,false); input.toggle(shield);
        input.releaseShield(); expect(r|fire);
        input.up(1,20,45); expect(r|fire);
        input.down(1,20,45,shield,false);
        input.cancel(); expect(0);
        Handler.advance(2000); expect(0);
        System.out.println("PASS: held R, timed search, reload, shield, simultaneous fire and cancellation");
    }
    public static void main(String[] args) { new TouchHoldsTest().run(); }
}
