package org.bioshock2.port;

import android.graphics.Canvas;
import android.graphics.Paint;
import android.view.InputDevice;
import android.view.MotionEvent;
import android.os.SystemClock;

/** Android adapter; the same model/table drives host fixtures and offline mockups. */
final class Bs2TouchControls {
    private final GameControls view;
    private final Bs2TouchModel model;
    private final Paint paint=new Paint(Paint.ANTI_ALIAS_FLAG);
    private boolean passive,passiveKnown;
    // Passive: the player has hidden the buttons and plays with a pad or a keyboard. A device alone hides nothing: the game asks
    // (GameActivity.offerTouchVisibility). The list of devices holds until Android reports a device (devicesChanged). The scan reads the framework's list of
    // this process, which changes together with that report; its key queries are calls to the system server.
    private boolean devicesKnown,keepAnswer,attached;
    private String attachedName="";
    private int fireHeld,fireLogs;
    Bs2TouchControls(GameControls view) {
        this.view=view;
        model=new Bs2TouchModel(new Bs2TouchModel.Sink() {
            public void submit(float x,float y,float dx,float dy,int held) {
                // Masks 1 and 2 are weapon and plasmid fire. One line per edge, outside the
                // native [touch-submit] cap of 64 (android/host/input.c).
                int fire=held&3,edge=fire^fireHeld;
                if(!passive&&edge!=0) {
                    if((edge&1)!=0)android.util.Log.i("BioShock2","[touch] fire "+((fire&1)!=0?"down":"up")+" n="+(++fireLogs)+" weapon");
                    if((edge&2)!=0)android.util.Log.i("BioShock2","[touch] fire "+((fire&2)!=0?"down":"up")+" n="+(++fireLogs)+" plasmid");
                }
                fireHeld=passive?0:fire;
                if(!passive)GameActivity.nativeTouch(x,y,dx,dy,held,view.bs2Context());
            }
            public void select(int category,int slot) {
                if(!passive)GameActivity.nativeBs2Select(category,slot,view.bs2Context());
            }
            public void preset(int preset) { view.saveBs2Preset(preset); }
        });
    }
    void configure(int preset) { model.configure(preset); }
    void cancel() { model.cancel(); }
    /** A device came, went or changed, the activity resumed or the switches were loaded: the next question scans again.
     *  BIOSHOCK_TOUCH_DEVICES=0 (QA) scans at every question, as before. */
    void devicesChanged() {
        devicesKnown=false;
        keepAnswer=!"0".equals(android.system.Os.getenv("BIOSHOCK_TOUCH_DEVICES"));
    }
    boolean passive() {
        if(!devicesKnown||!keepAnswer) {
            devicesKnown=true;attached=false;attachedName="";
            for(int id:InputDevice.getDeviceIds()) {
                InputDevice device=InputDevice.getDevice(id);
                // id<0 is the virtual keyboard even when isVirtual() is false. Built-in gpio/fingerprint keys are no controller.
                if(device==null||device.getId()<0||device.isVirtual()||builtInKeys(device))continue;
                if(GamepadInput.hasPadControls(device)||KeyboardBindings.alphabeticDevice(device)) {
                    attached=true;attachedName=String.valueOf(device.getName());break;
                }
            }
        }
        boolean next=attached&&!view.touchShown();
        if(next!=passive) {
            model.cancel();GameActivity.nativeTouchReset();passive=next;view.invalidate();
            passiveKnown=false;
        }
        if(!passiveKnown) {
            passiveKnown=true;
            android.util.Log.i("BioShock2","[touch] passive="+(passive?1:0)+(attached?" device="+attachedName:""));
        }
        return passive;
    }
    static boolean builtInKeys(InputDevice device) {
        String name=device.getName();
        if(name==null)return false;
        name=name.toLowerCase(java.util.Locale.ROOT);
        return name.contains("fingerprint")||name.contains("gpio_keys")||name.contains("gpio-keys")
            ||name.startsWith("uinput-fpc")||name.startsWith("uinput-goodix");
    }
    void draw(Canvas canvas) {
        if(passive())return;
        model.size(view.getWidth(),view.getHeight());model.tick(SystemClock.uptimeMillis());
        float w=view.getWidth(),h=view.getHeight();
        paint.setTextAlign(Paint.Align.CENTER);
        for(Bs2TouchModel.Button b:Bs2TouchModel.TABLE)if(b.preset==model.preset) {
            paint.setColor(0x98627480);canvas.drawCircle(b.x*w,b.y*h,b.r*h,paint);
            String id=b.action==Bs2TouchModel.PRESET?Bs2TouchModel.NAMES[model.preset]:b.label;
            drawFitted(canvas,view.bs2ButtonLabel(id),b.x*w,b.y*h,b.r*h,h);
        }
        if(model.category>=0) {
            // Clamp the visual wheel to the display; gesture origin stays under the finger.
            float radius=h*.19f,cx=Math.max(radius,Math.min(w-radius,model.wheelX));
            float cy=Math.max(radius,Math.min(h-radius,model.wheelY));
            paint.setColor(0xE0202938);canvas.drawCircle(cx,cy,radius,paint);
            float labelLimit=radius*.55f;
            for(int i=0;i<8;i++) {
                double angle=i*Math.PI/4;
                paint.setColor(i==model.slot?0xFFFFCF60:0xFFFFFFFF);
                String label=view.bs2WheelLabel(model.category,i);
                paint.setTextSize(h*.016f);
                float lx=cx+(float)Math.sin(angle)*radius*.73f;
                float ly=cy-(float)Math.cos(angle)*radius*.73f;
                int sp=paint.measureText(label)<=labelLimit?-1:label.indexOf(' ');
                if(sp<0) {
                    if(paint.measureText(label)>labelLimit)
                        paint.setTextSize(h*.016f*labelLimit/Math.max(1f,paint.measureText(label)));
                    canvas.drawText(label,lx,ly+paint.getTextSize()*.35f,paint);
                } else {
                    String top=label.substring(0,sp),bot=label.substring(sp+1);
                    float width=Math.max(paint.measureText(top),paint.measureText(bot));
                    if(width>labelLimit)paint.setTextSize(h*.016f*labelLimit/Math.max(1f,width));
                    float lh=paint.getTextSize();
                    canvas.drawText(top,lx,ly-lh*.15f,paint);
                    canvas.drawText(bot,lx,ly+lh*.95f,paint);
                }
            }
            paint.setTextSize(h*.024f);
        }
        // BS2 Flash hides the Windows cursor even in menus. Keep the existing
        // manual pointer/Play switch reachable without a BS1 scene publisher.
        paint.setColor(0x98627480);canvas.drawCircle(w*.5f,h*.19f,h*.045f,paint);
        drawFitted(canvas,view.bs2ButtonLabel("Menu"),w*.5f,h*.19f,h*.045f,h);
        view.postInvalidateOnAnimation();
    }
    /** Fit the label inside the existing circle. Long strings shrink; the circle does not. */
    private void drawFitted(Canvas canvas,String label,float cx,float cy,float radius,float h) {
        float limit=radius*1.7f,base=h*.024f;
        paint.setColor(0xFFFFFFFF);paint.setTextSize(base);
        int sp=paint.measureText(label)<=limit?-1:label.indexOf(' ');
        if(sp<=0) {
            float measured=paint.measureText(label);
            if(measured>limit)paint.setTextSize(base*limit/Math.max(1f,measured));
            canvas.drawText(label,cx,cy+paint.getTextSize()*.35f,paint);
            return;
        }
        String top=label.substring(0,sp),bot=label.substring(sp+1);
        float width=Math.max(paint.measureText(top),paint.measureText(bot));
        if(width>limit)paint.setTextSize(base*limit/Math.max(1f,width));
        float lh=paint.getTextSize();
        canvas.drawText(top,cx,cy-lh*.15f,paint);
        canvas.drawText(bot,cx,cy+lh*.95f,paint);
    }
    boolean touch(MotionEvent event) {
        if(passive())return false;
        model.size(view.getWidth(),view.getHeight());
        int a=event.getActionMasked(),i=event.getActionIndex();long now=event.getEventTime();
        if(a==MotionEvent.ACTION_DOWN && Math.hypot(event.getX(i)-view.getWidth()*.5f,
                event.getY(i)-view.getHeight()*.19f)<=view.getHeight()*.045f) {
            cancel();view.bs2MenuPointer();return true;
        }
        if(a==MotionEvent.ACTION_CANCEL){cancel();GameActivity.nativeTouchReset();return true;}
        if(a==MotionEvent.ACTION_DOWN||a==MotionEvent.ACTION_POINTER_DOWN)
            model.down(event.getPointerId(i),event.getX(i),event.getY(i),now);
        else if(a==MotionEvent.ACTION_UP||a==MotionEvent.ACTION_POINTER_UP)
            model.up(event.getPointerId(i),event.getX(i),event.getY(i),now);
        else if(a==MotionEvent.ACTION_MOVE)for(i=0;i<event.getPointerCount();i++)
            model.move(event.getPointerId(i),event.getX(i),event.getY(i),now);
        view.invalidate();return true;
    }
}
