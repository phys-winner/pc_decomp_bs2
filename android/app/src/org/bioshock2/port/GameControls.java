package org.bioshock2.port;

import android.app.AlertDialog;
import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Rect;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.hardware.Sensor;
import android.hardware.SensorEvent;
import android.hardware.SensorEventListener;
import android.hardware.SensorManager;
import android.os.Build;
import android.os.Bundle;
import android.os.SystemClock;
import android.os.VibrationEffect;
import android.os.Vibrator;
import android.text.InputType;
import android.view.Display;
import android.view.DisplayCutout;
import android.view.HapticFeedbackConstants;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.View;
import android.view.WindowInsets;
import android.view.ViewConfiguration;
import android.view.accessibility.AccessibilityEvent;
import android.view.accessibility.AccessibilityManager;
import android.view.accessibility.AccessibilityNodeInfo;
import android.view.accessibility.AccessibilityNodeProvider;
import android.view.inputmethod.BaseInputConnection;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputConnection;
import android.view.inputmethod.InputMethodManager;
import android.widget.AdapterView;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.Spinner;
import android.widget.TextView;
import java.util.ArrayList;
import java.util.Arrays;
import java.io.IOException;
import java.io.InputStream;

final class GameControls extends View implements SensorEventListener {
    private static native void nativeMenuGeometry(float density, float viewHeight);
    /** ComboLock (UiTouchInput.COMBO_LOCK): the dial row under a view point (0..3, else -1); out[0] = -1 left arrow, 0 digit, 1 right arrow. */
    private static native int nativeComboHit(float x, float y, int[] out);
    /** The view point of a dial arrow centre (+1 right, -1 left), or false without the movie's live fit. */
    private static native boolean nativeComboArrow(int row, int dir, float[] out);
    /** Maps (UiTouchInput.MAP_DRAG): 1 inside the map's drag hit button, 2 inside its zoom button, else 0. */
    private static native int nativeMapHit(float x, float y);
    /** The view point of the map's zoom button centre, or false without the movie's live fit. */
    private static native boolean nativeMapZoomPoint(float[] out);
    /** Control behaviours beyond TouchInput's held action bits. */
    private static final int MORE=-1, MODE=-2, SETTINGS=-3, KEYBOARD=-4, WEAPON=-5, SEATS=-6, MORE_MAIN=-7, QUICKSAVE=-8, TOOLS=-9, EVE_ITEM=-10, FOV_ITEM=-11, SLOT2_ITEM=-12, SLOT3_ITEM=-13, DIARY_ITEM=-14, SWITCH_ITEM=-15;
    private static final int PIE_ACTIONS=0, PIE_ABILITIES=1, PIE_TOOLS=2, ABILITY_COUNT=6;
    private static final int PIE_CONTROL=-100;
    private static final int FIND_ADAM_ITEM=-16;
    private static final int ACCENT=0xFFFFAE42;
    /** Tap reloads, flick cycles, hold opens BioShock's original weapon/plasmid picker. */
    private static final long SCORES_TAP_MS=300, HINT_MS=5500, RESET_CONFIRM_MS=3000;
    private static final int HINT_LOOK=1, HINT_WEAPON=128, HINT_MORE=4, HINT_ACTIONS=256, HINT_VITALS=1024, HINT_AMMO=2048, HINT_WEAPONS2=4096, HINT_PLASMIDS2=8192, HINT_JOINT=16384, HINT_EVE=32768, HINT_PANEL=65536;
    /** Holding Pause this long opens the layout panel instead of the menu. */
    private static final long PAUSE_HOLD_MS=500;
    /** Settings version: 2 = the schemes of build E. */
    /** The original health/EVE gauge is a control: tap uses a first aid kit, hold opens More. */
    private static final long VITALS_HOLD_MS=320;
    /** Script vehicle flags: Jump deploys, deployed, a gunner seat passes Jump on, look steering. */
    private static final int VEHICLE_DEPLOY=1, VEHICLE_DEPLOYED=2, VEHICLE_SEAT_JUMP=4, VEHICLE_LOOK_STEER=8;
    /** Script weapon bar word: slot bits 0-9, the selected slot in 10-13, shown in 14, HUD minimap in 15. */
    private static final int BAR_SHOWN=1<<14,HUD_MAP=1<<15;
    private static final int PICKER_ACTIVE=1<<21, HANDS_SWITCHING=1<<22;
    /** BioShock hands (bioshock_touch.c): held item, weapon owned, plasmid owned, Wrench held, valid. */
    private static final int HANDS_HOLDING=1<<16,HANDS_WEAPON=1<<17,HANDS_PLASMID=1<<18,HANDS_MELEE=1<<19,
        HANDS_VALID=1<<20,HANDS_MASK=31<<16;
    private static final int WEAPON_IMAGE_SHIFT=23,ACTIVE_PLASMID=1<<28;
    private static final int TOOL_DONE=0, TOOL_RESET=1, TOOL_BUTTONS=2, TOOL_CANCEL=3;
    private static final int CONTEXT_USE=1<<4,CONTEXT_HACK=1<<5,CONTEXT_RESCUE=1<<6,
        CONTEXT_HARVEST=1<<7,CONTEXT_REROLL=1<<8,CONTEXT_VALID=1<<9,CONTEXT_AIMING=1<<10,CONTEXT_CAN_AIM=1<<11,
        CONTEXT_CINEMATIC=1<<12,CONTEXT_VITALS=1<<13,CONTEXT_MOVEMENT_ONLY=TouchVisibility.MOVEMENT_ONLY,CONTEXT_FIRING=1<<15,CONTEXT_DIARY_NEW=1<<16,
        CONTEXT_COVERED=1<<17, // the loading or saving screen is up
        CONTEXT_DIARY_PLAYED=1<<18;
    /** An audio diary was just picked up: its play button stays on the screen this long, or until the diary plays; then it fades out. */
    private static final long DIARY_MS=7000,DIARY_FADE_MS=450;
    private static final long CENTER_HOLD_MS=400;
    private final Paint paint=new Paint(Paint.ANTI_ALIAS_FLAG);
    private final ShaderProgress shaderProgress=new ShaderProgress();
    private final Rect safe=new Rect();
    private final InventoryBar inventoryBar=new InventoryBar();
    private int bottomGestureInset,stickVisibility=PortPreferences.STICK_TOUCHING;
    private boolean staticStick,showWeaponBar;
    private float[] classicStick;
    private int inventoryOpacity=100;
    private final float[] controlX=new float[TouchLayout.COUNT],controlY=new float[TouchLayout.COUNT],
        controlR=new float[TouchLayout.COUNT],customX=new float[TouchLayout.COUNT],customY=new float[TouchLayout.COUNT];
    private final boolean[] shown=new boolean[TouchLayout.COUNT];
    private boolean useVisible; // visible(USE) at the last layout; shown[USE] is also false without a free place
    private final int[] customSize=new int[TouchLayout.COUNT],customDisplay=new int[TouchLayout.COUNT],
        customOpacity=new int[TouchLayout.COUNT];
    private final ArrayList<float[]> occupied=new ArrayList<>(),reserved=new ArrayList<>();
    /** Utility controls under a finger, acting on release over the button, and their pointer ids. */
    private final int[] utility=new int[10],utilityIds=new int[10];
    private final TouchInput input;
    private Bs2TouchControls bs2Touch;
    private Bs2StylePicker bs2Picker;
    private int styleMoveLogs,styleLookLogs,styleFireLogs,styleFireHeld,styleActionHeld,styleActionLogs;
    private final UiTouchInput uiInput;
    private final SensorManager sensors;
    private final Sensor gyro;
    private Runnable settingsAction;
    private java.util.function.BooleanSupplier pauseAction;
    static final float OPACITY_DEFAULT=.5f;
    private float dp,scale=1,layoutScale=1,opacity=OPACITY_DEFAULT,sensitivity=.22f,gyroSensitivity=1,uiScale=1;
    private boolean playing,editing,leftHanded,invertY,pausedByControl,focused,gyroListening,gyroActive;
    /** Player options: a separate More button (off by default), the health gauge as a control (on). */
    private boolean showMore,vitalsControl=true,touchEnabled=true,showUse=true,showDiary,touchPrompts=true;
    /** 0 hides the overlay; all other stored schemes use the port layout. touchEnabled false hides buttons and keeps touch input. */
    private int touchScheme=1;
    private float hapticStrength=1f;
    private boolean hapticOn=true,touchAimAssist=true;
    /** Scheme: buttons on screen (8, 10, 13), optional legacy switch button, and fire-camera mode. */
    private int buttonCount=8,fireCamera;
    private boolean twoSwitches;
    private Loadout loadout=new Loadout("");
    private int loadoutPolls, swipeGestureCategory=-1, swipeGestureOrigin, swipeGestureOffset;
    private final SlotRequests slots=new SlotRequests();
    /** At most one request in 150 ms, always for the newest slot: a long swipe does not walk through every weapon between. */
    private final Runnable swipeSend=new Runnable() {
        @Override public void run() {
            removeCallbacks(this);
            for(int category=0;category<2;++category) {
                if(slots.pending(category)<0)continue;
                if(!input.allowWeaponStep(System.nanoTime())) { postDelayed(this,150);return; }
                if(!GameActivity.nativeBs2Select(category,slots.take(category),cursorContext))slots.refused(category);
            }
        }
    };

    /** {x,y,radius} of the zone that fires weapon and plasmid together, or null. */
    private float[] joint;
    /** The fire finger now inside the joint, and since when; it gets the second hand after JOINT_MS. */
    private static final long JOINT_MS=60;
    private int jointId=-1;
    private long jointSince;
    private int pauseHoldId=-1;
    private final Runnable pauseHold=new Runnable() {
        @Override public void run() {
            int id=pauseHoldId;pauseHoldId=-1;
            int slot=id<0?-1:utilitySlot(id);
            if(slot<0||!playing||editing)return;
            utility[slot]=-1;swallowed=id;
            haptic(HapticFeedbackConstants.LONG_PRESS);
            markHint(HINT_PANEL);
            openLayoutPanel();
        }
    };
    private boolean rumbleActive;
    private int rumbleAmplitude;
    private long rumbleUntil;
    private int menuId=-1,profile,profileOverride,gyroMode,sensorRotation=-1;
    /** Maps pinch (MAP_DRAG): the second finger's id while its span with the menu contact is watched. */
    private int mapPinchId=-1;
    private float mapPinchSpan;
    private boolean mapPinchDone;
    private boolean authoritative,layoutDirty=true;
    private boolean imeRequested,imeWasVisible;
    private long imeSession;
    private int accessibilityFocus=-1,hovered=-1;
    private long sensorTime,resetDeadline;
    private long cursorContext;
    /** Menu sets playing false while ShowCursor stays hidden, so the context word never changes. */
    private boolean pointerLatched;
    private long pointerIdleAt;
    private boolean layoutPending;
    private boolean settingsPending;
    // Layout editor: the dragged control and the toolbar.
    private int editId=-1,editControl=-1,pinchId=-1,toolId=-1,toolPressed=-1;
    private float editDX,editDY,pinchSpan,pinchSize;
    private final float[][] tools=new float[4][];
    private AlertDialog editOptions;
    private final Bitmap[] editorButtons=new Bitmap[3];
    private final Rect editorTextBounds=new Rect();
    private Typeface editorFont;
    private boolean editorStyleLoaded;
    // Weapon button: tap next, swipe along the weapon bar, hold the original quick pick.
    private int weaponId=-1;
    private boolean weaponPicker;
    private float weaponX,weaponY,weaponLastX,weaponLastY;
    private int weaponSwipe,pickerRow=-1,pickerStep;
    private boolean weaponSwiped;
    private int ammoId=-1;
    private float ammoX,ammoY;
    private long ammoTime;
    private int centerId=-1;
    private float centerX,centerY;
    private long centerTime,centerContext;
    private boolean centerHeld,gameplayTouchPassive;
    private final Runnable centerHold=new Runnable() {
        @Override public void run() {
            if(centerId<0||!playing||editing||centerContext!=cursorContext||
                cursorContext!=GameActivity.nativeTouchContext()||(vehicleFlags&(CONTEXT_RESCUE|CONTEXT_HARVEST))!=0)return;
            centerHeld=true;
            if((vehicleFlags&CONTEXT_HACK)!=0) {
                input.pulse(TouchInput.HACK);
                haptic(HapticFeedbackConstants.LONG_PRESS);
            }
        }
    };
    private final Runnable ammoHold=new Runnable() {
        @Override public void run() {
            if(ammoId<0||!playing||editing)return;
            input.pulse(TouchInput.AMMO_DOWN);
            swallowed=ammoId;ammoId=-1;
            haptic(HapticFeedbackConstants.LONG_PRESS);
        }
    };
    // Weapon bar swipe: starts on the selected weapon, one card per step, switches on release.
    private int scrubId=-1,scrubStart,scrubIndex,weaponSlots,vehicleFlags;
    private int[] scrubSlots=new int[0];
    private float scrubX,scrubStep;
    private boolean scrubButton;
    private Vibrator vibrator;
    private final Runnable rumblePoll=new Runnable() {
        @Override public void run() {
            if(!hapticOn||!(hapticStrength>0f)){rumbleStop();return;}
            if(focused&&vibrator!=null){
                int motors=GameActivity.nativeRumble();
                int peak=Math.max((motors>>>16)&0xFFFF,motors&0xFFFF);
                if(peak>0&&vibrator.hasVibrator()){
                    int amplitude=Math.max(1,Math.min(255,Math.round(255f*(peak/65535f)*hapticStrength)));
                    long now=SystemClock.uptimeMillis();
                    if(!rumbleActive||amplitude!=rumbleAmplitude||now+200>=rumbleUntil){
                        try{
                            vibrator.vibrate(VibrationEffect.createOneShot(1000,amplitude));
                            rumbleActive=true;rumbleAmplitude=amplitude;rumbleUntil=now+1000;
                        }catch(RuntimeException ignored){}
                    }
                }else if(rumbleActive)rumbleStop();
            }
            postDelayed(this,40);
        }
    };
    // Scores: held shows while held, a tap keeps them shown until the next tap.
    private int scoresId=-1;
    private long scoresTime;
    // Pie: More actions or vehicle seats; drag and release, or tap to keep it open.
    private boolean pieOpen,pieDragged,pieSticky;
    private int pieId=-1,pieKind,pieSelected=-1,pieSource=-1,swallowed=-1;
    private int[] pieItems=new int[0];
    private float pieX,pieY,pieR,pieStartX,pieStartY;
    private String pieHint;
    // Let a swipe cross the sector without triggering reload. Once the finger settles,
    // transfer it to TouchInput so the game gets DaddySenseTriggerButtonHeld until UP.
    private final Runnable adamHold=new Runnable() {
        @Override public void run() {
            if(!pieOpen||pieId<0||pieSelected<0||pieItems[pieSelected]!=FIND_ADAM_ITEM||
                !playing||editing||cursorContext!=GameActivity.nativeTouchContext())return;
            int id=pieId;
            closePie();
            if(input.down(id,pieX,pieY,TouchInput.RELOAD,TouchInput.BUTTON,SystemClock.uptimeMillis()))
                haptic(HapticFeedbackConstants.LONG_PRESS);
        }
    };
    // One-time hints.
    private int hintsSeen;
    private String hintText;
    private long hintUntil;
    private final Runnable contextPoll=new Runnable() {
        @Override public void run() {
            syncContext();applyPendingSettings();pollLoadout();
            if(shaderProgress.update(GameActivity.nativeShaderProgress(),SystemClock.uptimeMillis()))invalidate();
            if(!inventoryBarVisible())inventoryBar.hide();
            if(inventoryBar.open)refreshInventory();
            postDelayed(this,100);
        }
    };
    private final Runnable uiPoll=new Runnable() {
        @Override public void run() {
            syncContext();uiInput.poll();
            // Also while a finger points at a list: held beyond its edge, the selection keeps stepping.
            if(uiInput.polling())postOnAnimation(this);
        }
    };
    /** Uptime until which a fresh audio diary keeps its button on the screen; 0 without one. */
    private long diaryUntil, usePromptUntil;
    private final Runnable diaryHide=()->{ diaryUntil=0;layoutDirty=true;invalidate(); };
    private final Runnable useHide=()->{ layoutDirty=true;invalidate(); };
    /** The diary's button leaves in DIARY_FADE_MS, whatever time it had left. */
    private void diaryFades(long begin) {
        diaryUntil=begin+DIARY_FADE_MS;
        removeCallbacks(diaryHide);postDelayed(diaryHide,Math.max(0,diaryUntil-SystemClock.uptimeMillis()));
        postInvalidateDelayed(Math.max(0,begin-SystemClock.uptimeMillis()));
    }
    /** 1 = in full; smaller while the button of a fresh diary fades out. A button the player keeps on the screen stays. */
    private float diaryShown() {
        if(editing||diaryUntil==0||(displayMode(TouchLayout.DIARY)&TouchLayout.ON_SCREEN)!=0)return 1;
        return Math.max(0,Math.min(1,(diaryUntil-SystemClock.uptimeMillis())/(float)DIARY_FADE_MS));
    }
    private boolean reloadRadial,reloadDoubleTap;
    private final ReloadGesture reload=new ReloadGesture();
    private final Runnable weaponHold=new Runnable() {
        @Override public void run() { if(weaponId>=0&&!weaponPicker&&reload.wantsHold())startPicker(); }
    };
    private final Runnable hintCheck=new Runnable() {
        @Override public void run() { offerHint(); }
    };
    // Health/EVE gauge gestures; the original HUD itself is their picture.
    private int vitalsId=-1;
    private float vitalsX,vitalsY;
    private final Runnable vitalsHold=new Runnable() {
        @Override public void run() {
            if(vitalsId<0||!playing||editing)return;
            int id=vitalsId;vitalsId=-1;
            haptic(HapticFeedbackConstants.LONG_PRESS);
            openPie(id,vitalsX,vitalsY,PIE_ACTIONS,-1);
            markHint(HINT_VITALS);
        }
    };

    GameControls(Context context) {
        super(context);
        setFocusable(true);
        setFocusableInTouchMode(true);
        setHapticFeedbackEnabled(true);
        setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_YES);
        for(int i=0;i<utility.length;++i)utility[i]=-1;
        input=new TouchInput(new TouchInput.Sink() {
            @Override public void submit(float x,float y,float dx,float dy,int held) {
                if((x!=0||y!=0)&&styleMoveLogs++<12)
                    android.util.Log.i("BioShock2","[touch-style] move x="+x+" y="+y);
                if((dx!=0||dy!=0)&&styleLookLogs++<12)
                    android.util.Log.i("BioShock2","[touch-style] look dx="+dx+" dy="+dy);
                if((held&3)!=styleFireHeld&&styleFireLogs++<24)
                    android.util.Log.i("BioShock2","[touch-style] fire held="+(held&3));
                int keyChanges=(held^styleActionHeld)&(TouchInput.LOG|TouchInput.HEAL|TouchInput.HACK|TouchInput.DUCK|TouchInput.CONTAINER1|TouchInput.RELOAD|TouchInput.TK_SHIELD);
                if(keyChanges!=0&&styleActionLogs++<32)
                    android.util.Log.i("BioShock2","[touch-keys] mask="+Integer.toUnsignedString(held)+" changed="+Integer.toUnsignedString(keyChanges));
                styleActionHeld=held;
                styleFireHeld=held&3;
                if(!GameActivity.nativeTouch(x,y,dx,dy,held,cursorContext)) { input.cancel();syncContext(); }
                updateGyro();
            }
            @Override public void gyroLook(float x,float y,float dx,float dy,int held) {
                if(!GameActivity.nativeTouchGyro(x,y,dx,dy,held,cursorContext)) { input.cancel();syncContext(); }
                updateGyro();
            }
            @Override public boolean stick(float x,float y) { return GameActivity.nativeTouchStick(x,y,cursorContext); }
            @Override public void reset() { GameActivity.nativeTouchReset(); }
        });
        uiInput=new UiTouchInput(new UiTouchInput.Sink() {
            float validX,validY;
            boolean hasPoint;
            private boolean rawPointer(float x,float y) {
                return getWidth()>0&&getHeight()>0&&GameActivity.nativePointer(x/getWidth(),y/getHeight(),false);
            }
            @Override public boolean begin(float x,float y) {
                nativeMenuGeometry(dp,getHeight());
                // A DOWN in a letterbox is never made into a menu contact.
                hasPoint=rawPointer(x,y);
                if(!hasPoint)return false;
                validX=x;validY=y;
                return GameActivity.nativeUiBegin(cursorContext);
            }
            @Override public int control() { return GameActivity.nativeUiControl(cursorContext); }
            @Override public boolean pointer(float x,float y) {
                if(rawPointer(x,y)){validX=x;validY=y;hasPoint=true;return true;}
                if(!hasPoint)return false;
                // Project each axis independently onto the fitted viewport, so
                // an out-of-fit slider drag still reaches either horizontal end.
                // Successful intermediate MOVEs coalesce in the native queue.
                float[] target={x,y};
                for(int axis=0;axis<2;axis++) {
                    float good=axis==0?validX:validY, bad=target[axis];
                    for(int i=0;i<24;i++) {
                        float mid=good+(bad-good)*.5f;
                        if(mid==good||mid==bad)break;
                        if(rawPointer(axis==0?mid:validX,axis==1?mid:validY))good=mid;
                        else bad=mid;
                    }
                    if(axis==0)validX=good;else validY=good;
                }
                return rawPointer(validX,validY);
            }
            @Override public boolean button(boolean down) {
                return GameActivity.nativeTouch(0,0,0,0,down?TouchInput.FIRE:0,cursorContext);
            }
            @Override public boolean scroll(int rows) { return GameActivity.nativeUiScroll(rows,cursorContext); }
            @Override public boolean menuStep(int key,int count) {
                return GameActivity.nativeUiMenuStep(key,count,cursorContext);
            }
            @Override public int menuPage() { return GameActivity.nativeUiMenuPage(); }
            @Override public void menuLog(String message) {
                android.util.Log.i("BioShock2",message);
                GameActivity.nativeUiMenuLog(message);
            }
            @Override public void reset() { GameActivity.nativeTouchReset(); }
            @Override public int comboHit(float x,float y,int[] out) {
                return getWidth()>0&&getHeight()>0?nativeComboHit(x/getWidth(),y/getHeight(),out):-1;
            }
            @Override public float[] comboArrow(int row,int dir) {
                float[] out=new float[2];
                if(getWidth()<=0||getHeight()<=0||!nativeComboArrow(row,dir,out))return null;
                return new float[]{out[0]*getWidth(),out[1]*getHeight()}; // pointer() takes view px, like mapZoomPoint
            }
            @Override public int mapHit(float x,float y) {
                return getWidth()>0&&getHeight()>0?nativeMapHit(x/getWidth(),y/getHeight()):0;
            }
            @Override public float[] mapZoomPoint() {
                float[] out=new float[2];
                if(getWidth()<=0||getHeight()<=0||!nativeMapZoomPoint(out))return null;
                return new float[]{out[0]*getWidth(),out[1]*getHeight()};
            }
        });
        sensors=(SensorManager)context.getSystemService(Context.SENSOR_SERVICE);
        vibrator=context.getSystemService(Vibrator.class);
        gyro=sensors==null?null:sensors.getDefaultSensor(Sensor.TYPE_GYROSCOPE);
        bs2Touch=new Bs2TouchControls(this);
        bs2Picker=new Bs2StylePicker(this);
        reloadSettings();
    }
    private GameActivity activity() { return (GameActivity)getContext(); }
    private PortPreferences preferences() { return activity().portSettings(); }
    private String text(String english,String russian) {
        PortPreferences p=preferences();
        return p==null||"RUS".equals(p.getString("language","RUS"))?russian:english;
    }
    // EquipWeapon1-8 order: ShockPlayer AllPossibleWeaponClassNames. Plasmids are user-assigned.
    private static final String[] WHEEL_WEAPON_EN={
        "Drill","Rivet Gun","Hack Tool","Machine Gun","Research Camera","Shotgun","Speargun","Launcher"};
    private static final String[] WHEEL_WEAPON_RU={
        "Бур","Клепальный молоток","Инструмент взлома","Пулемет",
        "Исследовательская камера","Дробовик","Самострел","Гранатомет"};
    String bs2WheelLabel(int category,int slot) {
        if(loadout.known)return loadout.name(category,slot,!"Pause".equals(text("Pause","")));
        if(category!=0)return text("Plasmid "+(slot+1),"Плазмид "+(slot+1));
        if(slot<0||slot>=WHEEL_WEAPON_EN.length)return "";
        return text(WHEEL_WEAPON_EN[slot],WHEEL_WEAPON_RU[slot]);
    }
    /** Display text for a Bs2TouchModel label or preset name. The model string stays the id. */
    String bs2ButtonLabel(String id) {
        if(id==null)return "";
        switch(id) {
        case "Pause":return text("Pause","Пауза");
        case "Classic":return text("Classic","Классика");
        case "Menu":return text("Menu","Меню");
        case "Plasmid":return text("Plasmid","Плазмид");
        case "Plasmid fire":return text("Plasmid fire","Огонь плазм.");
        case "Move":return text("Move","Движение");
        case "Heal":return text("Heal","Лечение");
        case "Hack":return text("Hack","Взлом");
        case "Use":return text("Use","Действие");
        case "Reload":return text("Reload","Перезарядка");
        case "Look":return text("Look","Обзор");
        case "Jump":return text("Jump","Прыжок");
        case "Weapon":return text("Weapon","Оружие");
        case "Weapon fire":return text("Weapon fire","Огонь");
        default:return id;
        }
    }
    void setSettingsAction(Runnable action) { settingsAction=action; }
    void setPauseAction(java.util.function.BooleanSupplier action) { pauseAction=action; }
    void reloadSettings() {
        release();settingsPending=false;
        dp=getResources().getDisplayMetrics().density;
        PortPreferences p=preferences();
        int deadZone=PortPreferences.STICK_DEAD_ZONE_DEFAULT;
        if(p!=null) {
            sensitivity=clamp(p.getFloat("touchSensitivity",.22f),.04f,3);
            scale=clamp(p.getFloat("touchScale",1),.65f,1.6f);
            opacity=clamp(p.getFloat("touchOpacity",OPACITY_DEFAULT),.2f,1);
            deadZone=p.getInt("touchStickDeadZone",PortPreferences.STICK_DEAD_ZONE_DEFAULT);
            if(!PortPreferences.validStickDeadZone(deadZone))deadZone=PortPreferences.STICK_DEAD_ZONE_DEFAULT;
            stickVisibility=p.getInt("touchStickVisibility",PortPreferences.STICK_TOUCHING);
            if(stickVisibility<PortPreferences.STICK_HIDDEN||stickVisibility>PortPreferences.STICK_ALWAYS)
                stickVisibility=PortPreferences.STICK_TOUCHING;
            staticStick=p.getBoolean("touchStaticStick",false);
            showWeaponBar=p.getBoolean("touchWeaponBar",false);
            uiScale=TouchLayout.clampUiScale(p.getFloat("uiScale",TouchLayout.defaultUiScale(getResources().getConfiguration().smallestScreenWidthDp)));
            leftHanded=p.getBoolean("touchLeftHanded",false);
            migrateControls(p);
            TouchLayout.preset=Math.max(0,Math.min(2,p.getInt("touchPreset",0)));
            buttonCount=TouchLayout.BUTTON_COUNTS[Math.max(0,Math.min(2,p.getInt("touchButtonCount",0)))];
            twoSwitches=p.getInt("touchSwitch",0)==1;
            fireCamera=Math.max(0,Math.min(2,p.getInt("touchFireCamera",0)));
            showMore=p.getBoolean("touchMore",false);
            reloadRadial=p.getBoolean("reloadRadial",false);
            reloadDoubleTap=p.getBoolean("reloadDoubleTap",false);
            vitalsControl=p.getBoolean("touchVitals",true);
            TouchLayout.hudOffset=GameActivity.hudOffset(p)/100f;
            boolean enabledPref=p.getBoolean("touchEnabled",true);
            int stored=p.getInt("touchScheme",enabledPref?1:0);
            if(stored<0||stored>3)stored=enabledPref?1:0;
            if(stored>1)stored=1;
            if(enabledPref&&stored==0)stored=1;
            touchEnabled=enabledPref;
            touchScheme=stored;
            hapticOn=p.getBoolean("haptic",true);
            hapticStrength=clamp(p.getFloat("hapticStrength",1f),0f,1f);
            touchAimAssist=p.getBoolean("touchAimAssist",true);
            showUse=p.getBoolean("touchUse",true);
            showDiary=p.getBoolean("touchDiary",false);
            touchPrompts=p.getBoolean("touchPrompts",true);
            invertY=p.getBoolean("touchInvertY",false);
            gyroMode=Math.max(0,Math.min(4,p.getInt("touchGyro",0)));
            profileOverride=Math.max(0,Math.min(4,p.getInt("touchVehicleProfile",0)));
            gyroSensitivity=clamp(p.getFloat("touchGyroSensitivity",1),.1f,5);
            hintsSeen=p.getInt("touchHints",0);
        }
        if(bs2Touch!=null)bs2Touch.configure(p==null?0:p.getInt("bs2TouchPreset",0));
        loadCustomLayout(p);
        GameActivity.nativeTouchOptions(touchEnabled,!touchEnabled&&p!=null?p.getInt("hintPictures",-1):touchPrompts?1:0);
        GameActivity.nativeTouchAim(touchAimAssist);
        GameActivity.nativePadAim(p==null||p.getBoolean("padAimAssist",true));
        startRumble();
        input.configure(60*scale*dp,cameraCounts(sensitivity)/dp,
            p==null?1:clamp(p.getFloat("touchAltSensitivity",1),.1f,3),invertY);
        input.deadZone(deadZone);
        input.density(dp);
        input.acceleration(p==null||p.getBoolean("touchAcceleration",true));
        input.fireCamera(fireCamera);
        uiInput.configure(ViewConfiguration.get(getContext()).getScaledTouchSlop(),24*dp*uiScale);
        uiInput.configureMenu(16*dp,48*dp);
        int observed=GameActivity.nativeTouchVehicle();
        authoritative=observed>=0;
        profile=profileOverride>0?profileOverride:Math.max(0,observed);
        readDetails();
        setContentDescription(text("Touch controls. Drag on the right to look; tap screen center to use, hold it to hack.",
            "Сенсорное управление. Ведите пальцем справа для обзора; касание центра — действие, удержание — взлом."));
        layoutDirty=true;updateGyro(); invalidate();
    }
    private void migrateControls(PortPreferences p) {
        if(!ControlsMigration.run(p))return;
        android.util.Log.i("BioShock2","[touch-layout] settings moved to version "+ControlsMigration.VERSION+", separate switch button="+p.getInt("touchSwitch",0));
        activity().savePortSettings(null);
    }
    Loadout loadout() { return loadout; }
    /** Five times a second: new weapons and plasmids bring their buttons and hints. */
    private void pollLoadout() {
        if(++loadoutPolls%2!=0)return;
        String now;
        try { now=GameActivity.nativeTouchLoadout(); } catch(UnsatisfiedLinkError absent) { return; }
        if(now==null||now.equals(loadout.text))return;
        Loadout before=loadout;loadout=new Loadout(now);
        if(before.telekinesisEquipped()!=loadout.telekinesisEquipped()) {
            layoutDirty=true;
            if(!loadout.telekinesisEquipped())input.releaseShield();
        }
        for(int category=0;category<2;++category)
            slots.reported(category,loadout.current(category),before.count(category)==loadout.count(category));
        if(before.known!=loadout.known||before.count(0)!=loadout.count(0)||before.count(1)!=loadout.count(1)) {
            android.util.Log.i("BioShock2","[touch-loadout] "+now);
            layoutDirty=true;
            removeCallbacks(hintCheck);postDelayed(hintCheck,1500);
        }
        invalidate();
    }
    String wheelTitle(int category) { return category==0?text("Weapon","Оружие"):text("Plasmid","Плазмид"); }
    void pickerTick(boolean strong) { if(strong)haptic(HapticFeedbackConstants.LONG_PRESS);else weaponTick(); }
    private int swipeBase(int category) {
        return Math.max(0,slots.current(category,loadout.current(category),SystemClock.uptimeMillis()));
    }
    void pickerSwipeStart(int button) {
        swipeGestureCategory=button==SwitchGesture.PLASMID?Loadout.PLASMIDS:Loadout.WEAPONS;
        swipeGestureOrigin=swipeBase(swipeGestureCategory);swipeGestureOffset=0;
    }
    /** The finger went steps further (back is negative) on the wheel of category. */
    void pickerSwipe(int category,int steps) {
        if(category<0||steps==0)return;
        if(category!=swipeGestureCategory) {
            swipeGestureCategory=category;swipeGestureOrigin=swipeBase(category);swipeGestureOffset=0;
        }
        int slot=loadout.stepFrom(category,swipeGestureOrigin,swipeGestureOffset+steps);
        if(slot<0)return;
        swipeGestureOffset+=steps;
        slots.swipe(category,slot,SystemClock.uptimeMillis());
        markHint(category==0?HINT_WEAPONS2:HINT_PLASMIDS2);
        weaponTick();
        swipeSend.run();
    }
    void pickerSelect(int category,int slot) {
        selectSlot(category,slot);
        markHint(category==0?HINT_WEAPONS2:HINT_PLASMIDS2);
    }
    private void selectSlot(int category,int slot) {
        if(slot>=0&&slots.pick(category,slot,loadout.current(category),SystemClock.uptimeMillis())&&
            !GameActivity.nativeBs2Select(category,slot,cursorContext))slots.refused(category);
    }
    void pickerResult(int button,int result) {
        if(button!=SwitchGesture.SWITCH){bs2SelectorTap(button);return;}
        switch(result) {
        case SwitchGesture.TAP:showHint(switchHint());return;
        case SwitchGesture.NEXT_PLASMID:input.pulseDelayed(TouchInput.BOARD,100);break;
        case SwitchGesture.PREVIOUS_PLASMID:activity().pulseExtraTouchKey(TouchInput.BEST,'Z',cursorContext);break;
        default:
            // By the slot, not by the wheel key: the game's own wheel step depends on its last mouse mode.
            int slot=loadout.step(0,result==SwitchGesture.NEXT_WEAPON?1:-1);
            if(slot>=0)selectSlot(Loadout.WEAPONS,slot);
            else if(!loadout.known)input.pulse(result==SwitchGesture.NEXT_WEAPON?TouchInput.PREVIOUS:TouchInput.NEXT);
        }
        weaponTick();
    }
    private String switchHint() {
        return text("Reload and plasmid buttons now switch with swipes; this saved switch button is optional.",
            "Кнопки перезарядки и плазмида теперь переключают смахиванием; эта старая кнопка необязательна.");
    }
    void requestSettingsReload() { settingsPending=true;applyPendingSettings(); }
    private void applyPendingSettings() {
        // A native UI click can still await mouse-poll acknowledgement after Android UP.
        if(settingsPending&&!editing&&(cursorContext&3)!=3&&menuId<0&&!input.hasContacts()&&!imeRequested)reloadSettings();
    }
    private static float clamp(float value,float minimum,float maximum) {
        return Math.max(minimum,Math.min(maximum,value));
    }
    void release() {
        inventoryBar.cancel();
        hideKeyboard();releaseInput();
    }
    /** GameActivity: the input devices may have changed. */
    void inputDevicesChanged() { if(bs2Touch!=null)bs2Touch.devicesChanged(); }
    /** Setting "touchEnabled": the player wants the buttons on the screen. */
    boolean touchShown() { return touchEnabled; }
    private boolean passiveGameplayTouch() {
        boolean next=bs2Touch!=null&&bs2Touch.passive()&&playing&&!editing;
        if(next!=gameplayTouchPassive) {
            gameplayTouchPassive=next;
            if(next) {
                inventoryBar.cancel();
                releaseInput();
                updateGyro();
            }
        }
        return next;
    }
    private void releaseInput() {
        if(bs2Touch!=null)bs2Touch.cancel();
        if(bs2Picker!=null)bs2Picker.cancel();
        removeCallbacks(uiPoll);removeCallbacks(weaponHold);removeCallbacks(vitalsHold);removeCallbacks(ammoHold);removeCallbacks(centerHold);vitalsId=ammoId=centerId=-1;centerHeld=false;
        // Every exit (cancel, focus, menu, scene, lifecycle) closes the radial without equipping.
        if((reload.exit()&ReloadGesture.CLOSED)!=0)GameActivity.nativeRadialAim(-1,0);
        if(weaponPicker&&(weaponSlots&PICKER_ACTIVE)!=0)GameActivity.nativeTouchWeapon(7,15,cursorContext);
        if(uiInput!=null)uiInput.cancel();
        if(input!=null) input.cancel();
        menuId=editId=pinchId=toolId=toolPressed=mapPinchId=-1;mapPinchDone=false;
        weaponId=scoresId=swallowed=scrubId=-1;weaponPicker=false;
        for(int i=0;i<utility.length;++i)utility[i]=-1;
        removeCallbacks(adamHold);pieOpen=false;pieId=-1;pieSelected=-1;
        sensorTime=0; gyroActive=false; stopGyro(); invalidate();
    }
    void hideKeyboard() {
        if(!imeRequested&&!imeWasVisible)return;
        ++imeSession;
        imeRequested=imeWasVisible=false;
        InputMethodManager manager=(InputMethodManager)getContext().getSystemService(Context.INPUT_METHOD_SERVICE);
        if(manager!=null) {
            manager.restartInput(this);
            manager.hideSoftInputFromWindow(getWindowToken(),0);
        }
    }
    private boolean textUi(long context) {
        return authoritative&&(context&3)==3&&context==cursorContext&&context==GameActivity.nativeTouchContext();
    }
    private void showKeyboard() {
        syncContext();if(!textUi(cursorContext))return;
        if(imeRequested){hideKeyboard();return;}
        releaseInput();++imeSession;imeRequested=true;
        if(!requestFocus()){imeRequested=false;return;}
        final long context=cursorContext;
        final InputMethodManager manager=(InputMethodManager)getContext().getSystemService(Context.INPUT_METHOD_SERVICE);
        if(manager==null){imeRequested=false;return;}
        manager.restartInput(this);
        post(new Runnable(){@Override public void run(){if(imeRequested&&textUi(context))manager.showSoftInput(GameControls.this,InputMethodManager.SHOW_IMPLICIT);}});
    }
    @Override public boolean onCheckIsTextEditor() { return imeRequested&&authoritative&&(cursorContext&3)==3; }
    @Override public InputConnection onCreateInputConnection(EditorInfo info) {
        if(!onCheckIsTextEditor())return null;
        info.inputType=InputType.TYPE_CLASS_TEXT|InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS;
        info.imeOptions=EditorInfo.IME_ACTION_DONE|EditorInfo.IME_FLAG_NO_EXTRACT_UI|
            EditorInfo.IME_FLAG_NO_FULLSCREEN|EditorInfo.IME_FLAG_NO_PERSONALIZED_LEARNING;
        info.initialSelStart=info.initialSelEnd=0;
        final long context=cursorContext;
        final long session=++imeSession;
        final TouchText text=new TouchText(new TouchText.Sink(){
            @Override public boolean commit(String value){return GameActivity.nativeText(value,context);}
            @Override public boolean delete(int before){return GameActivity.nativeDelete(before,context);}
        });
        return new BaseInputConnection(this,false) {
            private boolean ready(){if(imeRequested&&session==imeSession&&textUi(context))return true;if(session==imeSession)hideKeyboard();return false;}
            @Override public boolean commitText(CharSequence value,int position){return ready()&&position==1&&text.commit(value);}
            @Override public boolean setComposingText(CharSequence value,int position){return ready()&&position==1&&text.compose(value);}
            @Override public boolean finishComposingText(){return ready()&&text.finish();}
            @Override public boolean deleteSurroundingText(int before,int after){return ready()&&text.delete(before,after);}
            @Override public boolean deleteSurroundingTextInCodePoints(int before,int after){return ready()&&text.deleteCodePoints(before,after);}
            @Override public CharSequence getTextBeforeCursor(int length,int flags){return ready()?text.before(length):"";}
            @Override public CharSequence getTextAfterCursor(int length,int flags){return "";}
            @Override public CharSequence getSelectedText(int flags){return null;}
            @Override public int getCursorCapsMode(int modes){return 0;}
            @Override public boolean performEditorAction(int action) {
                if(!ready())return false;
                boolean result=text.finish();hideKeyboard();return result;
            }
            @Override public boolean sendKeyEvent(KeyEvent event) {
                if(!ready())return false;
                int code=event.getKeyCode();
                if(code==KeyEvent.KEYCODE_DEL)return event.getAction()!=KeyEvent.ACTION_DOWN||text.backspace();
                if(code==KeyEvent.KEYCODE_ENTER||code==KeyEvent.KEYCODE_BACK) {
                    if(event.getAction()==KeyEvent.ACTION_DOWN)return performEditorAction(EditorInfo.IME_ACTION_DONE);
                    return true;
                }
                int unicode=event.getUnicodeChar();
                return event.getAction()==KeyEvent.ACTION_DOWN&&unicode>0&&text.commit(new String(Character.toChars(unicode)));
            }
        };
    }
    @Override public boolean onKeyPreIme(int code,KeyEvent event) {
        if(code==KeyEvent.KEYCODE_BACK&&imeRequested) {
            if(event.getAction()==KeyEvent.ACTION_UP)hideKeyboard();
            return true;
        }
        return super.onKeyPreIme(code,event);
    }
    private void mode(boolean next) {
        if(authoritative||(cursorContext&3)==1)return;
        release(); playing=next;layoutDirty=true;
        if(!next) {
            pointerLatched=true;pointerIdleAt=SystemClock.uptimeMillis();
            android.util.Log.i("BioShock2","[touch] pointer latch context="+cursorContext);
        } else pointerLatched=false;
        if(next&&pausedByControl) { input.pulse(TouchInput.PAUSE); pausedByControl=false; }
        if(next&&layoutPending&&(cursorContext&2)==0)editLayout();
        updateGyro(); invalidate();
    }
    void editLayout() {
        release(); editing=true;layoutPending=false;layoutDirty=true;resetDeadline=0;
        savePanelSettings();
        editControl=TouchLayout.FIRE;
        invalidate();
        announceForAccessibility(text("Drag a control. Tap Done to save.","Перетащите кнопки. Нажмите «Готово» для сохранения."));
    }
    void requestLayoutEditor() { layoutPending=true;syncContext(); }
    boolean canOfferInputPrompt() { return !editing&&!pieOpen&&!imeRequested&&menuId<0&&!input.hasContacts()&&(cursorContext&3)!=1; }
    boolean usesAndroidPointer() { return editing||imeRequested; }
    @Override public void onPointerCaptureChange(boolean captured) {
        super.onPointerCaptureChange(captured);
        activity().pointerCaptureChanged(captured);
    }
    @Override public boolean dispatchKeyEventPreIme(KeyEvent event) {
        if (PhysicalMouse.isMouseNavigation(event)) return true;
        // A hardware IME may consume printable keys before the Activity ever sees them.
        // Leave composition to the IME when the player actually requested text entry.
        if (!imeRequested && !editing && KeyboardBindings.alphabeticDevice(event)) {
            if (activity().extraKeyboardBinding(event)) return true;
            if (event.isPrintingKey() && activity().dispatchKeyEvent(event)) return true;
        }
        return super.dispatchKeyEventPreIme(event);
    }
    boolean handleBack() {
        if(imeRequested) { hideKeyboard();return true; }
        if(editing) { finishEditing(false);return true; }
        if(pieOpen) { closePie();return true; }
        return false;
    }
    private void loadCustomLayout(PortPreferences p) {
        Arrays.fill(customX,Float.NaN);Arrays.fill(customY,Float.NaN);
        Arrays.fill(customSize,0);Arrays.fill(customDisplay,-1);Arrays.fill(customOpacity,0);
        inventoryOpacity=p==null?100:Math.max(20,Math.min(100,p.getInt(TouchLayout.INVENTORY_OPACITY,100)));
        if(p==null)return;
        for(int i=0;i<TouchLayout.COUNT;++i) {
            String name=TouchLayout.NAMES[i];
            float x=p.getFloat("touchX"+name,Float.NaN),y=p.getFloat("touchY"+name,Float.NaN);
            if(x>=0&&x<=1&&y>=0&&y<=1){customX[i]=x;customY[i]=y;}
            int size=p.getInt("touchSize"+name,0),mode=p.getInt("touchDisplay"+name,-1);
            if(size>=TouchLayout.MIN_DP&&size<=TouchLayout.MAX_DP)customSize[i]=size;
            int visible=i==TouchLayout.INVENTORY?0:p.getInt("touchOpacity"+name,0);
            if(visible>=10&&visible<=100)customOpacity[i]=visible;
            if(TouchLayout.validDisplay(mode))customDisplay[i]=i==TouchLayout.MORE?mode&TouchLayout.ON_SCREEN:mode;
        }
    }
    private void finishEditing(boolean save) {
        release(); editing=false;layoutDirty=true;
        if(editOptions!=null)editOptions.dismiss();
        PortPreferences p=preferences();
        if(save&&p!=null) {
            for(int i=0;i<TouchLayout.COUNT;++i) {
                if(i!=TouchLayout.INVENTORY)p.put("touchOpacity"+TouchLayout.NAMES[i],customOpacity[i]>0?Integer.toString(customOpacity[i]):"");
                boolean custom=!Float.isNaN(customX[i]);
                p.put("touchX"+TouchLayout.NAMES[i],custom?Float.toString(customX[i]):"");
                p.put("touchY"+TouchLayout.NAMES[i],custom?Float.toString(customY[i]):"");
                p.put("touchSize"+TouchLayout.NAMES[i],customSize[i]>0?Integer.toString(customSize[i]):"");
                p.put("touchDisplay"+TouchLayout.NAMES[i],customDisplay[i]>=0?Integer.toString(customDisplay[i]):"");
            }
            p.put(TouchLayout.INVENTORY_OPACITY,inventoryOpacity==100?"":Integer.toString(inventoryOpacity));
            activity().savePortSettings(null);
        } else { restorePanelSettings(p);loadCustomLayout(p); }
        panelBefore=null;
        applyPendingSettings();
        updateGyro(); invalidate();
    }
    private void resetLayout() {
        long now=SystemClock.uptimeMillis();
        if(now>resetDeadline) {
            resetDeadline=now+RESET_CONFIRM_MS;postInvalidateDelayed(RESET_CONFIRM_MS);
            announceForAccessibility(text("Tap Reset again to confirm.","Нажмите «Сброс» ещё раз для подтверждения."));
            invalidate(); return;
        }
        clearOwnLayout();
        resetDeadline=0;
    }
    @Override public WindowInsets onApplyWindowInsets(WindowInsets insets) {
        inventoryBar.cancel();
        releaseInput();
        boolean shown;
        if(Build.VERSION.SDK_INT>=30) {
            android.graphics.Insets bars=insets.getInsets(WindowInsets.Type.systemBars());
            safe.set(bars.left,bars.top,bars.right,bars.bottom);
            shown=insets.isVisible(WindowInsets.Type.ime());
        } else {
            int bottom=insets.getSystemWindowInsetBottom(),stableBottom=insets.getStableInsetBottom();
            shown=bottom>stableBottom;
            safe.set(insets.getSystemWindowInsetLeft(),insets.getSystemWindowInsetTop(),
                insets.getSystemWindowInsetRight(),Math.min(bottom,stableBottom));
        }
        if(shown)imeWasVisible=true;
        else if(imeWasVisible)hideKeyboard();
        bottomGestureInset=Build.VERSION.SDK_INT>=29?insets.getSystemGestureInsets().bottom:0;
        if(Build.VERSION.SDK_INT>=28) {
            DisplayCutout cutout=insets.getDisplayCutout();
            if(cutout!=null) {
                safe.left=Math.max(safe.left,cutout.getSafeInsetLeft());
                safe.top=Math.max(safe.top,cutout.getSafeInsetTop());
                safe.right=Math.max(safe.right,cutout.getSafeInsetRight());
                safe.bottom=Math.max(safe.bottom,cutout.getSafeInsetBottom());
            }
        }
        layoutDirty=true;invalidate(); return insets;
    }
    @Override protected void onSizeChanged(int width,int height,int oldWidth,int oldHeight) {
        release(); layoutDirty=true; super.onSizeChanged(width,height,oldWidth,oldHeight);
    }
    @Override public void onWindowFocusChanged(boolean value) {
        super.onWindowFocusChanged(value); focused=value;
        if(!value) release(); else updateGyro();
    }
    @Override protected void onDetachedFromWindow() {
        if(editing)finishEditing(false);
        removeCallbacks(contextPoll);removeCallbacks(uiPoll);removeCallbacks(hintCheck);removeCallbacks(rumblePoll);removeCallbacks(useHide);
        removeCallbacks(swipeSend);slots.dropPending();
        rumbleStop();release();super.onDetachedFromWindow();
    }
    @Override protected void onAttachedToWindow() { super.onAttachedToWindow();post(contextPoll);startRumble(); }
    private boolean covered;
    private void syncContext() {
        passiveGameplayTouch();
        long context=GameActivity.nativeTouchContext();
        int observed=GameActivity.nativeTouchVehicle();
        authoritative=observed>=0;
        int nextProfile=profileOverride>0?profileOverride:Math.max(0,observed);
        if(profile!=nextProfile){profile=nextProfile;layoutDirty=true;invalidate();}
        readDetails();
        boolean nowCovered=(vehicleFlags&CONTEXT_COVERED)!=0;
        if(context!=cursorContext||nowCovered!=covered) {
            covered=nowCovered;
            int pickerId=weaponId;
            boolean keepPicker=weaponPicker&&(weaponSlots&PICKER_ACTIVE)!=0&&(context&3)==3;
            cursorContext=context;
            if(uiInput!=null)uiInput.contextChanged();
            pointerLatched=false;pointerIdleAt=0;
            if(keepPicker)weaponPicker=false;
            release();playing=(context&3)==2&&!covered;pausedByControl=false;
            // A swipe that still waited for its turn belongs to the scene it was made in.
            if(!playing){removeCallbacks(swipeSend);slots.dropPending();}
            if(keepPicker){weaponId=pickerId;weaponPicker=true;pickerRow=-1;weaponStick(weaponLastX,weaponLastY);}
            if(editing&&!playing)finishEditing(false);
            layoutDirty=true;updateGyro();invalidate();
            removeCallbacks(hintCheck);
            if(playing&&!editing)postDelayed(hintCheck,1500);
        } else restoreGameplayOverlay();
        if(layoutPending&&(context&3)==2&&!covered&&(vehicleFlags&CONTEXT_CINEMATIC)==0)editLayout();
    }
    /** Menu to Play stays a 12s idle latch. ShowCursor (input.c void_input_cursor_visible)
     * only stores flags 2|shown, and BS2 hides the cursor in both the Flash menu and Adonis,
     * so the context word never publishes a menu-to-level edge. void_touch_game_read returns 0
     * (bioshock_touch.c stub) because BS2_BS1_HOOKS is 0; touch_movie_menu is inside that gate
     * and reads BS1 addresses. render10 depth-versus-UI is not visible to Java. No new guest hook. */
    private void restoreGameplayOverlay() {
        if(!pointerLatched||pausedByControl||editing||covered||(cursorContext&3)!=2)return;
        if(input.hasContacts()){pointerIdleAt=SystemClock.uptimeMillis();return;}
        long now=SystemClock.uptimeMillis();
        if(pointerIdleAt==0)pointerIdleAt=now;
        if(now-pointerIdleAt<12000)return;
        pointerLatched=false;playing=true;layoutDirty=true;
        updateGyro();invalidate();
        android.util.Log.i("BioShock2","[touch] gameplay overlay restored context="+cursorContext);
    }
    /** Weapon bar and vehicle details, which change without a new input context. */
    private void readDetails() {
        long details=GameActivity.nativeTouchDetails();
        int changedHands=weaponSlots^(int)details;
        if((changedHands&(HUD_MAP|HANDS_MASK))!=0){layoutDirty=true;invalidate();}
        if((changedHands&(15<<WEAPON_IMAGE_SHIFT))!=0)invalidate();
        weaponSlots=(int)details;
        int flags=(int)(details>>>32);
        long now=SystemClock.uptimeMillis();
        usePromptUntil=TouchVisibility.keepUseUntil(flags,usePromptUntil,now);
        if((flags&CONTEXT_VALID)!=0&&(flags&(CONTEXT_USE|CONTEXT_HACK))==0&&usePromptUntil>now) {
            removeCallbacks(useHide);postDelayed(useHide,usePromptUntil-now);
        } else removeCallbacks(useHide);
        if((((vehicleFlags^flags)&(CONTEXT_CINEMATIC|CONTEXT_VITALS))!=0||(changedHands&HANDS_PLASMID)!=0)&&playing) {
            removeCallbacks(hintCheck);
            postDelayed(hintCheck,1500);
        }
        if(flags!=vehicleFlags){
            int restricted=CONTEXT_CINEMATIC; // MovementOnly retains the movement contact.
            boolean enteringScene=(~vehicleFlags&flags&restricted)!=0;
            if((~vehicleFlags&flags&CONTEXT_DIARY_NEW)!=0) {
                diaryFades(SystemClock.uptimeMillis()+DIARY_MS);
                android.util.Log.i("BioShock2","[touch-diary] new diary: the button shows for "+DIARY_MS+" ms");
            }
            if((~vehicleFlags&flags&CONTEXT_DIARY_PLAYED)!=0&&diaryFresh()&&diaryShown()==1) {
                diaryFades(SystemClock.uptimeMillis());
                android.util.Log.i("BioShock2","[touch-diary] the diary plays: the button fades out");
            }
            vehicleFlags=flags;
            if(!TouchVisibility.showShield(flags,loadout.telekinesisEquipped()))input.releaseShield();
            if(enteringScene&&playing) {
                if(editing&&(flags&CONTEXT_CINEMATIC)!=0)finishEditing(false);
                else if(!editing)releaseInput();
            }
            layoutDirty=true;updateGyro();invalidate();
        }
        checkUse();
    }
    /** The Use button comes and goes by the flags, by the clock and by the finger on it: only its change needs a new layout. */
    private void checkUse() {
        if(!layoutDirty&&visible(TouchLayout.USE)!=useVisible) { layoutDirty=true;invalidate(); }
    }
    private boolean deploys() { return !editing&&profile!=0&&(vehicleFlags&VEHICLE_DEPLOY)!=0; }
    private float width() { return Math.max(1,getWidth()-safe.left-safe.right); }
    private float height() { return Math.max(1,getHeight()-safe.top-safe.bottom); }

    /** BioShock actions: obsolete UT3 controls keep their saved ids but stay hidden. */
    private int slotMask(int control) {
        return AssignableActions.MASKS[AssignableActions.index(preferences(), control-TouchLayout.BUTTON1+1)];
    }
    private boolean assigned(int control) { return control>=TouchLayout.BUTTON1&&control<=TouchLayout.BUTTON3; }
    private void pulseAction(int mask) {
        int vk=AssignableActions.extraVk(mask);
        if(vk!=0)activity().pulseExtraTouchKey(mask,vk,cursorContext);
        else input.pulseDelayed(mask,100);
    }
    private int action(int control) {
        if(assigned(control))return slotMask(control);
        switch(control) {
        case TouchLayout.FIRE:case TouchLayout.FIRE2:return TouchInput.FIRE;
        case TouchLayout.ALT:case TouchLayout.ALT2:return TouchInput.ALT;
        case TouchLayout.SWITCH:return SWITCH_ITEM;
        case TouchLayout.EVE:return EVE_ITEM;
        case TouchLayout.MELEE:return TouchInput.MELEE;
        case TouchLayout.TK_SHIELD:return TouchInput.TK_SHIELD;
        case TouchLayout.JUMP:return TouchInput.JUMP;
        case TouchLayout.DUCK:return TouchInput.DUCK;
        case TouchLayout.USE:return TouchInput.USE;
        case TouchLayout.WEAPON:return TouchInput.RELOAD;
        case TouchLayout.BOARD:return TouchInput.BOARD;
        case TouchLayout.MORE:return MORE;
        case TouchLayout.PAUSE:return TouchInput.PAUSE;
        case TouchLayout.SETTINGS:return SETTINGS;
        case TouchLayout.KEYBOARD:return KEYBOARD;
        case TouchLayout.MODE:return MODE;
        case TouchLayout.AIM:return TouchInput.LOG;
        case TouchLayout.RESCUE:return TouchInput.RESCUE;
        case TouchLayout.DIARY:return DIARY_ITEM;
        case TouchLayout.HARVEST:return TouchInput.HEAL;
        case TouchLayout.REROLL:return TouchInput.RELOAD;
        case TouchLayout.HACK:return TouchInput.HACK;
        case TouchLayout.PREVIOUS:return TouchInput.PREVIOUS;
        case TouchLayout.NEXT:return TouchInput.NEXT;
        default:return 0;
        }
    }
    private boolean visible(int control) {
        if(control==TouchLayout.USE&&!TouchVisibility.showUse(vehicleFlags,editing,(input.held()&TouchInput.USE)!=0,
            usePromptUntil,SystemClock.uptimeMillis()))return false;
        return baseVisible(control)&&handsAllow(control);
    }
    /**
     * Only what the hands can do: no Fire with empty hands, no weapon/plasmid
     * switch without both, no reload/EVE for the Wrench alone. Without the
     * game's answer every button stays.
     */
    private boolean handsAllow(int control) {
        int hands=weaponSlots;
        if(!editing) {
            if(control==TouchLayout.TK_SHIELD)return TouchVisibility.showShield(vehicleFlags,loadout.telekinesisEquipped());
            if(control==TouchLayout.HACK)return (vehicleFlags&CONTEXT_HACK)!=0;
            if(control==TouchLayout.RESCUE)return (vehicleFlags&CONTEXT_RESCUE)!=0;
            if(control==TouchLayout.DIARY)return (vehicleFlags&CONTEXT_RESCUE)==0;
            if(control==TouchLayout.HARVEST)return (vehicleFlags&CONTEXT_HARVEST)!=0;
            if(control==TouchLayout.REROLL)return (vehicleFlags&CONTEXT_REROLL)!=0;
        }
        if(editing||(hands&HANDS_VALID)==0)return true;
        if(control==TouchLayout.AIM)return (vehicleFlags&CONTEXT_CAN_AIM)!=0;
        boolean holding=(hands&HANDS_HOLDING)!=0,plasmid=(hands&HANDS_PLASMID)!=0;
        if(control==TouchLayout.FIRE||control==TouchLayout.FIRE2)return holding;
        // BS2 dual wield keeps RMB plasmid fire ready without HANDS_PLASMID.
        if(control==TouchLayout.ALT||control==TouchLayout.ALT2||control==TouchLayout.EVE)return !loadout.known||loadout.count(Loadout.PLASMIDS)>0;
        if(control==TouchLayout.BOARD)return !loadout.known||loadout.count(Loadout.PLASMIDS)>1;
        if(control==TouchLayout.SWITCH)return !loadout.known||loadout.count(Loadout.WEAPONS)>1||loadout.count(Loadout.PLASMIDS)>1;
        if(control==TouchLayout.PREVIOUS||control==TouchLayout.NEXT)return holding;
        if(control==TouchLayout.WEAPON)return holding&&(plasmid||(hands&HANDS_MELEE)==0);
        return true;
    }
    private int displayMode(int control) {
        if(customDisplay[control]>=0)return customDisplay[control];
        // BS2 uses the BS1 reload and board slots for the two selectors.
        if(control==TouchLayout.PREVIOUS||control==TouchLayout.NEXT)return 0;
        if(control==TouchLayout.FIRE2||(control==TouchLayout.MORE&&!showMore)||(control==TouchLayout.USE&&!showUse))return 0;
        boolean onScreen=TouchLayout.defaultOnScreen(control,buttonCount,twoSwitches);
        // The diary lives in the radial menu; a fresh pickup adds the button for DIARY_MS (diaryFresh).
        if(control==TouchLayout.DIARY)return TouchLayout.IN_RADIAL|(showDiary||onScreen?TouchLayout.ON_SCREEN:0);
        if(!onScreen)return control==TouchLayout.MELEE||control==TouchLayout.AIM?TouchLayout.IN_RADIAL:0;
        return TouchLayout.ON_SCREEN|(TouchLayout.defaultRadial(control)?TouchLayout.IN_RADIAL:0);
    }
    private boolean editable(int control) {
        return control!=TouchLayout.KEYBOARD&&control!=TouchLayout.SETTINGS&&control!=TouchLayout.MODE&&action(control)!=0;
    }
    private boolean gameplayAllows(int control) {
        if(!playing||!touchEnabled||(cursorContext&3)==1)return false;
        if((vehicleFlags&CONTEXT_CINEMATIC)!=0)return control==TouchLayout.PAUSE;
        return (vehicleFlags&CONTEXT_MOVEMENT_ONLY)==0||control!=TouchLayout.USE;
    }
    private boolean baseVisible(int control) {
        if(editing)return editable(control)&&control!=TouchLayout.PAUSE;
        if(control==TouchLayout.SETTINGS||control==TouchLayout.MODE)return !authoritative&&(cursorContext&3)!=1;
        return editable(control)&&gameplayAllows(control)&&
            ((displayMode(control)&TouchLayout.ON_SCREEN)!=0||(control==TouchLayout.DIARY&&diaryFresh()));
    }
    /** Not when the player turned the diary control off everywhere. */
    private boolean diaryFresh() {
        return diaryUntil!=0&&SystemClock.uptimeMillis()<diaryUntil&&customDisplay[TouchLayout.DIARY]!=0;
    }
    private int icon(int control) {
        if(assigned(control)) {
            int mask=slotMask(control);
            if(mask==TouchInput.HEAL)return TouchIcons.HEAL;
            if(mask==TouchInput.HACK)return TouchIcons.HACK;
            if(mask==TouchInput.LOG)return TouchIcons.ALT;
            if(mask==TouchInput.DUCK)return TouchIcons.DUCK;
            return 0;
        }
        switch(control) {
        case TouchLayout.INVENTORY:return TouchIcons.SWITCH;
        case TouchLayout.FIRE:case TouchLayout.FIRE2:return TouchIcons.FIRE;
        case TouchLayout.ALT:case TouchLayout.ALT2:return TouchIcons.PLASMID;
        case TouchLayout.SWITCH:return TouchIcons.SWITCH;
        case TouchLayout.EVE:return TouchIcons.EVE;
        case TouchLayout.MELEE:return TouchIcons.MELEE;
        case TouchLayout.TK_SHIELD:return TouchIcons.TK_SHIELD;
        case TouchLayout.JUMP:return TouchIcons.JUMP;
        case TouchLayout.DUCK:return TouchIcons.DUCK;
        case TouchLayout.USE:case TouchLayout.RESCUE:return TouchIcons.USE;
        case TouchLayout.DIARY:return TouchIcons.HORN;
        case TouchLayout.AIM:return TouchIcons.ALT;
        case TouchLayout.HARVEST:return TouchIcons.HEAL;
        case TouchLayout.HACK:return TouchIcons.HACK;
        case TouchLayout.REROLL:return TouchIcons.RESET;
        case TouchLayout.WEAPON:return TouchIcons.RESET;
        case TouchLayout.PREVIOUS:return TouchIcons.PREVIOUS;
        case TouchLayout.NEXT:return TouchIcons.NEXT;
        case TouchLayout.BOARD:return TouchIcons.PLASMID_SELECT;
        case TouchLayout.MORE:return TouchIcons.MORE;
        case TouchLayout.PAUSE:return TouchIcons.PAUSE;
        case TouchLayout.SCORES:return TouchIcons.SCORES;
        case TouchLayout.SETTINGS:return TouchIcons.SETTINGS;
        case TouchLayout.KEYBOARD:return TouchIcons.KEYBOARD;
        default:return playing?TouchIcons.MENU:TouchIcons.PLAY;
        }
    }
    private String label(int control) {
        if(assigned(control))return text("Button ","Кнопка ")+(control-TouchLayout.BUTTON1+1);
        switch(control) {
        case TouchLayout.INVENTORY:return text("Weapon switch bar","Панель выбора оружия");
        case TouchLayout.FIRE:return text("Fire","Огонь");
        case TouchLayout.FIRE2:return text("Fire 2","Огонь 2");
        case TouchLayout.ALT:return text("Plasmid fire","Огонь плазмида");
        case TouchLayout.ALT2:return text("Plasmid fire, left","Плазмид слева");
        case TouchLayout.SWITCH:return text("Legacy switch button (saved layouts)","Старая кнопка переключения (сохранённые раскладки)");
        case TouchLayout.EVE:return text("EVE hypo","EVE-гипо");
        case TouchLayout.MELEE:return text("Melee","Удар");
        case TouchLayout.TK_SHIELD:return text("Telekinesis shield","Щит телекинеза");
        case TouchLayout.JUMP:return text("Jump","Прыжок");
        case TouchLayout.DUCK:return text("Crouch","Присесть");
        case TouchLayout.USE:return text("Use","Использовать");
        case TouchLayout.AIM:return text("Aim","Прицел");
        case TouchLayout.RESCUE:return text("Rescue","Спасти");
        case TouchLayout.HARVEST:return text("Heal","Лечение");
        case TouchLayout.HACK:return text("Hack","Взлом");
        case TouchLayout.REROLL:return text("Search again","Обыскать ещё");
        case TouchLayout.WEAPON:return text("Reload / weapon and plasmid switch","Перезарядка / смена оружия и плазмида");
        case TouchLayout.PREVIOUS:return text("Previous weapon / plasmid","Предыдущее оружие / плазмид");
        case TouchLayout.NEXT:return text("Next weapon / plasmid","Следующее оружие / плазмид");
        case TouchLayout.BOARD:return text("Next plasmid / plasmid switch","Следующий плазмид / смена плазмида");
        case TouchLayout.MORE:return text("More","Ещё");
        case TouchLayout.DIARY:return text("Audio diary","Аудиодневник");
        case TouchLayout.PAUSE:return text("Pause","Пауза");
        case TouchLayout.SCORES:return text("Quick save","Быстрое сохранение");
        case TouchLayout.SETTINGS:return text("Additional settings","Дополнительно");
        case TouchLayout.KEYBOARD:return text("Keyboard","Клавиатура");
        default:return playing?text("Menu","Меню"):text("Play","Игра");
        }
    }
    private String accessibilityLabel(int control) {
        switch(control) {
        case TouchLayout.TK_SHIELD:return text("Hold for telekinesis shield (Alt)","Удерживайте для щита телекинеза (Alt)");
        case TouchLayout.WEAPON:return text("Tap: reload · swipe left or right: weapon, up or down: plasmid · hold, then up or down: wheel","Касание — перезарядка · смахивание влево или вправо — оружие, вверх или вниз — плазмид · удержание, затем вверх или вниз — колесо");
        case TouchLayout.BOARD:return text("Tap next · hold for the plasmid wheel · swipe to switch plasmids","Касание — следующий · удержание — колесо плазмидов · смахивание меняет плазмиды");
        case TouchLayout.SCORES:return text("Quick save","Быстрое сохранение");
        case TouchLayout.MORE:return text("More actions","Ещё действия");
        default:return label(control);
        }
    }

    private float buttonSize(int control) {
        if(control==TouchLayout.INVENTORY)return TouchLayout.inventorySize(dp,scale,customSize[control],width(),
            getHeight()-Math.max(safe.bottom,bottomGestureInset)-safe.top);
        if(customSize[control]==0)return TouchLayout.size(control,dp,layoutScale);
        return Math.min(customSize[control]*dp,Math.max(TouchLayout.MIN_DP*dp,Math.min(width(),height())-8*dp));
    }
    private void prepareClassicLayout() {
        if(!layoutDirty)return;
        buildLayout();
        shown[TouchLayout.INVENTORY]=false;
        if(!editing&&!playing) {
            classicStick=null;
            inventoryBar.layout(null,0,0,0,false);
            return;
        }
        float left=safe.left,top=safe.top,right=getWidth()-safe.right;
        float gestureBottom=getHeight()-Math.max(safe.bottom,bottomGestureInset);
        classicStick=editing?null:TouchLayout.movementStick(left,top,right,gestureBottom,60*scale*dp,dp,leftHanded,occupied,reserved);
        if(classicStick!=null&&(staticStick||stickVisibility==PortPreferences.STICK_ALWAYS))
            occupied.add(classicStick);
        int control=TouchLayout.INVENTORY;
        float size=buttonSize(control);
        float[] tab;
        if(!Float.isNaN(customX[control])) {
            tab=TouchLayout.place(left+customX[control]*width(),top+customY[control]*height(),
                size,left,top,right,gestureBottom,4*dp,0,null,null);
        } else {
            tab=TouchLayout.inventoryTab(left,top,right,gestureBottom,size,dp,occupied,reserved);
            if(tab==null&&(editing||customSize[control]>0))
                tab=TouchLayout.place((left+right)*.5f,gestureBottom-size*.5f-8*dp,
                    size,left,top,right,gestureBottom,4*dp,0,null,null);
        }
        inventoryBar.layout(tab,left+8*dp,right-8*dp,size,tab!=null&&tab[1]-top<2*size);
        if(editing&&tab!=null) {
            shown[control]=true;
            controlX[control]=(tab[0]+tab[2])*.5f;
            controlY[control]=(tab[1]+tab[3])*.5f;
            controlR[control]=size*.5f;
        }
    }
    private void buildLayout() {
        layoutDirty=false;occupied.clear();reserved.clear();
        layoutScale=TouchLayout.fitScale(scale,height()/dp);
        boolean gameplay=editing||playing;
        // The original HUD covers the whole surface; insets only bound the controls.
        if(gameplay)TouchLayout.reserveHud(0,0,getWidth(),getHeight(),reserved);
        float left=safe.left,top=safe.top,right=getWidth()-safe.right,bottom=getHeight()-safe.bottom;
        // The combat cluster keeps its shape: one shared shift clears the HUD,
        // unless the player placed one of its members by hand.
        float shiftX=0,shiftY=0;
        if(gameplay) {
            boolean custom=false;ArrayList<float[]> squares=new ArrayList<>();
            for(int control:TouchLayout.CLUSTER) {
                if(!baseVisible(control))continue;
                if((displayMode(control)&TouchLayout.ON_SCREEN)==0)continue;
                custom|=!Float.isNaN(customX[control])||customSize[control]!=0;
                float size=buttonSize(control);
                float[] at=TouchLayout.anchor(control,left,top,right,bottom,dp,layoutScale,leftHanded);
                squares.add(new float[]{at[0]-size*.5f,at[1]-size*.5f,at[0]+size*.5f,at[1]+size*.5f});
            }
            float[] shift=custom?null:TouchLayout.clusterShift(squares,left,top,right,bottom,reserved,4*dp,4*dp,leftHanded);
            if(shift!=null){shiftX=shift[0];shiftY=shift[1];}
        }
        // Pause keeps the screen's top-left corner, past the cutout inset; the health group begins to the right of it.
        activity().hudLeftMin(touchEnabled?TouchLayout.leftMin(getWidth(),getHeight(),dp):0);
        shown[TouchLayout.PAUSE]=visible(TouchLayout.PAUSE);
        if(shown[TouchLayout.PAUSE]) {
            float[] r=TouchLayout.pauseCorner(dp);
            occupied.add(r);
            controlX[TouchLayout.PAUSE]=(r[0]+r[2])*.5f;controlY[TouchLayout.PAUSE]=(r[1]+r[3])*.5f;
            controlR[TouchLayout.PAUSE]=(r[2]-r[0])*.5f;
        }
        // Preview hidden buttons after placing the buttons that will appear during play.
        for(int pass=0;pass<(editing?4:2);++pass)for(int control:TouchLayout.ORDER) {
            if(control==TouchLayout.PAUSE)continue;
            boolean custom=gameplay&&!Float.isNaN(customX[control]);
            boolean ghost=editing&&(displayMode(control)&TouchLayout.ON_SCREEN)==0;
            if(ghost!=(pass>=2)||custom!=(pass%2==0))continue;
            boolean placed=shown[control]=visible(control);
            if(control==TouchLayout.USE) {
                useVisible=placed;
                placed=baseVisible(control)&&handsAllow(control); // without a prompt its place stays free: no other button jumps when one comes
            }
            if(!placed)continue;
            float size=buttonSize(control);
            float[] at=TouchLayout.anchor(control,left,top,right,bottom,dp,layoutScale,leftHanded);
            if(custom) {
                float nx=leftHanded&&TouchLayout.mirrored(control)?1-customX[control]:customX[control];
                at[0]=left+nx*width();at[1]=top+customY[control]*height();
            } else if(control==TouchLayout.EVE) {
                float[] gauge=TouchLayout.vitals(getWidth(),getHeight());
                if(gauge!=null){at[0]=gauge[0]+size*.5f;at[1]=gauge[3]+size*.5f+4*dp;}
            } else if(TouchLayout.clustered(control)) { at[0]+=shiftX;at[1]+=shiftY; }
            // A player's own placement is kept as dropped; defaults avoid it and the HUD.
            float[] r=custom?TouchLayout.place(at[0],at[1],size,left,top,right,bottom,4*dp,0,null,null):
                TouchLayout.place(at[0],at[1],size,left,top,right,bottom,4*dp,4*dp,occupied,gameplay?reserved:null);
            if(r==null){shown[control]=false;continue;}
            occupied.add(r);
            controlX[control]=(r[0]+r[2])*.5f;controlY[control]=(r[1]+r[3])*.5f;controlR[control]=size*.5f;
        }
        joint=shown[TouchLayout.FIRE]&&shown[TouchLayout.ALT]?TouchLayout.joint(controlX[TouchLayout.FIRE],controlY[TouchLayout.FIRE],
            controlR[TouchLayout.FIRE],controlX[TouchLayout.ALT],controlY[TouchLayout.ALT],controlR[TouchLayout.ALT],dp):null;
        if(editing)buildTools();
    }
    private boolean inJoint(float x,float y) { return joint!=null&&Math.hypot(x-joint[0],y-joint[1])<=joint[2]; }
    private void buildTools() {
        paint.setTextSize(14*dp);
        float gap=10*dp,h=40*dp,total=-gap;float[] widths=new float[tools.length];
        float maxWidth=(width()-(tools.length+1)*gap)/tools.length;
        for(int i=0;i<tools.length;++i) {
            widths[i]=Math.min(maxWidth,Math.max(96*dp,paint.measureText(toolLabel(i))+40*dp));
            total+=widths[i]+gap;
        }
        float x=safe.left+(width()-total)*.5f,y=safe.top+10*dp;
        for(int i=0;i<tools.length;++i){tools[i]=new float[]{x,y,x+widths[i],y+h};x+=widths[i]+gap;}
    }
    private int hit(float x,float y) {
        prepareClassicLayout();
        int best=-1;float bestDistance=Float.POSITIVE_INFINITY;
        for(int c=0;c<TouchLayout.COUNT;++c) {
            if(!shown[c])continue;
            if(c==TouchLayout.INVENTORY) {
                float[] tab=inventoryBar.tab();
                if(x>=tab[0]&&x<=tab[2]&&y>=tab[1]&&y<=tab[3])return c;
                continue;
            }
            // A small slop helps fingertips; the nearest centre wins between neighbours.
            float distance=(float)Math.hypot(x-controlX[c],y-controlY[c]);
            if(distance<=controlR[c]+4*dp&&distance-controlR[c]<bestDistance){best=c;bestDistance=distance-controlR[c];}
        }
        return best;
    }
    private boolean inside(int control,float x,float y) {
        return control>=0&&shown[control]&&(control!=TouchLayout.DIARY||diaryShown()==1)&&Math.hypot(x-controlX[control],y-controlY[control])<=controlR[control]+12*dp;
    }
    private boolean movementZone(float x,float y) {
        float nx=(x-safe.left)/width(),ny=(y-safe.top)/height();
        return (leftHanded?nx>.6f:nx<.4f)&&ny>.35f;
    }
    private void haptic(int type) {
        if(!hapticOn||!(hapticStrength>0f))return;
        if(hapticStrength>=1f){performHapticFeedback(type);return;}
        int amplitude=Math.max(1,Math.min(255,Math.round(255f*hapticStrength)));
        long ms=type==HapticFeedbackConstants.LONG_PRESS?40:type==HapticFeedbackConstants.CLOCK_TICK?12:18;
        try{
            if(vibrator!=null&&vibrator.hasVibrator()){
                vibrator.vibrate(VibrationEffect.createOneShot(ms,amplitude));
                return;
            }
        }catch(RuntimeException ignored){}
        performHapticFeedback(type);
    }

    @Override public void draw(Canvas canvas) {
        if(playing&&!editing&&passiveGameplayTouch())return;
        prepareClassicLayout();
        super.draw(canvas);
        drawClassicStick(canvas);
        if(inventoryBarVisible())drawInventoryBar(canvas);
        drawShaderProgress(canvas);
        if(playing&&!editing)bs2Picker.draw(canvas,dp,opacity);
    }
    /** Shader compilation card: top-right, main and pause menus only (ShaderProgress decides). */
    private void drawShaderProgress(Canvas canvas) {
        long now=SystemClock.uptimeMillis();
        if(!shaderProgress.visible(now))return;
        shaderProgress.draw(canvas,dp,getWidth()-safe.right-14*dp,safe.top+14*dp,now,
            text("Compiling shaders","Компиляция шейдеров"),text("Shaders ready","Шейдеры готовы"),
            text("in background","в фоне"));
        if(shaderProgress.animating(now))postInvalidateOnAnimation();
    }

    void bs2SelectorTap(int category) { input.pulseDelayed(category==0?TouchInput.RELOAD:TouchInput.BOARD,100); }
    long bs2Context() { return cursorContext; }
    void bs2MenuPointer() { mode(false); }
    void saveBs2Preset(int preset) {
        PortPreferences p=preferences();
        if(p!=null) {
            p.put("bs2TouchPreset",preset);
            try { p.save(); } catch(java.io.IOException error) {
                android.widget.Toast.makeText(getContext(),"Cannot save touch preset: "+error.getMessage(),android.widget.Toast.LENGTH_LONG).show();
            }
        }
    }

    @Override protected void onDraw(Canvas canvas) {
        
        if(layoutDirty)buildLayout();
        Typeface previousFont=paint.getTypeface();
        if(editing) {
            loadEditorStyle();
            if(editorFont!=null)paint.setTypeface(editorFont);
            canvas.drawColor(0x8C0B0D10);
            paint.setStyle(Paint.Style.FILL);
        }
        drawVitals(canvas);
        for(int c=0;c<TouchLayout.COUNT;++c)if(c!=TouchLayout.INVENTORY&&shown[c])drawControl(canvas,c);
        drawJoint(canvas);
        if(editing) {
            for(int c=0;c<TouchLayout.COUNT;++c)if(c!=TouchLayout.INVENTORY&&shown[c])drawEditorCaption(canvas,c);
            if(shown[TouchLayout.INVENTORY])drawEditorInventory(canvas);
            drawTools(canvas);
        }
        if(pieOpen)drawPie(canvas);
        else drawHint(canvas);
        paint.setTypeface(previousFont);
    }
    private void drawClassicStick(Canvas canvas) {
        if(!playing||!touchEnabled||editing||pieOpen||(vehicleFlags&CONTEXT_CINEMATIC)!=0)return;
        boolean moving=input.moving();
        float alpha=TouchLayout.stickAlpha(stickVisibility,moving,opacity);
        if(alpha==0||(!moving&&classicStick==null))return;
        float radius=60*scale*dp;
        if(classicStick!=null&&(staticStick||!moving))radius=(classicStick[2]-classicStick[0])*.5f;
        float x=moving?input.anchorX():(classicStick[0]+classicStick[2])*.5f;
        float y=moving?input.anchorY():(classicStick[1]+classicStick[3])*.5f;
        paint.setColor(0xFFE7D5AB);
        paint.setAlpha(Math.round(alpha*255));
        paint.setStrokeWidth(2*dp);
        paint.setStyle(Paint.Style.STROKE);
        canvas.drawCircle(x,y,radius,paint);
        if(moving) {
            paint.setStyle(Paint.Style.FILL);
            canvas.drawCircle(x+input.moveX()*radius*.62f,y-input.moveY()*radius*.62f,radius*.34f,paint);
        }
        paint.setStyle(Paint.Style.FILL);
        paint.setAlpha(255);
    }
    private boolean inventoryBarAvailable() {
        return touchScheme==1&&touchEnabled&&playing&&!editing&&!weaponPicker&&
            authoritative&&(cursorContext&3)==2&&(weaponSlots&PICKER_ACTIVE)==0&&
            (vehicleFlags&(CONTEXT_CINEMATIC|CONTEXT_MOVEMENT_ONLY))==0&&inventoryBar.tab()!=null;
    }
    private boolean inventoryOnScreen() {
        return (inventoryDisplayMode()&TouchLayout.ON_SCREEN)!=0;
    }
    private int inventoryDisplayMode() {
        int mode=customDisplay[TouchLayout.INVENTORY];
        return mode>=0?mode:showWeaponBar?TouchLayout.ON_SCREEN:0;
    }
    private boolean inventoryBarVisible() {
        return inventoryBarAvailable()&&!pieOpen&&(inventoryOnScreen()||inventoryBar.open);
    }
    private void refreshInventory() {
        if(inventoryBar.update(GameActivity.nativeTouchInventory(cursorContext))&&inventoryBar.open)invalidate();
    }
    private void drawInventoryBar(Canvas canvas) {
        float[] tab=inventoryBar.tab();
        long now=SystemClock.uptimeMillis();
        float progress=inventoryBar.progress(now);
        int layer=inventoryOpacity<100?canvas.saveLayerAlpha(safe.left,safe.top,getWidth()-safe.right,
            getHeight()-safe.bottom,Math.round(255*inventoryOpacity/100f)):-1;
        paint.setStyle(Paint.Style.FILL);
        if(progress>0) {
            int save=canvas.save();
            canvas.clipRect(safe.left,inventoryBar.opensBelow()?tab[3]:safe.top,getWidth()-safe.right,
                inventoryBar.opensBelow()?getHeight()-Math.max(safe.bottom,bottomGestureInset):tab[1]);
            for(int row=0;row<2;++row)drawInventoryRow(canvas,row,now);
            canvas.restoreToCount(save);
        }
        if(inventoryOnScreen())drawInventoryTab(canvas,tab);
        if(layer>=0)canvas.restoreToCount(layer);
        if(inventoryBar.animating(now))postInvalidateOnAnimation();
    }
    private void drawInventoryTab(Canvas canvas,float[] tab) {
        paint.setStyle(Paint.Style.FILL);
        paint.setColor(0xE9181B20);
        canvas.drawRoundRect(tab[0],tab[1],tab[2],tab[3],8*dp,8*dp,paint);
        float size=tab[2]-tab[0],x=(tab[0]+tab[2])*.5f,y=tab[1]+size*.22f;
        float rise=inventoryBar.open==inventoryBar.opensBelow()?3*dp:-3*dp;
        paint.setColor(0xFFE7D5AB);
        paint.setStrokeWidth(2*dp);
        canvas.drawLine(x-6*dp,y+rise,x,y-rise,paint);
        canvas.drawLine(x,y-rise,x+6*dp,y+rise,paint);
        int weapon=(weaponSlots>>>WEAPON_IMAGE_SHIFT)&15;
        if(weapon==0&&inventoryBar.open)weapon=inventoryBar.currentImage(0);
        if(weapon>0) {
            Paint.Style style=paint.getStyle();
            TouchIcons.draw(canvas,paint,TouchIcons.FIRE,x,tab[1]+size*.66f,size*.6f,0xFFE7D5AB);
            paint.setStyle(style);
        }
    }
    private void drawEditorInventory(Canvas canvas) {
        float[] tab=inventoryBar.tab();
        int alpha=Math.round(255*inventoryOpacity/(inventoryOnScreen()?100f:200f));
        int layer=canvas.saveLayerAlpha(tab[0],tab[1],tab[2],tab[3],alpha);
        drawInventoryTab(canvas,tab);
        canvas.restoreToCount(layer);
        if(editControl==TouchLayout.INVENTORY) {
            paint.setColor(ACCENT);
            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(2*dp);
            canvas.drawRoundRect(tab[0],tab[1],tab[2],tab[3],8*dp,8*dp,paint);
            paint.setStyle(Paint.Style.FILL);
        }
        drawEditorLabel(canvas,label(TouchLayout.INVENTORY),controlX[TouchLayout.INVENTORY],
            tab[1]-10*dp,11*dp,132*dp,0xFFFFFFFF);
    }
    private void drawInventoryRow(Canvas canvas,int row,long now) {
        int count=inventoryBar.count(row);
        if(count==0)return;
        float l=inventoryBar.rowLeft(row),r=l+inventoryBar.rowWidth(row);
        float t=inventoryBar.rowTop(row,now),size=inventoryBar.cellSize(),b=t+size;
        int save=canvas.save();
        canvas.clipRect(l,t,r,b);
        paint.setColor(0xED181B20);
        canvas.drawRect(l,t,r,b,paint);
        for(int i=0;i<count;++i) {
            float x=inventoryBar.cellLeft(row,i);
            if(x+size<=l||x>=r)continue;
            if(inventoryBar.current(row,i)) {
                paint.setColor(inventoryBar.activeRow()==row?0xA099602B:0x846D6754);
                canvas.drawRoundRect(x+2*dp,t+2*dp,x+size-2*dp,b-2*dp,6*dp,6*dp,paint);
            }
            int image=inventoryBar.image(row,i);
            float inset=size*.16f;
            if(image>0) {
                Paint.Style style=paint.getStyle();
                TouchIcons.draw(canvas,paint,row==0?TouchIcons.FIRE:TouchIcons.PLASMID,
                    x+size*.5f,t+size*.5f,size-2*inset,0xFFE7D5AB);
                paint.setStyle(style);
            }
        }
        canvas.restoreToCount(save);
    }
    private boolean pressed(int control) {
        if((control==TouchLayout.WEAPON&&bs2Picker.pressed(0))||
           (control==TouchLayout.BOARD&&bs2Picker.pressed(1))||(control==TouchLayout.SWITCH&&bs2Picker.pressed(SwitchGesture.SWITCH)))return true;
        int a=action(control);
        if(a>0&&(input.held()&a)!=0)return true;
        for(int c:utility)if(c==control)return true;
        if(a==WEAPON)return weaponId>=0||(scrubId>=0&&scrubButton);
        if((a==MORE||a==SEATS)&&pieOpen&&pieSource==control)return true;
        return editing&&control==editControl;
    }
    /** Both hands at once: the weapon and the plasmid icon side by side in a violet zone. */
    private void drawJoint(Canvas canvas) {
        if(joint==null||(!playing&&!editing)||(vehicleFlags&CONTEXT_CINEMATIC)!=0)return;
        int both=TouchInput.FIRE|TouchInput.ALT;
        boolean active=(input.held()&both)==both;
        float level=active||editing?Math.max(.82f,opacity):opacity,r=joint[2];
        paint.setStyle(Paint.Style.FILL);
        paint.setColor(((int)(255*level)<<24)|(active?0x7A3FA8:0x3A2350));canvas.drawCircle(joint[0],joint[1],r,paint);
        paint.setStyle(Paint.Style.STROKE);paint.setStrokeWidth((active?2.4f:1.2f)*dp);
        paint.setColor(active?ACCENT:((int)(200*Math.min(1,.35f+level))<<24)|0xC79BE8);
        canvas.drawCircle(joint[0],joint[1],r-paint.getStrokeWidth()*.5f,paint);
        int ink=active?ACCENT:((int)(255*Math.min(1,.35f+level))<<24)|0xFFFFFF;
        TouchIcons.draw(canvas,paint,TouchIcons.FIRE,joint[0]-r*.42f,joint[1]+r*.08f,r*.78f,ink);
        TouchIcons.draw(canvas,paint,TouchIcons.PLASMID,joint[0]+r*.42f,joint[1]-r*.08f,r*.78f,ink);
        paint.setStyle(Paint.Style.FILL);
    }
    private void drawControl(Canvas canvas,int c) {
        float x=controlX[c],y=controlY[c],r=controlR[c];
        float left=c==TouchLayout.DIARY?diaryShown():1;
        if(left<1) {
            int layer=canvas.saveLayerAlpha(x-r-4*dp,y-r-4*dp,x+r+4*dp,y+r+4*dp,Math.round(255*left));
            drawControlFull(canvas,c);canvas.restoreToCount(layer);
            postInvalidateOnAnimation();
        } else drawControlFull(canvas,c);
    }
    private void drawControlFull(Canvas canvas,int c) {
        float x=controlX[c],y=controlY[c],r=controlR[c];
        if(!editing&&(c==TouchLayout.RESCUE||c==TouchLayout.REROLL))drawText(canvas,label(c),x,y+r+10*dp,11*dp,110*dp,0xFFFFFFFF);
        boolean active=pressed(c);
        float own=customOpacity[c]>0?customOpacity[c]/100f:opacity;
        float level=editing&&customOpacity[c]>0?own:active||editing?Math.max(.82f,own):own;
        if(editing&&!active&&(displayMode(c)&TouchLayout.ON_SCREEN)==0)level*=.5f;
        paint.setStyle(Paint.Style.FILL);
        if(active) {
            paint.setColor(0x55000000|(ACCENT&0xFFFFFF));
            canvas.drawCircle(x,y,r+3*dp,paint);
        }
        paint.setColor(((int)(255*level)<<24)|TouchIcons.BUTTON_RGB);canvas.drawCircle(x,y,r,paint);
        paint.setStyle(Paint.Style.STROKE);paint.setStrokeWidth((active?2.4f:1.2f)*dp);
        paint.setColor(active?ACCENT:((int)(110*level)<<24)|0xFFFFFF);
        canvas.drawCircle(x,y,r-paint.getStrokeWidth()*.5f,paint);
        int ink=active?ACCENT:((int)(255*Math.min(1,.35f+level))<<24)|0xFFFFFF;
        if(assigned(c)&&icon(c)==0)drawText(canvas,AssignableActions.glyph(slotMask(c)),x,y+6*dp,18*dp,r*1.7f,ink);
        else TouchIcons.draw(canvas,paint,icon(c),x,y,Math.min(34*dp,r*1.05f),ink);
        if(c==TouchLayout.SCORES&&input.latched(TouchInput.SCORES)) {
            paint.setStyle(Paint.Style.FILL);paint.setColor(ACCENT);canvas.drawCircle(x+r*.7f,y-r*.7f,3.5f*dp,paint);
        }
    }
    private void drawEditorCaption(Canvas canvas,int c) {
        // Hidden buttons lie on top of each other: only the chosen hidden button is named.
        if(c!=editControl&&(displayMode(c)&TouchLayout.ON_SCREEN)==0)return;
        float r=controlR[c];
        drawEditorLabel(canvas,label(c),controlX[c],controlY[c]+r+11*dp,11*dp,Math.max(2*r+24*dp,80*dp),0xFFFFFFFF);
    }
    /** The health/EVE gauge rectangle on screen while it is a control; null otherwise. */
    private float[] vitals() {
        if(!playing||editing||(vehicleFlags&(CONTEXT_VITALS|CONTEXT_CINEMATIC))!=CONTEXT_VITALS||
            (!vitalsControl&&!useGaugeForRadial()))return null;
        return TouchLayout.vitals(getWidth(),getHeight());
    }
    private boolean useGaugeForRadial() {
        if((displayMode(TouchLayout.MORE)&TouchLayout.ON_SCREEN)!=0)return false;
        for(int mode:customDisplay)if(mode>=0&&(mode&TouchLayout.IN_RADIAL)!=0)return true;
        return false;
    }
    /** Pressed feedback only: the original gauge is the control's picture. */
    private void drawVitals(Canvas canvas) {
        float[] r=vitalsId>=0?vitals():null;
        if(r==null)return;
        float radius=(r[3]-r[1])*.25f;
        paint.setStyle(Paint.Style.FILL);paint.setColor(0x33000000|(ACCENT&0xFFFFFF));
        canvas.drawRoundRect(r[0],r[1],r[2],r[3],radius,radius,paint);
        paint.setStyle(Paint.Style.STROKE);paint.setStrokeWidth(2.4f*dp);paint.setColor(ACCENT);
        canvas.drawRoundRect(r[0],r[1],r[2],r[3],radius,radius,paint);
    }
    private boolean vitalsHit(float x,float y) {
        float[] r=vitals();
        return r!=null&&x>=r[0]&&x<=r[2]&&y>=r[1]&&y<=r[3];
    }
    private void drawText(Canvas canvas,String value,float x,float y,float size,float maxWidth,int color) {
        if(value==null||value.isEmpty()||!(maxWidth>0))return;
        paint.setStyle(Paint.Style.FILL);paint.setColor(color);paint.setTextAlign(Paint.Align.CENTER);
        paint.setTextSize(size);
        float measured=paint.measureText(value);
        if(measured>maxWidth)paint.setTextSize(size*maxWidth/measured);
        Paint.FontMetrics metrics=paint.getFontMetrics();
        canvas.drawText(value,x,y-(metrics.ascent+metrics.descent)*.5f,paint);
    }
    private void drawEditorLabel(Canvas canvas,String value,float x,float y,float size,float maxWidth,int color) {
        if(value==null||value.isEmpty())return;
        // Original font5's ё/Ё outlines are malformed; retain semantic/accessibility strings.
        if(editorFont!=null)value=value.replace('ё','е').replace('Ё','Е');
        float left=safe.left+4*dp,right=getWidth()-safe.right-4*dp;
        float top=safe.top+4*dp,bottom=getHeight()-safe.bottom-4*dp;
        maxWidth=Math.min(maxWidth,right-left);
        if(!(maxWidth>0)||!(bottom>top))return;
        paint.setStyle(Paint.Style.FILL);paint.setColor(color);paint.setTextAlign(Paint.Align.LEFT);
        paint.setTextSize(size);
        float measured=paint.measureText(value);
        if(measured>maxWidth)paint.setTextSize(size*maxWidth/measured);
        paint.getTextBounds(value,0,value.length(),editorTextBounds);
        float fit=Math.min(1,Math.min(maxWidth/(editorTextBounds.width()+2f),(bottom-top)/(editorTextBounds.height()+2f)));
        if(fit<1){paint.setTextSize(paint.getTextSize()*fit);paint.getTextBounds(value,0,value.length(),editorTextBounds);}
        measured=paint.measureText(value);
        Paint.FontMetrics metrics=paint.getFontMetrics();
        float baseline=y-(metrics.ascent+metrics.descent)*.5f;
        x=clamp(x,left+measured*.5f-editorTextBounds.left,right+measured*.5f-editorTextBounds.right);
        baseline=clamp(baseline,top-editorTextBounds.top,bottom-editorTextBounds.bottom);
        paint.setTextAlign(Paint.Align.CENTER);
        canvas.drawText(value,x,baseline,paint);
    }
    private void drawPill(Canvas canvas,float[] r,String value,boolean active) {
        paint.setStyle(Paint.Style.FILL);
        float h=r[3]-r[1];
        if(editorButtons[0]!=null) {
            int state=toolPressed>=0&&r==tools[toolPressed]?2:active?1:0;
            paint.setColor(0xFFFFFFFF);
            canvas.drawBitmap(editorButtons[state],null,new RectF(r[0],r[1],r[2],r[3]),paint);
        } else {
            paint.setColor(active?ACCENT:0xE6101317);
            canvas.drawRoundRect(r[0],r[1],r[2],r[3],h*.5f,h*.5f,paint);
        }
        drawText(canvas,value,(r[0]+r[2])*.5f,(r[1]+r[3])*.5f,Math.min(14*dp,h*.42f),r[2]-r[0]-16*dp,0xFFF9D59F);
    }
    private void loadEditorStyle() {
        if(editorStyleLoaded)return;
        editorStyleLoaded=true;
        String[] names={"native-editor-button-up.png","native-editor-button-over.png","native-editor-button-down.png"};
        try {
            for(int i=0;i<names.length;++i)try(InputStream stream=getContext().getAssets().open(names[i])) {
                editorButtons[i]=BitmapFactory.decodeStream(stream);
                if(editorButtons[i]==null)throw new IOException("Invalid native editor skin: "+names[i]);
            }
            editorFont=Typeface.createFromAsset(getContext().getAssets(),"native-editor-font.ttf");
        } catch(IOException|RuntimeException error) {
            java.util.Arrays.fill(editorButtons,null);
            android.util.Log.w("BioShock2","Native editor assets unavailable",error);
        }
    }
    private String toolLabel(int tool) {
        switch(tool) {
        case TOOL_DONE:return text("Done","Готово");
        case TOOL_RESET:return text("Reset","Сброс");
        case TOOL_BUTTONS:return text("Buttons","Кнопки");
        default:return text("Cancel","Отмена");
        }
    }
    private void drawTools(Canvas canvas) {
        if(tools[0]==null)return;
        boolean armed=SystemClock.uptimeMillis()<resetDeadline;
        for(int i=0;i<tools.length;++i) {
            boolean confirm=i==TOOL_RESET&&armed;
            drawPill(canvas,tools[i],confirm?text("Reset?","Сбросить?"):toolLabel(i),confirm||toolPressed==i);
        }
        drawText(canvas,text("Drag to move. Pinch to resize. Tap Buttons for visibility.",
                "Перетащите кнопку для перемещения, сведите пальцы для изменения размера. Показ — в меню «Кнопки»."),
            getWidth()*.5f,tools[0][3]+20*dp,13*dp,width()-32*dp,0xFFFFFFFF);
    }
    private final java.util.ArrayList<String> hintLines=new java.util.ArrayList<>();
    private String hintShaped;
    private float hintShapedWidth;
    private void drawHint(Canvas canvas) {
        if(hintText==null)return;
        if(SystemClock.uptimeMillis()>=hintUntil){hintText=null;return;}
        if(!playing||editing||!touchEnabled||!touchPrompts||(vehicleFlags&CONTEXT_CINEMATIC)!=0)return;
        // Between the original centre messages (about a quarter down) and the crosshair, clear of the buttons.
        float size=14*dp,line=20*dp,pad=18*dp,cy=getHeight()*.37f,middle=getWidth()*.5f;
        float left=getWidth()*.12f,right=getWidth()*.88f;
        for(int c=0;c<TouchLayout.COUNT;++c) {
            if(c==TouchLayout.INVENTORY||!shown[c]||Math.abs(controlY[c]-cy)>controlR[c]+3*line)continue;
            if(controlX[c]<middle)left=Math.max(left,controlX[c]+controlR[c]);
            else right=Math.min(right,controlX[c]-controlR[c]);
        }
        float free=Math.max(right-left-2*pad-16*dp,160*dp);
        if(!hintText.equals(hintShaped)||hintShapedWidth!=free) {
            hintShaped=hintText;hintShapedWidth=free;
            paint.setTextSize(size);
            hintLines.clear();
            StringBuilder row=new StringBuilder();
            for(String word:hintText.split(" ")) {
                if(row.length()>0&&paint.measureText(row+" "+word)>free){hintLines.add(row.toString());row.setLength(0);}
                if(row.length()>0)row.append(' ');
                row.append(word);
            }
            if(row.length()>0)hintLines.add(row.toString());
        }
        paint.setTextSize(size);
        float wide=0;
        for(String row:hintLines)wide=Math.max(wide,Math.min(paint.measureText(row),free));
        float half=wide*.5f+pad,tall=hintLines.size()*line*.5f+8*dp;
        float cx=Math.max(Math.min(middle,right-8*dp-half),left+8*dp+half);
        paint.setStyle(Paint.Style.FILL);paint.setColor(0xD0101317);
        canvas.drawRoundRect(cx-half,cy-tall,cx+half,cy+tall,18*dp,18*dp,paint);
        for(int i=0;i<hintLines.size();++i)drawText(canvas,hintLines.get(i),cx,cy+(i-(hintLines.size()-1)*.5f)*line,size,free,0xFFFFFFFF);
    }

    private void startRumble() {
        removeCallbacks(rumblePoll);
        if(!hapticOn||!(hapticStrength>0f)){rumbleStop();return;}
        postDelayed(rumblePoll,40);
    }
    private void rumbleStop() {
        if(!rumbleActive)return;
        rumbleActive=false;rumbleAmplitude=0;rumbleUntil=0;
        try{if(vibrator!=null)vibrator.cancel();}catch(RuntimeException ignored){}
    }

    // ---------------------------------------------------------------- touch
    @Override public boolean onTouchEvent(MotionEvent event) {
        syncContext();
        if(pointerLatched)pointerIdleAt=SystemClock.uptimeMillis();
        if(playing&&!editing&&passiveGameplayTouch())return false;
        int action=event.getActionMasked(),index=event.getActionIndex();
        if(action==MotionEvent.ACTION_CANCEL) { inventoryBar.cancel();releaseInput();return true; }
        // touchEnabled only hides the drawn gameplay controls. The touch still looks and moves.
        if(editing)return editTouch(event);
        prepareClassicLayout();
        if(classicStick!=null)input.movementStick(staticStick,(classicStick[0]+classicStick[2])*.5f,
            (classicStick[1]+classicStick[3])*.5f,(classicStick[2]-classicStick[0])*.5f,false);
        else input.movementStick(false,0,0,0,false);
        if(!inventoryBarVisible())inventoryBar.hide();
        int id=event.getPointerId(index);float x=event.getX(index),y=event.getY(index);long time=event.getEventTime();
        // Look samples reach the game at the panel's touch rate, not batched once per vsync.
        if(action==MotionEvent.ACTION_DOWN&&playing)requestUnbufferedDispatch(event);
        if(action==MotionEvent.ACTION_DOWN||action==MotionEvent.ACTION_POINTER_DOWN) {
            if(!inventoryBarVisible()||!inventoryBar.down(id,x,y,time))pointerDown(id,x,y,time);
            // Maps: the second finger only measures its span with the menu contact (pinch zoom).
            // Real fingers land together: arm it before the probe has classified the first one.
            if(id!=menuId&&menuId>=0&&hit(x,y)<0&&(uiInput.waiting()||uiInput.mapDrag())) {
                int first=event.findPointerIndex(menuId);
                if(first>=0) {
                    mapPinchId=id;mapPinchDone=false;
                    mapPinchSpan=(float)Math.hypot(x-event.getX(first),y-event.getY(first));
                }
            }
            invalidate();
        } else if(action==MotionEvent.ACTION_MOVE) {
            visualState(visualBefore);
            for(int sample=0;sample<=event.getHistorySize();++sample)for(int p=0;p<event.getPointerCount();++p) {
                boolean history=sample<event.getHistorySize();
                int pointer=event.getPointerId(p);
                float px=history?event.getHistoricalX(p,sample):event.getX(p);
                float py=history?event.getHistoricalY(p,sample):event.getY(p);
                if(inventoryBar.owns(pointer)) {
                    inventoryBar.move(pointer,px,py,ViewConfiguration.get(getContext()).getScaledTouchSlop());
                    invalidate();
                } else pointerMove(pointer,px,py,history?event.getHistoricalEventTime(sample):time);
            }
            // A camera drag redraws nothing: this layer composes over the game every frame it changes.
            visualState(visualAfter);
            if(!java.util.Arrays.equals(visualBefore,visualAfter))invalidate();
            mapPinch(event);
        } else if(action==MotionEvent.ACTION_UP||action==MotionEvent.ACTION_POINTER_UP) {
            mapPinch(event); // a quick pinch may end before the probe answered its last MOVE
            if(id==mapPinchId) { mapPinchId=-1;invalidate();return true; }
            if(inventoryBar.owns(id)) {
                boolean wasOpen=inventoryBar.open;
                inventoryBar.move(id,x,y,ViewConfiguration.get(getContext()).getScaledTouchSlop());
                InventoryBar.Selection item=inventoryBar.up(id,x,y,time);
                if(!wasOpen&&inventoryBar.open)refreshInventory();
                if(item!=null&&GameActivity.nativeTouchInventorySelect(item.phase,item.image,item.itemClass,cursorContext))
                    weaponTick();
            } else pointerUp(id,x,y,time);
            checkUse();
            if(!inventoryBarVisible())inventoryBar.hide();
            invalidate();
        }
        return true;
    }
    /** Maps (MAP_DRAG): one zoom step per contact when the two-finger span grows or shrinks enough. */
    private void mapPinch(MotionEvent event) {
        if(mapPinchId<0||mapPinchDone||uiInput.waiting())return;
        if(!uiInput.mapDrag()) { mapPinchId=-1;return; } // another screen: an ordinary second finger
        int first=event.findPointerIndex(menuId),second=event.findPointerIndex(mapPinchId);
        if(first<0||second<0) { if(menuId<0)mapPinchId=-1;return; }
        float ax=event.getX(first),ay=event.getY(first),bx=event.getX(second),by=event.getY(second);
        float span=(float)Math.hypot(bx-ax,by-ay);
        if(mapPinchSpan<=0)return;
        boolean zoomIn=span>=mapPinchSpan*UiTouchInput.MAP_SPREAD,zoomOut=span<=mapPinchSpan*UiTouchInput.MAP_PINCH;
        if(!zoomIn&&!zoomOut)return;
        mapPinchDone=uiInput.mapPinch(zoomIn,(ax+bx)*.5f,(ay+by)*.5f);
    }
    /** The original weapon bar's settled rectangle and card pitch, while it is shown on foot. */
    private float[] weaponBar() {
        if(!playing||editing||(weaponSlots&BAR_SHOWN)==0)return null;
        return TouchLayout.weaponBar(0,0,getWidth(),getHeight(),1,Integer.bitCount(weaponSlots&1023));
    }
    private boolean weaponBarHit(float x,float y) {
        float[] bar=weaponBar();
        // Down to the screen edge: a thumb on the bottom row still reaches the cards.
        return bar!=null&&x>=bar[0]-8*dp&&x<=bar[2]+8*dp&&y>=bar[1]-8*dp;
    }
    private final int[] visualBefore=new int[5],visualAfter=new int[5];
    /** What a move can change on screen: held actions, stick knob, pie selection, picker. */
    private void visualState(int[] out) {
        boolean moving=input.moving();
        out[0]=input.held();
        out[1]=moving?Math.round(input.moveX()*24):Integer.MIN_VALUE;
        out[2]=moving?Math.round(input.moveY()*24):0;
        out[3]=pieOpen?pieSelected:-3;
        out[4]=weaponPicker?1:0;
    }
    private void pointerDown(int id,float x,float y,long time) {
        int control=hit(x,y);
        if(playing&&(vehicleFlags&CONTEXT_CINEMATIC)!=0&&control!=TouchLayout.PAUSE)return;
        if(pieOpen&&pieDown(id,x,y))return;
        if(playing&&inJoint(x,y)&&(control<0||control==TouchLayout.FIRE||control==TouchLayout.ALT)) {
            if(input.down(id,x,y,TouchInput.FIRE|TouchInput.ALT,TouchInput.BUTTON,time)) {
                haptic(HapticFeedbackConstants.VIRTUAL_KEY);markHint(HINT_JOINT);
            }
            return;
        }
        if(control>=0) {
            if(playing&&(control==TouchLayout.WEAPON||control==TouchLayout.BOARD||control==TouchLayout.SWITCH)) {
                bs2Picker.down(id,control==TouchLayout.WEAPON?SwitchGesture.WEAPON:control==TouchLayout.BOARD?SwitchGesture.PLASMID:SwitchGesture.SWITCH,x,y,dp);return;
            }
            if(playing&&control==TouchLayout.EVE) {
                pulseAction(TouchInput.EVE);input.down(id,x,y,0,TouchInput.PASSIVE,time);markHint(HINT_EVE);
                haptic(HapticFeedbackConstants.VIRTUAL_KEY);return;
            }
            int a=action(control);
            if(assigned(control)&&AssignableActions.pulse(a)) {
                pulseAction(a);input.down(id,x,y,0,TouchInput.PASSIVE,time);
                haptic(HapticFeedbackConstants.VIRTUAL_KEY);return;
            }
            if(a==MORE||a==SEATS) { openPie(id,x,y,a==MORE?PIE_ACTIONS:PIE_ABILITIES,control);return; }
            if(a==WEAPON) { weaponDown(id,x,y,time);return; }
            if(a==TouchInput.SCORES) { scoresDown(id,x,y,time);return; }
            if(a<0||a==TouchInput.PAUSE) {
                // Utilities act on release over the button, so a brushing thumb can slide off.
                for(int i=0;i<utility.length;++i)if(utility[i]<0){utility[i]=control;utilityIds[i]=id;break;}
                if(playing&&control==TouchLayout.PAUSE){pauseHoldId=id;removeCallbacks(pauseHold);postDelayed(pauseHold,PAUSE_HOLD_MS);}
                haptic(HapticFeedbackConstants.VIRTUAL_KEY);
                return;
            }
            // Second Fire can also move, leaving look to the other thumb.
            int role=control!=TouchLayout.FIRE2?TouchInput.BUTTON:input.moving()?TouchInput.PASSIVE:TouchInput.MOVEMENT;
            if(playing&&input.down(id,x,y,a,role,time)) {
                haptic(HapticFeedbackConstants.VIRTUAL_KEY);
            }
            return;
        }
        if(!playing) { uiDown(id,x,y);return; }
        if(vitalsId<0&&!pieOpen&&vitalsHit(x,y)) {
            vitalsId=id;vitalsX=x;vitalsY=y;
            postDelayed(vitalsHold,VITALS_HOLD_MS);
            haptic(HapticFeedbackConstants.VIRTUAL_KEY);invalidate();
            return;
        }
        if(ammoId<0&&ammoHit(x,y)) {
            ammoId=id;ammoX=x;ammoY=y;ammoTime=time;
            postDelayed(ammoHold,VITALS_HOLD_MS);
            haptic(HapticFeedbackConstants.VIRTUAL_KEY);return;
        }
        if(scrubId<0&&weaponBarHit(x,y)&&input.down(id,x,y,0,TouchInput.PASSIVE,time)) {
            if(!scrubStart(id,x,false))input.up(id,x,y,time);
            return;
        }
        if(centerId<0&&Math.abs(x-getWidth()*.5f)<=56*dp&&Math.abs(y-getHeight()*.5f)<=56*dp&&
            (vehicleFlags&(CONTEXT_USE|CONTEXT_HACK))!=0&&(vehicleFlags&(CONTEXT_RESCUE|CONTEXT_HARVEST))==0) {
            centerId=id;centerX=x;centerY=y;centerTime=time;centerContext=cursorContext;centerHeld=false;
            postDelayed(centerHold,CENTER_HOLD_MS);
            return; // Hold a Use candidate without owning look until it exceeds tap slop.
        }
        input.down(id,x,y,0,movementZone(x,y)?TouchInput.MOVEMENT:TouchInput.LOOK,time);
    }
    private int utilitySlot(int id) {
        for(int i=0;i<utility.length;++i)if(utility[i]>=0&&utilityIds[i]==id)return i;
        return -1;
    }
    private void pointerMove(int id,float x,float y,long time) {
        if(id==mapPinchId)return; // Maps: the pinching finger only measures its span
        if(bs2Picker.owns(id)){bs2Picker.move(x,y,dp);return;}
        if(id==swallowed)return;
        if(pieOpen&&id==pieId) { pieMove(x,y);return; }
        if(id==scrubId) { scrubMove(x);return; }
        if(id==weaponId) { weaponMove(x,y);return; }
        if(id==ammoId) {
            if(Math.hypot(x-ammoX,y-ammoY)>ViewConfiguration.get(getContext()).getScaledTouchSlop()*1.5f) {
                removeCallbacks(ammoHold);ammoId=-1;
                input.down(id,ammoX,ammoY,0,TouchInput.MOVEMENT,ammoTime);
                input.move(id,x,y,time);
            }
            return;
        }
        if(id==vitalsId) {
            // A swipe off the gauge is no tap: the contact is spent.
            if(Math.hypot(x-vitalsX,y-vitalsY)>ViewConfiguration.get(getContext()).getScaledTouchSlop()*1.5f) {
                removeCallbacks(vitalsHold);vitalsId=-1;swallowed=id;invalidate();
            }
            return;
        }
        if(utilitySlot(id)>=0||id==scoresId)return;
        if(id==menuId) {
            if(uiInput.active())uiInput.move(x,y);
            else if(!authoritative||(cursorContext&3)!=3)GameActivity.nativePointer(x/getWidth(),y/getHeight(),false);
            return;
        }
        if(id==centerId) {
            if(Math.hypot(x-centerX,y-centerY)<=ViewConfiguration.get(getContext()).getScaledTouchSlop())return;
            removeCallbacks(centerHold);centerId=-1;
            if(input.down(id,centerX,centerY,0,TouchInput.LOOK,centerTime))
                input.move(id,x,y,time); // Forward only after creating this gesture's LOOK slot.
            return;
        }
        if(playing) {
            slideIntoJoint(id,x,y,time);
            input.move(id,x,y,time);
        }
    }
    /** A finger that holds one fire button and rests in the joint zone takes the second hand too, until it lifts. */
    private void slideIntoJoint(int id,float x,float y,long time) {
        int action=input.action(id);
        boolean single=action==TouchInput.FIRE||action==TouchInput.ALT;
        if(!single||!inJoint(x,y)){if(id==jointId)jointId=-1;return;}
        if(jointId!=id) {
            jointId=id;jointSince=time;
            // A finger that rests perfectly still sends no further move.
            postDelayed(()->{if(jointId==id&&jointSince==time)slideIntoJoint(id,x,y,time+JOINT_MS);},JOINT_MS);
            return;
        }
        if(time-jointSince<JOINT_MS)return;
        jointId=-1;
        input.hold(id,TouchInput.FIRE|TouchInput.ALT);
        haptic(HapticFeedbackConstants.CLOCK_TICK);markHint(HINT_JOINT);invalidate();
    }
    private void pointerUp(int id,float x,float y,long time) {
        if(id==jointId)jointId=-1;
        if(bs2Picker.owns(id)){bs2Picker.up(x,y,dp);return;}
        if(id==centerId) {
            if(Math.hypot(x-centerX,y-centerY)>ViewConfiguration.get(getContext()).getScaledTouchSlop()) {
                pointerMove(id,x,y,time);input.up(id,x,y,time);return;
            }
            removeCallbacks(centerHold);centerId=-1;
            if(!centerHeld&&playing&&!editing&&time-centerTime<CENTER_HOLD_MS&&centerContext==cursorContext&&
                centerContext==GameActivity.nativeTouchContext()&&
                (vehicleFlags&CONTEXT_USE)!=0&&(vehicleFlags&(CONTEXT_RESCUE|CONTEXT_HARVEST))==0&&Math.hypot(x-centerX,y-centerY)<=ViewConfiguration.get(getContext()).getScaledTouchSlop()) {
                input.pulse(TouchInput.USE);haptic(HapticFeedbackConstants.VIRTUAL_KEY);
            }
            return; // UP within slop must never create a look sample either.
        }
        if(id==swallowed) { swallowed=-1;return; }
        if(pieOpen&&id==pieId) { pieUp(x,y);return; }
        if(id==scrubId) { scrubUp(x,y,time);return; }
        if(id==weaponId) { weaponUp(x,y,time);return; }
        if(id==ammoId){removeCallbacks(ammoHold);ammoId=-1;return;}
        if(id==scoresId) { scoresUp(x,y,time);return; }
        if(id==vitalsId) {
            removeCallbacks(vitalsHold);vitalsId=-1;
            // UseHypoOfType MedHypo, the original F binding.
            if(vitalsControl) {
                input.pulse(TouchInput.HEAL);
                haptic(HapticFeedbackConstants.VIRTUAL_KEY);markHint(HINT_VITALS);
            }
            invalidate();
            return;
        }
        if(id==pauseHoldId){removeCallbacks(pauseHold);pauseHoldId=-1;}
        int slot=utilitySlot(id);
        if(slot>=0) {
            int control=utility[slot];utility[slot]=-1;
            if(inside(control,x,y))activate(control);
            return;
        }
        if(id==menuId) {
            if(uiInput.active())uiInput.end(x,y);
            else if(!authoritative||(cursorContext&3)!=3) {
                GameActivity.nativePointer(x/getWidth(),y/getHeight(),false);
                if(!GameActivity.nativeTouch(0,0,0,0,0,cursorContext))syncContext();
            }
            menuId=-1;performClick();
            return;
        }
        if(playing)input.up(id,x,y,time);
    }
    private void uiDown(int id,float x,float y) {
        if(menuId>=0)return;
        hideKeyboard();
        if(authoritative&&(cursorContext&3)==3) {
            if(uiInput.begin(x,y)) {
                menuId=id;
                if(uiInput.polling()){removeCallbacks(uiPoll);postOnAnimation(uiPoll);}
            } else syncContext();
        } else if(GameActivity.nativePointer(x/getWidth(),y/getHeight(),false)) {
            if(GameActivity.nativeTouch(0,0,0,0,TouchInput.FIRE,cursorContext))menuId=id;
            else syncContext();
        }
    }
    private void activate(int control) {
        switch(action(control)) {
        case MODE:mode(!playing);break;
        case KEYBOARD:showKeyboard();break;
        case SETTINGS:release();if(settingsAction!=null)settingsAction.run();break;
        case QUICKSAVE:release();input.pulse(TouchInput.SCORES);break;
        case DIARY_ITEM:input.pulse(TouchInput.RESCUE);break;
        case TouchInput.PAUSE:
            if(pauseAction!=null&&pauseAction.getAsBoolean())break;
            // BioShock opens PauseGameAlias on Escape's own release, not on a second release.
            release();input.pulse(TouchInput.PAUSE);
            if(!authoritative){playing=false;pausedByControl=true;layoutDirty=true;}
            updateGyro();break;
        default:break;
        }
        invalidate();
    }

    // ------------------------------------------------- weapon button gestures
    private void weaponDown(int id,float x,float y,long time) {
        if(weaponId>=0||!input.down(id,x,y,0,TouchInput.PASSIVE,time))return;
        weaponId=id;weaponPicker=false;weaponSwipe=0;weaponSwiped=false;pickerRow=-1;pickerStep=0;weaponX=weaponLastX=x;weaponY=weaponLastY=y;
        reload.radial=reloadRadial;reload.doubleTap=reloadDoubleTap;
        reload.down(x,y,time);
        // Short hold. The HUD radial's own icon frames no longer gate the selection.
        if(reload.wantsHold())postDelayed(weaponHold,Math.max(0,time+ReloadGesture.HOLD_MS-SystemClock.uptimeMillis()));
        haptic(HapticFeedbackConstants.VIRTUAL_KEY);
    }
    private void startPicker() {
        boolean plasmid=(vehicleFlags&ACTIVE_PLASMID)!=0;
        if((reload.holdMatured(plasmid,dp)&ReloadGesture.OPENED)==0){cancelWeapon();return;}
        // The shoulder is chosen before the press, so the first edge opens the aimed wheel.
        GameActivity.nativeRadialAim(reload.mode(),0);
        if(!input.hold(weaponId,TouchInput.PICKER)){cancelWeapon();return;}
        pickerRow=reload.mode();
        weaponPicker=true;haptic(HapticFeedbackConstants.LONG_PRESS);
        input.stick(reload.stickX(),reload.stickY());invalidate();
    }
    private void weaponMove(float x,float y) {
        weaponLastX=x;weaponLastY=y;
        reload.move(x,y,dp,(vehicleFlags&ACTIVE_PLASMID)!=0);
        if(reload.open()) {
            input.stick(reload.stickX(),reload.stickY());
            weaponPicker=true;return;
        }
        // The wheel uses the finger as its stick. A swipe must not cycle or cancel the hold.
        if(reloadRadial)return;
        float dx=x-weaponX,dy=y-weaponY;
        if(Math.hypot(dx,dy)>ViewConfiguration.get(getContext()).getScaledTouchSlop())removeCallbacks(weaponHold);
        if(Math.abs(dx)>=Math.abs(dy)*1.4f) {
            int step=TouchLayout.weaponSwipeStep(dx,dy,dp);
            if(weaponSwipe!=step) {
                weaponSwiped=true;
                int direction=step>weaponSwipe?1:-1;
                weaponSwipe=step;
                if(input.allowWeaponStep(System.nanoTime())) {
                    input.pulse(direction>0?TouchInput.NEXT:TouchInput.PREVIOUS);
                    weaponTick();
                }
            }
        }
    }
    private void weaponStick(float x,float y) {
        // Painkiller's 116 dp radius and 32% dead zone; the native game owns the sectors.
        float radius=116*dp,dx=(x-weaponX)/radius,dy=(weaponY-y)/radius;
        if(Math.hypot(dx,dy)<.32f)dx=dy=0;
        input.stick(dx,dy);
    }
    private void weaponUp(float x,float y,long time) {
        removeCallbacks(weaponHold);
        float slop=ViewConfiguration.get(getContext()).getScaledTouchSlop();
        int flags=reload.up(x,y,time,slop,dp,(vehicleFlags&ACTIVE_PLASMID)!=0);
        int id=weaponId;weaponId=-1;
        if((flags&ReloadGesture.CLOSED)!=0) {
            GameActivity.nativeRadialAim(reload.mode(),(flags&ReloadGesture.COMMIT)!=0?1:0);
            input.stick(0,0);weaponPicker=false;input.up(id,x,y,time);return;
        }
        weaponPicker=false;
        if(!reloadRadial)weaponMove(x,y);
        input.up(id,x,y,time);
        if((flags&ReloadGesture.TOGGLE)!=0){input.pulse(TouchInput.ALT);return;}
        if((flags&ReloadGesture.RELOAD)!=0){
            input.pulse(TouchInput.RELOAD);
        }
    }
    /** Begin a swipe on the original bar at the selected weapon; false when the bar is not shown. */
    private boolean scrubStart(int id,float x,boolean fromButton) {
        int mask=weaponSlots,selected=(mask>>10)&15,start=-1;
        int[] slots=TouchLayout.weaponSlots(mask);
        for(int i=0;i<slots.length;++i)if(slots[i]==selected)start=i;
        if((mask&BAR_SHOWN)==0||slots.length<2||start<0)return false;
        float[] bar=weaponBar();
        scrubId=id;scrubSlots=slots;scrubStart=scrubIndex=start;scrubX=x;scrubButton=fromButton;
        scrubStep=clamp(bar!=null?bar[4]:48*dp,36*dp,64*dp);
        if(!fromButton)haptic(HapticFeedbackConstants.VIRTUAL_KEY);
        return true;
    }
    private void scrubMove(float x) {
        int next=TouchLayout.weaponIndex(scrubStart,x-scrubX,scrubStep,scrubSlots.length);
        if(scrubId<0||next==scrubIndex)return;
        scrubIndex=next;
        // The original bar enlarges the card and names it; nothing switches until release.
        if(!GameActivity.nativeTouchWeapon(1,scrubSlots[next],cursorContext)) { scrubId=-1;input.cancel();syncContext();return; }
        weaponTick();
    }
    private void scrubUp(float x,float y,long time) {
        scrubMove(x);
        int id=scrubId;scrubId=-1;
        if(id<0)return;
        boolean changed=scrubIndex!=scrubStart;
        GameActivity.nativeTouchWeapon(changed?2:3,scrubSlots[scrubIndex],cursorContext);
        if(changed)haptic(HapticFeedbackConstants.VIRTUAL_KEY);
        input.up(id,x,y,time);
        if(changed&&!scrubButton)markHint(HINT_WEAPON);
    }
    /** A short vibration for each weapon a swipe passes. */
    private void weaponTick() {
        if(!hapticOn||!(hapticStrength>0f))return;
        try {
            if(vibrator!=null&&vibrator.hasVibrator()) {
                if(hapticStrength>=1f)vibrator.vibrate(VibrationEffect.createPredefined(VibrationEffect.EFFECT_TICK));
                else vibrator.vibrate(VibrationEffect.createOneShot(20,Math.max(1,Math.min(255,Math.round(255f*hapticStrength)))));
                return;
            }
        } catch(RuntimeException ignored) { }
        haptic(HapticFeedbackConstants.CLOCK_TICK);
    }
    private void cancelWeapon() {
        removeCallbacks(weaponHold);
        if((reload.exit()&ReloadGesture.CLOSED)!=0)GameActivity.nativeRadialAim(-1,0);
        if(weaponId>=0){input.stick(0,0);input.up(weaponId,weaponX,weaponY);}
        weaponId=-1;weaponPicker=false;invalidate();
    }

    private float ammoHudTop() { return getHeight()-140*getHeight()/720f; }
    private boolean ammoHit(float x,float y) {
        if(!playing||editing||(weaponSlots&HANDS_HOLDING)==0||(weaponSlots&HANDS_MELEE)!=0)return false;
        float k=getHeight()/720f;
        // The counter with the ammo name; the group moves inward with the setting "HUD offset from the sides".
        float shift=getWidth()*Math.max(TouchLayout.hudOffset,TouchLayout.hudLeftMin);
        return x>=shift+8*k&&x<=shift+300*k&&y>=ammoHudTop()&&y<=getHeight()-12*k;
    }

    // ----------------------------------------------------------------- scores
    private void scoresDown(int id,float x,float y,long time) {
        if(scoresId>=0)return;
        haptic(HapticFeedbackConstants.VIRTUAL_KEY);
        if(input.latched(TouchInput.SCORES)) { input.toggle(TouchInput.SCORES);swallowed=id;return; }
        if(input.down(id,x,y,TouchInput.SCORES,TouchInput.PASSIVE,time)){scoresId=id;scoresTime=SystemClock.uptimeMillis();}
    }
    private void scoresUp(float x,float y,long time) {
        int id=scoresId;scoresId=-1;
        // A tap keeps the original scoreboard open: latch before the finger's hold ends.
        if(SystemClock.uptimeMillis()-scoresTime<SCORES_TAP_MS)input.toggle(TouchInput.SCORES);
        input.up(id,x,y,time);
    }

    // -------------------------------------------------------------------- pie
    private int[] pieItems(int kind) {
        if(kind==PIE_ABILITIES) return new int[]{TouchInput.WEAPON1,TouchInput.WEAPON1<<1,TouchInput.WEAPON1<<2,
            TouchInput.WEAPON1<<3,TouchInput.WEAPON1<<4,TouchInput.WEAPON1<<5,TouchInput.AMMO_UP,TouchInput.AMMO_DOWN,MORE_MAIN};
        if(kind==PIE_TOOLS)return new int[]{TouchInput.SCORES,TouchInput.MAP,
            SETTINGS,MORE_MAIN};
        int[] items=new int[TouchLayout.COUNT+12];
        int count=0;
        items[count++]=TouchInput.HEAL;
        if(inRadial(TouchLayout.HACK))items[count++]=TouchInput.HACK;
        items[count++]=TouchInput.HELP;
        if(inRadial(TouchLayout.RESCUE))items[count++]=TouchInput.RESCUE;
        // The diary is never context-gated and always here, wherever its own button is.
        items[count++]=DIARY_ITEM;
        items[count++]=FIND_ADAM_ITEM;
        items[count++]=SEATS;
        items[count++]=TOOLS;
        // BS2 T is ZoomCycle. Extra key items use utility ids (F8 mask is signed).
        items[count++]=EVE_ITEM;items[count++]=FOV_ITEM;
        if(!shown[TouchLayout.AIM])items[count++]=TouchInput.LOG;
        for(int control:TouchLayout.ORDER) {
            if(control!=TouchLayout.DIARY&&!TouchLayout.defaultRadial(control)&&availableInRadial(control))items[count++]=PIE_CONTROL-control;
        }
        if(availableInRadial(TouchLayout.INVENTORY))items[count++]=PIE_CONTROL-TouchLayout.INVENTORY;
        return Arrays.copyOf(items,count);
    }
    private boolean inRadial(int control) {
        return (displayMode(control)&TouchLayout.IN_RADIAL)!=0;
    }
    private boolean availableInRadial(int control) {
        if(control==TouchLayout.INVENTORY)return (inventoryDisplayMode()&TouchLayout.IN_RADIAL)!=0&&inventoryBarAvailable();
        return inRadial(control)&&control!=TouchLayout.MORE&&control!=TouchLayout.TK_SHIELD&&editable(control)&&gameplayAllows(control)&&handsAllow(control);
    }
    private int pieIcon(int item) {
        if(item<=PIE_CONTROL)return icon(PIE_CONTROL-item);
        switch(item) {
        case TouchInput.SCORES:return TouchIcons.SAVE;
        case TouchInput.MAP:return TouchIcons.LOAD;
        case TouchInput.HELP:return TouchIcons.HELP;
        case TouchInput.BEST:return TouchIcons.ALT;
        case TouchInput.HEAL:return TouchIcons.HEAL;
        case TouchInput.HACK:return TouchIcons.HACK;
        case TouchInput.RESCUE:return TouchIcons.USE;
        case DIARY_ITEM:return TouchIcons.HORN;
        case FIND_ADAM_ITEM:return TouchIcons.FEIGN;
        case EVE_ITEM:return TouchIcons.EVE;
        case TouchInput.LOG:return TouchIcons.ALT;
        case TouchInput.AMMO_UP:case TouchInput.AMMO_DOWN:return TouchIcons.FIRE;
        case SEATS:return TouchIcons.MORE;
        case TOOLS:return TouchIcons.MENU;
        case MORE_MAIN:return TouchIcons.BACK;
        case SETTINGS:return TouchIcons.SETTINGS;
        default:return 0;
        }
    }
    /** Short caption inside a sector, or the full name in the pie's centre. */
    private String pieLabel(int item,boolean full) {
        if(item<=PIE_CONTROL) {
            int control=PIE_CONTROL-item;
            if(control==TouchLayout.WEAPON)return full?text("Reload / EVE","Зарядить / EVE"):text("Reload","Зарядить");
            if(control==TouchLayout.INVENTORY&&!full)return text("Weapons","Оружие");
            if(control==TouchLayout.ALT&&!full)return text("Plasmid","Плазмид");
            return label(control);
        }
        for(int i=0;i<ABILITY_COUNT;++i)if(item==TouchInput.WEAPON1<<i)
            return full?text("Plasmid shortcut ","Выбор плазмида ")+(i+1):"F"+(i+1);
        switch(item) {
        case TouchInput.SCORES:return full?text("Quick save","Быстрое сохранение"):text("Save","Сохр.");
        case TouchInput.MAP:return full?text("Quick load","Быстрая загрузка"):text("Load","Загр.");
        case TouchInput.HELP:return full?text("Context help","Помощь"):text("Help","Помощь");
        case TouchInput.BEST:return full?text("Zoom cycle","Режим прицела"):text("Zoom","Прицел");
        case TouchInput.LOG:return full?text("Zoom cycle","Прицел"):text("Aim","Прицел");
        case EVE_ITEM:return full?text("EVE hypo","EVE-гипо"):"EVE";
        case FOV_ITEM:return full?text("Field of view","Угол обзора"):text("FOV","Обзор");
        case SLOT2_ITEM:return full?text("Quick slot 2","Быстрый слот 2"):"F7";
        case SLOT3_ITEM:return full?text("Quick slot 3","Быстрый слот 3"):"F8";
        case TouchInput.HEAL:return full?text("First aid kit","Аптечка"):text("Heal","Лечить");
        case TouchInput.HACK:return full?text("Hack or harvest Little Sister (B)","Взлом или сбор АДАМ у Сестрички (B)"):
            (vehicleFlags&(CONTEXT_RESCUE|CONTEXT_HARVEST))!=0?text("Harvest","Сбор"):text("Hack","Взлом");
        case TouchInput.RESCUE:return full?text("Rescue Little Sister","Спасти Сестричку"):text("Rescue","Спасти");
        case DIARY_ITEM:return full?text("Audio diary","Аудиодневник"):text("Diary","Дневник");
        case FIND_ADAM_ITEM:return full?text("Hold to find an ADAM corpse (R)","Удерживайте для поиска тела с АДАМ (R)"):text("ADAM","АДАМ");
        case TouchInput.AMMO_UP:return full?text("Previous ammo type","Предыдущие патроны"):text("Ammo-","Патр.-");
        case TouchInput.AMMO_DOWN:return full?text("Next ammo type","Следующие патроны"):text("Ammo+","Патр.+");
        case SEATS:return full?text("Plasmids and ammo types","Плазмиды и типы патронов"):text("Ammo","Патроны");
        case TOOLS:return full?text("Save, load and options","Сохранение, загрузка и опции"):text("More","Далее");
        case MORE_MAIN:return full?text("Back to actions","Назад к действиям"):text("Back","Назад");
        case SETTINGS:return full?text("Additional settings","Дополнительно"):text("Options","Опции");
        default:return "";
        }
    }
    private void openPie(int id,float x,float y,int kind,int source) {
        closePie();
        pieItems=pieItems(kind);pieKind=kind;pieSource=source;
        pieOpen=true;pieId=id;pieSelected=-1;pieDragged=pieSticky=false;pieStartX=x;pieStartY=y;
        pieR=pieRadius(pieItems.length);
        pieX=clamp(x,safe.left+pieR,Math.max(safe.left+pieR,getWidth()-safe.right-pieR));
        pieY=clamp(y,safe.top+pieR,Math.max(safe.top+pieR,getHeight()-safe.bottom-pieR));
        haptic(HapticFeedbackConstants.VIRTUAL_KEY);
        // The first time, the pie's own title teaches the faster hold-and-slide gesture.
        pieHint=kind!=PIE_ACTIONS||(hintsSeen&HINT_MORE)!=0?null:source<0?
            text("Hold the health gauge and slide toward an action","Удерживайте шкалу здоровья и проведите к действию"):
            text("Hold More and slide toward an action","Удерживайте «Ещё» и проведите к действию");
        if(pieHint!=null)markHint(HINT_MORE);
        invalidate();
    }
    /** Radius of the item icons: the middle of each sector's usable depth. */
    private float pieRing() { return pieR*.70f; }
    private float pieRadius(int count) {
        float preferred=count>5?128+6*Math.max(0,count-9):118;
        return Math.min(preferred*dp*Math.max(1,layoutScale),Math.min(height(),width())*.45f);
    }
    /**
     * Caption room in a sector: the chord at the inner edge of a caption under
     * the top icon, the narrowest place, so every caption keeps one size and
     * stays inside its own sector.
     */
    private float pieCaptionWidth(int count) {
        float edge=pieRing()-20*dp;
        return Math.min((float)(2*edge*Math.sin(Math.PI/Math.max(2,count)))-6*dp,pieR*.64f-6*dp);
    }
    private void closePie() {
        if(!pieOpen)return;
        removeCallbacks(adamHold);
        pieOpen=false;pieId=-1;pieSelected=-1;pieSource=-1;invalidate();
    }
    private void selectSector(int index) {
        removeCallbacks(adamHold);
        pieSelected=index;
        if(index>=0&&pieItems[index]==FIND_ADAM_ITEM)postDelayed(adamHold,250);
    }
    /** True when the pie consumed this new contact. */
    private boolean pieDown(int id,float x,float y) {
        if(pieId>=0)return false; // Another finger already drags it: other contacts keep playing.
        int hit=TouchLayout.pieHit(x,y,pieX,pieY,pieR*.36f,pieR,pieItems.length);
        if(hit==-1) {
            // A kept-open pie is dismissed by the next touch elsewhere, which does nothing else.
            closePie();swallowed=id;return true;
        }
        pieId=id;pieSticky=true;selectSector(hit>=0?hit:-1);invalidate();
        return true;
    }
    private void pieMove(float x,float y) {
        int next;
        if(pieSticky)next=TouchLayout.pieHit(x,y,pieX,pieY,pieR*.36f,pieR,pieItems.length);
        else {
            if(Math.hypot(x-pieStartX,y-pieStartY)>12*dp)pieDragged=true;
            // Marking-menu direction from the finger, wherever the clamped pie is drawn.
            next=pieDragged?TouchLayout.sector(x-pieStartX,y-pieStartY,pieItems.length,24*dp):-1;
        }
        if(next<0)next=-1;
        if(next!=pieSelected) {
            selectSector(next);
            if(next>=0)haptic(HapticFeedbackConstants.CLOCK_TICK);
        }
    }
    private void pieUp(float x,float y) {
        pieMove(x,y);
        if(!pieSticky&&!pieDragged) {
            // A tap keeps the pie open for a second tap on an item.
            pieSticky=true;pieId=-1;pieSelected=-1;invalidate();return;
        }
        int selected=pieSelected;
        boolean center=pieSticky&&TouchLayout.pieHit(x,y,pieX,pieY,pieR*.36f,pieR,pieItems.length)==TouchLayout.CENTER;
        if(selected>=0||center||!pieSticky) {
            int item=selected>=0?pieItems[selected]:0;
            closePie();
            if(item!=0)pieSelect(item);
        } else { pieId=-1;pieSelected=-1; }
        invalidate();
    }
    private void pieSelect(int item) {
        haptic(HapticFeedbackConstants.VIRTUAL_KEY);
        // A tap (including accessibility clicks) gives the player a short look at the trail.
        // A longer press already transferred to the finger and never reaches this path.
        if(item==FIND_ADAM_ITEM){input.toggleAdamSearch();return;}
        // "[" = AmmoSelectionDown, the other way round than AMMO_DOWN, whose native key is "]" = AmmoSelectionUp (DefUser.ini).
        if(item==TouchInput.AMMO_UP){activity().pulseExtraTouchKey(item,0xDB,cursorContext);return;}
        if(item==EVE_ITEM){pulseAction(TouchInput.EVE);return;}
        if(item==FOV_ITEM){pulseAction(TouchInput.FOV);return;}
        if(item==SLOT2_ITEM){pulseAction(TouchInput.CONTAINER2);return;}
        if(item==SLOT3_ITEM){pulseAction(TouchInput.CONTAINER3);return;}
        if(item==DIARY_ITEM){input.pulse(TouchInput.RESCUE);return;}
        if(item==SEATS) { openPie(-1,pieX,pieY,PIE_ABILITIES,pieSource);return; }
        if(item==TOOLS) { openPie(-1,pieX,pieY,PIE_TOOLS,pieSource);return; }
        if(item==MORE_MAIN) { openPie(-1,pieX,pieY,PIE_ACTIONS,pieSource);return; }
        if(item==SETTINGS){release();if(settingsAction!=null)settingsAction.run();return;}
        if(item<=PIE_CONTROL) {
            int control=PIE_CONTROL-item;
            if(!availableInRadial(control))return;
            if(control==TouchLayout.INVENTORY) {
                refreshInventory();
                inventoryBar.open(SystemClock.uptimeMillis());
                invalidate();
                return;
            }
            if(control==TouchLayout.PAUSE){activate(control);return;}
            item=control==TouchLayout.WEAPON?TouchInput.RELOAD:action(control);
        }
        if(AssignableActions.pulse(item)){pulseAction(item);return;}
        if(item==TouchInput.COMMAND)input.pulseDelayed(item,120);
        else input.pulse(item);
    }
    private void drawPie(Canvas canvas) {
        int n=pieItems.length;
        if(n==0)return;
        float r=pieR,inner=r*.36f,sweep=360f/n;
        paint.setStyle(Paint.Style.FILL);paint.setColor(0xE8101317);canvas.drawCircle(pieX,pieY,r,paint);
        if(pieSelected>=0) {
            paint.setColor(0xF0000000|(ACCENT&0xFFFFFF));
            canvas.drawArc(pieX-r,pieY-r,pieX+r,pieY+r,-90-sweep*.5f+pieSelected*sweep,sweep,true,paint);
        }
        paint.setStyle(Paint.Style.STROKE);paint.setStrokeWidth(1.5f*dp);paint.setColor(0x40FFFFFF);
        for(int i=0;i<n;++i) {
            double a=Math.toRadians(-90-sweep*.5f+i*sweep);
            canvas.drawLine(pieX+(float)Math.cos(a)*inner,pieY+(float)Math.sin(a)*inner,
                pieX+(float)Math.cos(a)*r,pieY+(float)Math.sin(a)*r,paint);
        }
        canvas.drawCircle(pieX,pieY,r-.75f*dp,paint);
        paint.setStyle(Paint.Style.FILL);paint.setColor(0xF5181C22);canvas.drawCircle(pieX,pieY,inner,paint);
        float ring=pieRing(),caption=pieCaptionWidth(n);
        for(int i=0;i<n;++i) {
            double a=TouchLayout.sectorAngle(i,n);
            float ix=pieX+(float)Math.sin(a)*ring,iy=pieY-(float)Math.cos(a)*ring;
            int ink=i==pieSelected?0xFF101317:0xFFFFFFFF;
            int icon=pieIcon(pieItems[i]);
            if(icon!=0) {
                TouchIcons.draw(canvas,paint,icon,ix,iy-8*dp,24*dp,ink);
                drawText(canvas,pieLabel(pieItems[i],false),ix,iy+14*dp,11*dp,caption,ink);
            } else drawText(canvas,pieLabel(pieItems[i],false),ix,iy,24*dp,caption,ink);
        }
        // The centre shows what a release does; the full name sits in a pill clear of the pie.
        int selected=pieSelected>=0?pieItems[pieSelected]:0,centreIcon=selected!=0?pieIcon(selected):TouchIcons.CLOSE;
        if(centreIcon!=0)TouchIcons.draw(canvas,paint,centreIcon,pieX,pieY,Math.min(30*dp,inner*1.1f),selected!=0?ACCENT:0xB0FFFFFF);
        else drawText(canvas,pieLabel(selected,false),pieX,pieY,24*dp,inner*1.6f,ACCENT);
        String title=selected!=0?pieLabel(selected,true):pieHint!=null?pieHint:
            pieKind==PIE_ABILITIES?text("Choose an ability","Выберите способность"):text("Choose an action","Выберите действие");
        paint.setTextSize(14*dp);
        float titleWidth=Math.min(paint.measureText(title),pieTitleWidth());
        float ty=pieY-r-safe.top>=40*dp?pieY-r-22*dp:pieY+r+22*dp;
        float half=titleWidth*.5f+16*dp,tx=Math.max(safe.left+half+6*dp,Math.min(getWidth()-safe.right-half-6*dp,pieX));
        float[] pill={tx-half,ty-16*dp,tx+half,ty+16*dp};
        paint.setStyle(Paint.Style.FILL);paint.setColor(0xE8101317);
        canvas.drawRoundRect(pill[0],pill[1],pill[2],pill[3],16*dp,16*dp,paint);
        drawText(canvas,title,tx,ty,14*dp,pieTitleWidth(),selected!=0?ACCENT:0xFFFFFFFF);
    }
    private float pieTitleWidth() { return Math.min(pieR*2.4f,width()-32*dp); }

    // ------------------------------------------------------------------ hints
    private void offer(int kind,String english,String russian) {
        long now=SystemClock.uptimeMillis();
        if((hintsSeen&kind)!=0||(hintText!=null&&now<hintUntil))return;
        hintText=text(english,russian);hintUntil=now+HINT_MS;
        postInvalidateDelayed(HINT_MS+50);invalidate();
        markHint(kind);
    }
    private void showHint(String value) {
        hintText=value;hintUntil=SystemClock.uptimeMillis()+HINT_MS;
        postInvalidateDelayed(HINT_MS+50);invalidate();
    }
    private void markHint(int kind) {
        if((hintsSeen&kind)==kind)return;
        hintsSeen|=kind;
        PortPreferences p=preferences();
        if(p!=null){p.put("touchHints",hintsSeen);activity().savePortSettings(null);}
    }
    private void offerHint() {
        if(!playing||editing||!authoritative||!touchEnabled||!touchPrompts||(vehicleFlags&CONTEXT_CINEMATIC)!=0)return;
        long remaining=hintUntil-SystemClock.uptimeMillis();
        if(hintText!=null&&remaining>0){postDelayed(hintCheck,remaining+50);return;}
        int weapons=loadout.count(Loadout.WEAPONS),plasmids=loadout.count(Loadout.PLASMIDS);
        if((hintsSeen&HINT_LOOK)==0)offer(HINT_LOOK,fireCamera==0?
            "Drag on the right to look · hold a fire button and drag to aim while shooting":
            "Drag on the right to look",
            fireCamera==0?"Ведите пальцем справа — обзор · держите кнопку огня и ведите — стрельба с прицеливанием":
            "Ведите пальцем справа — обзор");
        else if(shown[TouchLayout.WEAPON]&&weapons>1&&(hintsSeen&HINT_WEAPONS2)==0)offer(HINT_WEAPONS2,
            "Reload button: swipe left or right to change the weapon, up or down for the plasmid · hold, then up or down for the wheel",
            "Кнопка перезарядки: смахните влево или вправо — оружие, вверх или вниз — плазмид · удержите и ведите вверх или вниз — колесо");
        else if(shown[TouchLayout.BOARD]&&plasmids>1&&(hintsSeen&HINT_PLASMIDS2)==0)offer(HINT_PLASMIDS2,
            "Plasmid: tap for the next one · hold for the wheel · swipe up or down to switch plasmids",
            "Плазмид: касание — следующий · удержание — колесо · смахивание вверх или вниз меняет плазмиды");
        else if(joint!=null&&plasmids>0&&(hintsSeen&HINT_JOINT)==0)offer(HINT_JOINT,
            "The zone between weapon and plasmid uses both hands at once","Зона между оружием и плазмидом — обе руки сразу");
        else if(shown[TouchLayout.EVE]&&(hintsSeen&HINT_EVE)==0)offer(HINT_EVE,
            "The button under the health bar injects an EVE hypo","Кнопка под шкалой здоровья — укол EVE");
        else if((weaponSlots&HANDS_HOLDING)!=0&&(hintsSeen&HINT_AMMO)==0)offer(HINT_AMMO,"Hold the ammo counter to switch ammo types",
            "Удерживайте счётчик патронов, чтобы сменить тип боеприпасов");
        else if(vitalsControl&&(vehicleFlags&CONTEXT_VITALS)!=0&&(hintsSeen&HINT_VITALS)==0)offer(HINT_VITALS,"Health gauge: tap for a first aid kit · hold for more actions",
            "Шкала здоровья: касание — аптечка · удержание — другие действия");
        else if((hintsSeen&HINT_PANEL)==0)offer(HINT_PANEL,"Hold Pause to change the button layout","Удерживайте паузу, чтобы настроить раскладку кнопок");
        else return;
        postDelayed(hintCheck,HINT_MS+50);
    }

    // ----------------------------------------------------------------- editor
    private int toolHit(float x,float y) {
        for(int i=0;i<tools.length;++i) {
            float[] r=tools[i];
            if(r!=null&&x>=r[0]-6*dp&&x<=r[2]+6*dp&&y>=r[1]-6*dp&&y<=r[3]+6*dp)return i;
        }
        return -1;
    }
    private boolean editTouch(MotionEvent event) {
        int action=event.getActionMasked(),index=event.getActionIndex(),id=event.getPointerId(index);
        float x=event.getX(index),y=event.getY(index);
        prepareClassicLayout();
        if(action==MotionEvent.ACTION_DOWN) {
            int tool=toolHit(x,y);
            if(tool>=0&&toolId<0){toolId=id;toolPressed=tool;}
            else if(editId<0) {
                int control=hit(x,y);
                if(control>=0){editId=id;editControl=control;editDX=controlX[control]-x;editDY=controlY[control]-y;
                    haptic(HapticFeedbackConstants.VIRTUAL_KEY);}
            }
        } else if(action==MotionEvent.ACTION_POINTER_DOWN&&editId>=0&&pinchId<0) {
            int first=event.findPointerIndex(editId);
            if(first>=0) {
                float span=(float)Math.hypot(x-event.getX(first),y-event.getY(first));
                if(span>=12*dp){pinchId=id;pinchSpan=span;pinchSize=buttonSize(editControl)/dp;}
            }
        } else if(action==MotionEvent.ACTION_MOVE) {
            int pointer=editId<0?-1:event.findPointerIndex(editId);
            int other=pinchId<0?-1:event.findPointerIndex(pinchId);
            if(pointer>=0) {
                float px=event.getX(pointer),py=event.getY(pointer);
                if(other>=0) {
                    float span=(float)Math.hypot(px-event.getX(other),py-event.getY(other));
                    resizeEditedButton(pinchSize*span/pinchSpan);
                } else dragTo(editControl,px+editDX,py+editDY);
            }
        } else if(action==MotionEvent.ACTION_UP||action==MotionEvent.ACTION_POINTER_UP) {
            if(id==toolId) {
                int tool=toolPressed;toolId=toolPressed=-1;
                if(toolHit(x,y)==tool)tool(tool);
            }
            if(id==editId)editId=pinchId=-1;
            else if(id==pinchId) {
                pinchId=-1;
                int first=event.findPointerIndex(editId);
                if(first>=0){editDX=controlX[editControl]-event.getX(first);editDY=controlY[editControl]-event.getY(first);}
            }
        }
        invalidate();return true;
    }
    private void dragTo(int control,float x,float y) {
        if(control<0)return;
        float nx=clamp((x-safe.left)/width(),0,1),ny=clamp((y-safe.top)/height(),0,1);
        customX[control]=leftHanded&&TouchLayout.mirrored(control)?1-nx:nx;customY[control]=ny;
        layoutDirty=true;
    }
    private void tool(int tool) {
        if(tool==TOOL_DONE)finishEditing(true);
        else if(tool==TOOL_RESET)resetLayout();
        else if(tool==TOOL_BUTTONS)openButtonOptions();
        else if(tool==TOOL_CANCEL)finishEditing(false);
    }
    private void resizeEditedButton(float diameter) {
        customSize[editControl]=Math.round(clamp(diameter,TouchLayout.MIN_DP,TouchLayout.MAX_DP));
        layoutDirty=true;invalidate();
    }
    // ----------------------------------------------------------------- layout panel (hold Pause)
    /** Settings the panel changes at once; Cancel puts the values from the start of the editing back. */
    private static final String[] PANEL_KEYS={"touchPreset","touchButtonCount","touchSwitch","touchFireCamera","touchOpacity","touchScale","hudOffset"};
    private String[] panelBefore;
    private void savePanelSettings() {
        PortPreferences p=preferences();
        if(p==null||panelBefore!=null)return;
        panelBefore=new String[PANEL_KEYS.length];
        for(int i=0;i<PANEL_KEYS.length;++i)panelBefore[i]=p.getString(PANEL_KEYS[i],"");
    }
    private void restorePanelSettings(PortPreferences p) {
        if(p==null||panelBefore==null)return;
        for(int i=0;i<PANEL_KEYS.length;++i)p.put(PANEL_KEYS[i],panelBefore[i]);
        applyPanelSettings();
    }
    /** The part of reloadSettings that the panel shows live, without leaving the editor. */
    private void applyPanelSettings() {
        PortPreferences p=preferences();
        if(p==null)return;
        TouchLayout.preset=Math.max(0,Math.min(2,p.getInt("touchPreset",0)));
        buttonCount=TouchLayout.BUTTON_COUNTS[Math.max(0,Math.min(2,p.getInt("touchButtonCount",0)))];
        twoSwitches=p.getInt("touchSwitch",0)==1;
        fireCamera=Math.max(0,Math.min(2,p.getInt("touchFireCamera",0)));
        input.fireCamera(fireCamera);
        opacity=clamp(p.getFloat("touchOpacity",OPACITY_DEFAULT),.2f,1);
        scale=clamp(p.getFloat("touchScale",1),.65f,1.6f);
        TouchLayout.hudOffset=GameActivity.hudOffset(p)/100f;
        activity().hudOffsetChanged();
        layoutDirty=true;invalidate();
    }
    private void panelSetting(String key,Object value) {
        PortPreferences p=preferences();
        if(p==null)return;
        p.put(key,value);applyPanelSettings();
    }
    private boolean ownLayout() {
        for(int i=0;i<TouchLayout.COUNT;++i)if(!Float.isNaN(customX[i])||customSize[i]>0)return true;
        return false;
    }
    private void clearOwnLayout() { loadCustomLayout(null);layoutDirty=true;invalidate(); }
    private void openLayoutPanel() { if(!editing)editLayout();openButtonOptions(); }
    private final class LayoutPanel extends LinearLayout {
        private final Spinner preset;
        private boolean filling;
        LayoutPanel() {
            super(GameControls.this.getContext());
            setOrientation(VERTICAL);
            int padding=Math.round(20*dp);
            setPadding(padding,0,padding,0);
            PortPreferences p=preferences();
            preset=choice(text("Scheme","Схема"),new String[]{text("Joint","Связка"),text("Two hands","Две руки"),text("Triggers","Триггеры"),text("Own","Своя")},
                ownLayout()?3:TouchLayout.preset,value->{
                    if(value==3)return;
                    clearOwnLayout();panelSetting("touchPreset",value);
                });
            choice(text("Buttons on screen","Кнопок на экране"),new String[]{"8","10","13"},p.getInt("touchButtonCount",0),value->panelSetting("touchButtonCount",value));
            choice(text("Legacy separate switch button","Старая отдельная кнопка переключения"),
                new String[]{text("Hidden (swipe on reload/plasmid)","Скрыта (переключение жестами)"),text("Show legacy switch","Показать старую кнопку")},
                p.getInt("touchSwitch",0),value->panelSetting("touchSwitch",value));
            TextView swipeHelp=new TextView(getContext());swipeHelp.setTextSize(14);
            swipeHelp.setText(text("Reload button: swipe left or right to change the weapon, up or down for the plasmid; a longer swipe passes several. Hold, then up or down: wheel. The left plasmid button does the same for plasmids.",
                "Кнопка перезарядки: смахните влево или вправо — оружие, вверх или вниз — плазмид; длинное движение проходит несколько. Удержите и ведите вверх или вниз — колесо. Левая кнопка плазмида так же меняет плазмиды."));addView(swipeHelp);
            choice(text("Camera while firing","Камера при стрельбе"),new String[]{text("Both buttons","Обе кнопки"),text("Weapon","Оружие"),text("None","Нет")},
                p.getInt("touchFireCamera",0),value->panelSetting("touchFireCamera",value));
            slider(text("Opacity of all buttons, %","Непрозрачность всех кнопок, %"),20,100,Math.round(opacity*100),value->panelSetting("touchOpacity",value/100f));
            slider(text("Size of all buttons, %","Размер всех кнопок, %"),65,160,Math.round(scale*100),value->panelSetting("touchScale",value/100f));
            slider(text("HUD offset from the sides, %","Отступ интерфейса от краёв, %"),0,15,GameActivity.hudOffset(p),value->panelSetting("hudOffset",value));
            TextView part=new TextView(getContext());part.setTextSize(16);part.setPadding(0,Math.round(14*dp),0,0);
            part.setText(text("Selected button","Выбранная кнопка"));addView(part);
            addView(new ButtonOptions(()->{filling=true;if(ownLayout())preset.setSelection(3);filling=false;}));
        }
        private Spinner choice(String title,String[] names,int selected,java.util.function.IntConsumer changed) {
            LinearLayout row=new LinearLayout(getContext());row.setGravity(android.view.Gravity.CENTER_VERTICAL);
            TextView label=new TextView(getContext());label.setText(title);label.setTextSize(14);row.addView(label,new LayoutParams(0,-2,1));
            Spinner spinner=new Spinner(getContext());
            ArrayAdapter<String> adapter=new ArrayAdapter<>(getContext(),android.R.layout.simple_spinner_item,names);
            adapter.setDropDownViewResource(android.R.layout.simple_spinner_dropdown_item);
            spinner.setAdapter(adapter);spinner.setSelection(Math.max(0,Math.min(names.length-1,selected)));
            row.addView(spinner,new LayoutParams(0,Math.round(44*dp),1.7f));addView(row);
            spinner.setOnItemSelectedListener(new AdapterView.OnItemSelectedListener() {
                private int previous=spinner.getSelectedItemPosition();
                @Override public void onItemSelected(AdapterView<?> parent,View view,int position,long id) {
                    if(position==previous)return;
                    previous=position;if(!filling)changed.accept(position);
                }
                @Override public void onNothingSelected(AdapterView<?> parent) {}
            });
            return spinner;
        }
        private void slider(String title,int low,int high,int value,java.util.function.IntConsumer changed) {
            TextView label=new TextView(getContext());label.setText(title+"  "+value);addView(label);
            SeekBar bar=new SeekBar(getContext());bar.setMax(high-low);bar.setProgress(value-low);bar.setContentDescription(title);
            addView(bar,new LayoutParams(-1,Math.round(38*dp)));
            bar.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
                @Override public void onProgressChanged(SeekBar source,int progress,boolean user) {
                    if(!user)return;
                    label.setText(title+"  "+(low+progress));changed.accept(low+progress);
                }
                @Override public void onStartTrackingTouch(SeekBar source) {}
                @Override public void onStopTrackingTouch(SeekBar source) {}
            });
        }
    }
    private void openButtonOptions() {
        if(editOptions!=null)return;
        // Own title and one row of buttons: the three standard ones stack in a narrow window and the last is cut off.
        LinearLayout body=new LinearLayout(getContext());body.setOrientation(LinearLayout.VERTICAL);
        TextView title=new TextView(getContext());title.setText(text("Button layout","Раскладка кнопок"));title.setTextSize(18);
        title.setPadding(Math.round(20*dp),Math.round(12*dp),Math.round(20*dp),Math.round(6*dp));body.addView(title);
        ScrollView scroll=new ScrollView(getContext());
        scroll.addView(new LayoutPanel());
        body.addView(scroll,new LinearLayout.LayoutParams(-1,0,1));
        LinearLayout row=new LinearLayout(getContext());row.setPadding(Math.round(8*dp),0,Math.round(8*dp),0);body.addView(row);
        AlertDialog dialog=new AlertDialog.Builder(getContext()).setView(body).create();
        String[] names={text("Cancel","Отменить"),text("Move","Расставить"),text("Done","Готово")};
        for(int i=0;i<names.length;++i) {
            int which=i;
            Button button=new Button(getContext(),null,android.R.attr.borderlessButtonStyle);
            button.setText(names[i]);button.setAllCaps(false);button.setSingleLine(true);button.setTextSize(15);
            button.setPadding(0,0,0,0);button.setMinWidth(0);button.setMinimumWidth(0);
            button.setOnClickListener(view->{dialog.dismiss();if(which!=1)finishEditing(which==2);});
            row.addView(button,new LinearLayout.LayoutParams(0,Math.round(46*dp),1));
        }
        editOptions=dialog;
        dialog.setOnDismissListener(closed->{if(editOptions==closed)editOptions=null;});
        dialog.show();
        // The buttons at both sides stay in sight: the panel is a narrow column and does not darken the game.
        android.view.Window window=dialog.getWindow();
        if(window!=null) {
            window.clearFlags(android.view.WindowManager.LayoutParams.FLAG_DIM_BEHIND);
            window.setLayout(Math.round(Math.min(width()*.44f,520*dp)),Math.round(height()*.94f));
        }
    }
    private final class ButtonOptions extends LinearLayout {
        private final TextView sizeLabel,opacityLabel;
        private final SeekBar size,barOpacity;
        private final CheckBox screen,radial;
        private final Button resetBar;
        private boolean refreshing;
        private final Runnable changed;

        ButtonOptions(Runnable changed) {
            super(GameControls.this.getContext());
            this.changed=changed;
            setOrientation(VERTICAL);
            int[] ids=java.util.stream.IntStream.concat(
                Arrays.stream(TouchLayout.ORDER).filter(GameControls.this::editable),
                java.util.stream.IntStream.of(TouchLayout.INVENTORY)).toArray();
            String[] names=new String[ids.length];
            int selected=0;
            for(int i=0;i<ids.length;++i) {
                names[i]=label(ids[i]);
                if(ids[i]==editControl)selected=i;
            }
            Spinner selection=new Spinner(getContext());
            ArrayAdapter<String> adapter=new ArrayAdapter<>(getContext(),android.R.layout.simple_spinner_item,names);
            adapter.setDropDownViewResource(android.R.layout.simple_spinner_dropdown_item);
            selection.setAdapter(adapter);addView(selection,new LayoutParams(-1,Math.round(48*dp)));
            selection.setSelection(selected);

            sizeLabel=new TextView(getContext());addView(sizeLabel);
            size=new SeekBar(getContext());size.setMax(TouchLayout.MAX_DP-(int)TouchLayout.MIN_DP);
            size.setContentDescription(text("Button size","Размер кнопки"));
            addView(size,new LayoutParams(-1,Math.round(44*dp)));
            screen=new CheckBox(getContext());screen.setText(text("Show on screen","Показывать на экране"));addView(screen);
            radial=new CheckBox(getContext());radial.setText(text("Show in radial menu","Показывать в радиальном меню"));addView(radial);
            opacityLabel=new TextView(getContext());addView(opacityLabel);
            barOpacity=new SeekBar(getContext());barOpacity.setMax(90);
            barOpacity.setContentDescription(text("Button opacity","Непрозрачность кнопки"));
            addView(barOpacity,new LayoutParams(-1,Math.round(44*dp)));
            resetBar=new Button(getContext());
            resetBar.setText(text("Reset this button","Сбросить эту кнопку"));
            addView(resetBar);
            refresh();

            selection.setOnItemSelectedListener(new AdapterView.OnItemSelectedListener() {
                @Override public void onItemSelected(AdapterView<?> parent,View row,int position,long id) {
                    editControl=ids[position];refresh();GameControls.this.invalidate();
                }
                @Override public void onNothingSelected(AdapterView<?> parent) {}
            });
            size.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
                @Override public void onProgressChanged(SeekBar bar,int value,boolean user) {
                    if(!user)return;
                    resizeEditedButton(value+TouchLayout.MIN_DP);
                    showSize(customSize[editControl]);changed.run();
                }
                @Override public void onStartTrackingTouch(SeekBar bar) {}
                @Override public void onStopTrackingTouch(SeekBar bar) {}
            });
            screen.setOnCheckedChangeListener((box,checked)->place(TouchLayout.ON_SCREEN,checked));
            radial.setOnCheckedChangeListener((box,checked)->place(TouchLayout.IN_RADIAL,checked));
            barOpacity.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
                @Override public void onProgressChanged(SeekBar bar,int value,boolean user) {
                    if(!user)return;
                    if(editControl==TouchLayout.INVENTORY)inventoryOpacity=Math.max(20,value+10);
                    else customOpacity[editControl]=value+10;
                    showOpacity();
                    GameControls.this.invalidate();
                }
                @Override public void onStartTrackingTouch(SeekBar bar) {}
                @Override public void onStopTrackingTouch(SeekBar bar) {}
            });
            resetBar.setOnClickListener(button->{
                int bar=editControl;
                customX[bar]=customY[bar]=Float.NaN;
                customSize[bar]=0;
                customDisplay[bar]=-1;customOpacity[bar]=0;
                if(bar==TouchLayout.INVENTORY)inventoryOpacity=100;
                layoutDirty=true;
                refresh();
                GameControls.this.invalidate();
            });
        }
        private void showSize(int diameter) {
            sizeLabel.setText(text("Size","Размер")+"  "+diameter+" dp");
        }
        private void showOpacity() {
            opacityLabel.setText(text("Opacity","Непрозрачность")+"  "+shownOpacity()+"%");
        }
        private int shownOpacity() {
            return editControl==TouchLayout.INVENTORY?inventoryOpacity:customOpacity[editControl]>0?customOpacity[editControl]:Math.round(opacity*100);
        }
        private void refresh() {
            refreshing=true;
            int mode=editControl==TouchLayout.INVENTORY?inventoryDisplayMode():displayMode(editControl);
            screen.setChecked((mode&TouchLayout.ON_SCREEN)!=0);
            radial.setChecked((mode&TouchLayout.IN_RADIAL)!=0);
            radial.setEnabled(editControl!=TouchLayout.MORE&&editControl!=TouchLayout.TK_SHIELD);
            boolean fixed=editControl==TouchLayout.PAUSE;
            int diameter=fixed?(int)TouchLayout.designSize(TouchLayout.PAUSE):
                customSize[editControl]>0?customSize[editControl]:Math.round(buttonSize(editControl)/dp);
            size.setEnabled(!fixed);size.setProgress(diameter-(int)TouchLayout.MIN_DP);showSize(diameter);
            barOpacity.setProgress(shownOpacity()-10);
            showOpacity();
            refreshing=false;
        }
        private void place(int location,boolean checked) {
            if(refreshing)return;
            int mode=editControl==TouchLayout.INVENTORY?inventoryDisplayMode():displayMode(editControl);
            customDisplay[editControl]=checked?mode|location:mode&~location;
            layoutDirty=true;GameControls.this.invalidate();
        }
    }

    // ------------------------------------------------------------------- gyro
    /** Re-evaluate after a controller prompt or pause dialog releases the listener. */
    void refreshGyro() { updateGyro(); }
    private void updateGyro() {
        if(input==null)return;
        // View.isShown() is not a gyro gate. Connecting a controller hides the touch
        // overlay and the prompt releases this listener; aim still follows the mode.
        // Window focus, gameplay, the editor, the pie and cinematics still stop it.
        boolean active=focused&&playing&&!editing&&!pieOpen&&(vehicleFlags&CONTEXT_CINEMATIC)==0&&gyroWanted(gyroMode,
            (input.held()&TouchInput.FIRE)!=0||(vehicleFlags&CONTEXT_FIRING)!=0,(vehicleFlags&CONTEXT_AIMING)!=0);
        if(active!=gyroActive) { sensorTime=0;gyroActive=active; }
        if(active&&gyro!=null&&!gyroListening)gyroListening=sensors.registerListener(this,gyro,SensorManager.SENSOR_DELAY_GAME);
        else if(!active)stopGyro();
    }
    static boolean gyroWanted(int mode,boolean firing,boolean aiming) {
        return mode==2||(mode==1&&firing)||(mode==3&&aiming)||(mode==4&&(firing||aiming));
    }
    private void stopGyro() {
        if(gyroListening&&sensors!=null)sensors.unregisterListener(this);
        gyroListening=false;sensorTime=0;
    }
    @Override public void onAccuracyChanged(Sensor sensor,int accuracy) { }
    @Override public void onSensorChanged(SensorEvent event) {
        if(!gyroActive||event.sensor.getType()!=Sensor.TYPE_GYROSCOPE) { sensorTime=0;return; }
        Display display=getDisplay();int rotation=display==null?Surface.ROTATION_0:display.getRotation();
        long previous=sensorTime;sensorTime=event.timestamp;
        if(rotation!=sensorRotation) { sensorRotation=rotation;return; }
        double dt=(event.timestamp-previous)*1e-9;
        if(previous==0||dt<=0||dt>.1)return;
        float pitchRate,yawRate;
        switch(rotation) {
        case Surface.ROTATION_90:pitchRate=event.values[1];yawRate=-event.values[0];break;
        case Surface.ROTATION_180:pitchRate=-event.values[0];yawRate=-event.values[1];break;
        case Surface.ROTATION_270:pitchRate=-event.values[1];yawRate=event.values[0];break;
        default:pitchRate=event.values[0];yawRate=event.values[1];
        }
        // Counts per degree are calibrated independently of render FPS.
        input.relativeLook(cameraCounts(gyroDelta(yawRate,dt)*gyroSensitivity),cameraCounts(gyroDelta(pitchRate,dt)*gyroSensitivity));
    }
    // UT3 on this device: 24.9975 units/count; BioShock: 62.49375. Keep the same angular response.
    static float cameraCounts(float value) { return value*4; }
    static float gyroDelta(float rate,double dt) {
        if(!Float.isFinite(rate)||dt<=0||dt>.1)return 0;
        float degrees=(float)(rate*180/Math.PI*dt),dead=(float)(.4*dt);
        return Math.copySign(Math.min(25,Math.max(0,Math.abs(degrees)-dead)),degrees);
    }

    // ---------------------------------------------------------- accessibility
    private static final int NODE_PIE=100,NODE_PIE_CENTER=120,NODE_TOOL=200;
    private String nodeLabel(int id) {
        if(id==NODE_TOOL+TOOL_RESET)return text("Reset layout, tap twice","Сбросить раскладку, нажмите дважды");
        if(id>=NODE_TOOL)return toolLabel(id-NODE_TOOL);
        if(id==NODE_PIE_CENTER)return text("Close","Закрыть");
        if(id>=NODE_PIE)return pieLabel(pieItems[id-NODE_PIE],true);
        return accessibilityLabel(id);
    }
    private boolean nodeValid(int id) {
        if(pieOpen)return id==NODE_PIE_CENTER||(id>=NODE_PIE&&id<NODE_PIE+pieItems.length);
        if(editing&&id>=NODE_TOOL&&id<NODE_TOOL+tools.length)return tools[id-NODE_TOOL]!=null;
        return id>=0&&id<TouchLayout.COUNT&&shown[id];
    }
    private Rect nodeBounds(int id) {
        float x,y,r;
        if(id>=NODE_TOOL){float[] t=tools[id-NODE_TOOL];return new Rect((int)t[0],(int)t[1],(int)t[2],(int)t[3]);}
        if(id==NODE_PIE_CENTER){x=pieX;y=pieY;r=pieR*.36f;}
        else if(id>=NODE_PIE) {
            double a=TouchLayout.sectorAngle(id-NODE_PIE,pieItems.length);
            x=pieX+(float)Math.sin(a)*pieRing();y=pieY-(float)Math.cos(a)*pieRing();r=24*dp;
        } else {x=controlX[id];y=controlY[id];r=controlR[id];}
        return new Rect((int)(x-r),(int)(y-r),(int)(x+r),(int)(y+r));
    }
    private void accessibilityClick(int id) {
        if(id>=NODE_TOOL)tool(id-NODE_TOOL);
        else if(id==NODE_PIE_CENTER)closePie();
        else if(id>=NODE_PIE){int item=pieItems[id-NODE_PIE];closePie();pieSelect(item);}
        else if(editing){editControl=id;openButtonOptions();}
        else {
            int a=action(id);
            if(a==MORE||a==SEATS)openPie(-1,controlX[id],controlY[id],a==MORE?PIE_ACTIONS:PIE_ABILITIES,id);
            else if(assigned(id)&&AssignableActions.pulse(a))pulseAction(a);
            else if(id==TouchLayout.TK_SHIELD)input.toggle(TouchInput.TK_SHIELD);
            else if(a==WEAPON)input.pulse(TouchInput.RELOAD);
            else if(a==TouchInput.SCORES)input.toggle(TouchInput.SCORES);
            else if(a<0||a==TouchInput.PAUSE)activate(id);
            else if(a>0)input.pulse(a);
            if(pieOpen)pieSticky=true;
        }
        invalidate();
    }
    private int nodeAt(float x,float y) {
        if(pieOpen) {
            int hit=TouchLayout.pieHit(x,y,pieX,pieY,pieR*.36f,pieR,pieItems.length);
            return hit==TouchLayout.CENTER?NODE_PIE_CENTER:hit>=0?NODE_PIE+hit:-1;
        }
        if(editing){int tool=toolHit(x,y);if(tool>=0)return NODE_TOOL+tool;}
        return hit(x,y);
    }
    private void accessibilityEvent(int id,int type) {
        if(id<0||getParent()==null||!nodeValid(id))return;
        AccessibilityEvent event=AccessibilityEvent.obtain(type);
        event.setSource(this,id);event.setPackageName(getContext().getPackageName());
        event.setContentDescription(nodeLabel(id));getParent().requestSendAccessibilityEvent(this,event);
    }
    @Override public boolean dispatchHoverEvent(MotionEvent event) {
        AccessibilityManager manager=(AccessibilityManager)getContext().getSystemService(Context.ACCESSIBILITY_SERVICE);
        if(manager!=null&&manager.isTouchExplorationEnabled()) {
            int next=event.getActionMasked()==MotionEvent.ACTION_HOVER_EXIT?-1:nodeAt(event.getX(),event.getY());
            if(next!=hovered) {
                accessibilityEvent(hovered,AccessibilityEvent.TYPE_VIEW_HOVER_EXIT);hovered=next;
                accessibilityEvent(hovered,AccessibilityEvent.TYPE_VIEW_HOVER_ENTER);
            }
            return next>=0;
        }
        return super.dispatchHoverEvent(event);
    }
    private final AccessibilityNodeProvider accessibility=new AccessibilityNodeProvider() {
        @Override public AccessibilityNodeInfo createAccessibilityNodeInfo(int id) {
            prepareClassicLayout();
            if(id==View.NO_ID) {
                AccessibilityNodeInfo info=AccessibilityNodeInfo.obtain(GameControls.this);onInitializeAccessibilityNodeInfo(info);
                if(pieOpen) {
                    for(int i=0;i<pieItems.length;++i)info.addChild(GameControls.this,NODE_PIE+i);
                    info.addChild(GameControls.this,NODE_PIE_CENTER);
                } else {
                    for(int i=0;i<TouchLayout.COUNT;++i)if(shown[i])info.addChild(GameControls.this,i);
                    if(editing)for(int i=0;i<tools.length;++i)if(tools[i]!=null)info.addChild(GameControls.this,NODE_TOOL+i);
                }
                return info;
            }
            if(!nodeValid(id))return null;
            AccessibilityNodeInfo info=AccessibilityNodeInfo.obtain();info.setSource(GameControls.this,id);info.setParent(GameControls.this);
            info.setPackageName(getContext().getPackageName());info.setClassName("android.widget.Button");
            String name=nodeLabel(id);
            info.setText(name);info.setContentDescription(name);info.setEnabled(true);info.setFocusable(true);
            info.setAccessibilityFocused(accessibilityFocus==id);
            info.setClickable(true);info.setVisibleToUser(isShown());
            Rect bounds=nodeBounds(id);info.setBoundsInParent(bounds);
            int[] location=new int[2];getLocationOnScreen(location);bounds.offset(location[0],location[1]);info.setBoundsInScreen(bounds);
            info.addAction(AccessibilityNodeInfo.ACTION_CLICK);info.addAction(AccessibilityNodeInfo.ACTION_ACCESSIBILITY_FOCUS);
            info.addAction(AccessibilityNodeInfo.ACTION_CLEAR_ACCESSIBILITY_FOCUS);return info;
        }
        @Override public boolean performAction(int id,int action,Bundle args) {
            if(!nodeValid(id))return false;
            if(action==AccessibilityNodeInfo.ACTION_CLICK) { accessibilityClick(id);return true; }
            if(action==AccessibilityNodeInfo.ACTION_ACCESSIBILITY_FOCUS||action==AccessibilityNodeInfo.ACTION_CLEAR_ACCESSIBILITY_FOCUS) {
                accessibilityFocus=action==AccessibilityNodeInfo.ACTION_ACCESSIBILITY_FOCUS?id:-1;
                accessibilityEvent(id,action==AccessibilityNodeInfo.ACTION_ACCESSIBILITY_FOCUS?
                    AccessibilityEvent.TYPE_VIEW_ACCESSIBILITY_FOCUSED:AccessibilityEvent.TYPE_VIEW_ACCESSIBILITY_FOCUS_CLEARED);
                return true;
            }
            return false;
        }
    };
    @Override public AccessibilityNodeProvider getAccessibilityNodeProvider() { return accessibility; }
    @Override public boolean performClick() { super.performClick();return true; }
}
