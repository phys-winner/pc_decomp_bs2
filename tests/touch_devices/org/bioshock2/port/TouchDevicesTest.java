package org.bioshock2.port;

import android.view.InputDevice;
import android.view.KeyEvent;
import java.util.*;

/** The cached answer of Bs2TouchControls.passive() (BIOSHOCK_TOUCH_DEVICES=1) against the scan at every question (0): random devices come, go
 *  and change, with and without a paused activity. Both objects are the shipped class. */
public class TouchDevicesTest {
    static final int A=KeyEvent.KEYCODE_BUTTON_A;
    static InputDevice make(Random r,int id) {
        Integer[] letters={KeyEvent.KEYCODE_Q,KeyEvent.KEYCODE_A,KeyEvent.KEYCODE_Z};
        int K=InputDevice.SOURCE_KEYBOARD,G=InputDevice.SOURCE_GAMEPAD,J=InputDevice.SOURCE_JOYSTICK,T=InputDevice.SOURCE_TOUCHSCREEN;
        int kind=r.nextInt(12);
        if((kind<2||kind==5||kind==6)&&r.nextInt(6)!=0)kind=4;   // else some pad is nearly always there
        switch(kind) {
        case 0: return new InputDevice(id,"Xbox Wireless Controller",K|G|J,1,false,A);
        case 1: return new InputDevice(id,"pad without sticks",K|G,1,false,A);
        case 2: return new InputDevice(id,"gpio-keys",K|G,1,false,A);
        case 3: return new InputDevice(id,"uinput-goodix",K|G,1,false,A);
        case 4: return new InputDevice(id,"goodix_ts",T,0,false);
        case 5: return new InputDevice(id,"USB keyboard",K,2,false,letters);
        case 6: return new InputDevice(id,"composite",K|G,1,false,letters);
        case 7: return new InputDevice(id,"half keyboard",K,1,false,KeyEvent.KEYCODE_Q);
        case 8: return new InputDevice(id,"qwerty",K,2,true,letters);
        case 9: return new InputDevice(id,"headset button",K,1,false);
        case 10: return new InputDevice(id,"fingerprint-keys",K,1,false);
        default: return new InputDevice(id,"gamepad source, no buttons",K|G,1,false);
        }
    }
    static Bs2TouchControls make(GameControls view,String mode) {
        Bs2TouchControls c=new Bs2TouchControls(view);
        changed(c,mode);return c;
    }
    static void changed(Bs2TouchControls c,String mode) { android.system.Os.env.put("BIOSHOCK_TOUCH_DEVICES",mode);c.devicesChanged(); }
    static long remote(Bs2TouchControls c,boolean[] answer) { long before=InputDevice.remote;answer[0]=c.passive();return InputDevice.remote-before; }

    public static void main(String[] args) {
        int questions=0,early=0,flips=0,wrong=0;long asked=0,cached=0;
        for(int seed=0;seed<200;++seed) {
            Random r=new Random(seed);
            InputDevice.seen.clear();InputDevice.seen.put(-1,new InputDevice(-1,"Virtual",InputDevice.SOURCE_KEYBOARD,2,false,KeyEvent.KEYCODE_Q,KeyEvent.KEYCODE_A,KeyEvent.KEYCODE_Z));
            for(int i=0;i<6;++i)InputDevice.seen.put(i,make(r,i));
            GameControls va=new GameControls(),vb=new GameControls();
            Bs2TouchControls a=make(va,"0"),b=make(vb,"1");
            boolean paused=false,waiting=false,last=false;int next=6;boolean[] x=new boolean[1],y=new boolean[1];
            for(int step=0;step<3000;++step) {
                int what=r.nextInt(100);
                if(what<4) {                               // the list of the process changes, the report is posted
                    int id=InputDevice.seen.size()>1&&r.nextBoolean()?new ArrayList<>(InputDevice.seen.keySet()).get(1+r.nextInt(InputDevice.seen.size()-1)):next++;
                    if(InputDevice.seen.size()>1&&r.nextInt(8)<InputDevice.seen.size()-1)InputDevice.seen.remove(id);else InputDevice.seen.put(id,make(r,id));
                    if(!paused)waiting=true;
                } else if(what==4) { paused=true;waiting=false; }   // onPause: the listener is gone
                else if(what<8&&paused) { paused=false;changed(b,"1");changed(a,"0"); }   // onResume
                if(waiting&&r.nextInt(3)!=0) { waiting=false;changed(b,"1");changed(a,"0"); }
                asked+=remote(a,x);cached+=remote(b,y);++questions;
                if(x[0]!=y[0]) { if(waiting||paused)++early;else ++wrong; }
                if(!waiting&&!paused) { if(x[0]!=last)++flips;last=x[0]; }
            }
            if(waiting||paused) { changed(b,"1");changed(a,"0");a.passive();b.passive(); }
            if(a.passive()!=b.passive())++wrong;
        }
        // A pad plugged in during play: hidden at the first question after the report, shown again after it is gone; one repaint each.
        InputDevice.seen.clear();InputDevice.seen.put(2,new InputDevice(2,"goodix_ts",InputDevice.SOURCE_TOUCHSCREEN,0,false));
        GameControls view=new GameControls();Bs2TouchControls c=make(view,"1");
        boolean first=c.passive();int resets=GameActivity.resets,shown=view.invalidated;
        InputDevice.seen.put(9,new InputDevice(9,"Xbox Wireless Controller",InputDevice.SOURCE_KEYBOARD|InputDevice.SOURCE_GAMEPAD|InputDevice.SOURCE_JOYSTICK,1,false,A));
        c.devicesChanged();boolean plugged=c.passive()&&c.passive();
        boolean once=GameActivity.resets==resets+1&&view.invalidated==shown+1;
        InputDevice.seen.remove(9);c.devicesChanged();boolean gone=!c.passive();
        view.shown=true;   // the player keeps the buttons: a connected pad must not hide them
        InputDevice.seen.put(9,new InputDevice(9,"Xbox Wireless Controller",InputDevice.SOURCE_KEYBOARD|InputDevice.SOURCE_GAMEPAD|InputDevice.SOURCE_JOYSTICK,1,false,A));
        c.devicesChanged();boolean kept=!c.passive();view.shown=false;boolean hidden=c.passive();
        System.out.println(questions+" questions, "+flips+" changes of the answer, "+wrong+" wrong, "+early+" different before the report (paused or posted)");
        System.out.println("calls to the system server: "+asked+" at every question, "+cached+" with the cached answer");
        boolean ok=wrong==0&&flips>1000&&cached*5<asked&&!first&&plugged&&once&&gone&&kept&&hidden;
        System.out.println(ok?"PASS":"FAIL "+first+plugged+once+gone);
        if(!ok)System.exit(1);
    }
}
