package org.bioshock2.port;

import java.util.ArrayDeque;

/**
 * One original-UI pointer. A finger moving over a menu only points at it, as a
 * mouse would: the original highlight follows, and in lists the row under the
 * finger is selected without being activated. A tap clicks, or changes the
 * option row under it. A sideways drag that starts on a slider adjusts it.
 */
final class UiTouchInput {
    /** Native probe flags: a tap clicks, list rows follow the finger, a drag adjusts, a tap changes the option. */
    static final int TAP = 1, ROWS = 2, DRAG = 4, OPTION = 8, FREE_DRAG = 16, DROP = 32;
    /**
     * List requests beside -8..8 rows: from 64 until the gesture retires the
     * game highlights the row under the moving cursor (held beyond the list,
     * it steps); 65 taps the option row under the cursor or commits a native
     * DROP target. DROP carries row/option permission bits but suppresses
     * their ordinary hover and option-tap behavior.
     */
    static final int HOVER = 64, OPTION_TAP = 65;
    // BS2 probe extensions. Direction keys are the original A/D/W/S bindings;
    // PauseUIActive deliberately leaves the arrow keys unbound.
    static final int MENU_KEYS = 64, MENU_WHEEL = 128, MENU_HORIZONTAL = 256, MENU_VERTICAL = 512;
    static final int MENU_SAVE_DELETE = 1024, SLIDER = 2048, SAVE_DELETE = 66;
    /** BS2 ComboLock (console movie): taps and swipe steps click the dial arrows, one DOWN/UP pair per click. */
    static final int COMBO_LOCK = 4096;
    /** BS2 maps_*.swf: a finger held over the map drags it (the movie's own pan); two fingers zoom once per contact. */
    static final int MAP_DRAG = 8192;
    /** Maps: growth/shrink of the two-finger span that is one zoom step. */
    static final float MAP_SPREAD = 1.3f, MAP_PINCH = 0.77f;
    /** The movie pans while it sees the button held: the zoom click's jump waits this long after the drag's UP. */
    static final long MAP_SETTLE_MS = 120;
    /** Clicks that may wait for their pair; swipe steps beyond it are dropped. */
    private static final int COMBO_QUEUE = 10;
    static final int WHEEL_UP = 256, WHEEL_DOWN = 257;
    interface Sink {
        boolean begin(float x,float y);
        int control(); // 0 awaiting original hover, positive probe flags, negative retired.
        boolean pointer(float x,float y);
        boolean button(boolean down);
        boolean scroll(int request); // rows or a list request; 0 retires the gesture.
        default boolean menuStep(int key,int count) { return false; }
        default int menuPage() { return 0; } // pausePC root frame; 0 = unknown/other movie.
        default long nowMillis() { return System.nanoTime()/1000000; }
        default void menuLog(String message) { }
        /** COMBO_LOCK: the dial row (0..3) under a view point, else -1; out[0] = -1 left arrow, 0 digit, 1 right arrow. */
        default int comboHit(float x,float y,int[] out) { return -1; }
        /** COMBO_LOCK: the view point of a dial arrow centre (+1 right, -1 left), or null. */
        default float[] comboArrow(int row,int dir) { return null; }
        /** MAP_DRAG: 1 inside the map's drag hit button, 2 inside its zoom button, else 0. */
        default int mapHit(float x,float y) { return 0; }
        /** MAP_DRAG: the view point of the zoom button's centre, or null without a live movie fit. */
        default float[] mapZoomPoint() { return null; }
        void reset();
    }
    private final Sink sink;
    private static final int MAX_PENDING=16;
    private static final class Gesture {
        final float startX,startY;
        float x,y,crossX,crossY;
        boolean ended,moved,dragChecked,dragging,pressed;
        boolean menuMoved,menuAnchored;
        boolean longMoved,longPressed;
        long started,endedAt;
        int menuAxis,menuSteps,menuPage;
        float menuTravel;
        char menuDirection;
        String menuKeys="";
        // ComboLock: comboRow <0 until comboTested says the contact is no dial gesture.
        boolean comboTested,comboDown,comboAxisFixed,comboTap;
        int comboRow=-1,comboSide,comboAxis,comboSteps,comboCount;
        float comboTravel;
        final int[] comboDirs=new int[COMBO_QUEUE];
        // Maps: mapZone 1 drag rect, 2 zoom button (tested once); mapDragging = the movie's button is
        // held; mapSpent = a pinch consumed the contact; mapClick 1 DOWN next, 2 UP next, 3 retire.
        boolean mapTested,mapDragging,mapSpent,mapPinched,mapToggled;
        int mapZone,mapClick;
        float mapZoomX,mapZoomY;
        long mapReleasedAt; // the UP of a drag or tap a pinch interrupted, 0 none
        Gesture(float x,float y){startX=this.x=x;startY=this.y=y;}
    }
    private final ArrayDeque<Gesture> pending=new ArrayDeque<>();
    private Gesture current,contact;
    private boolean classified;
    private int flags;
    private float slop=8;
    private float menuSlop=16,menuStep=48;
    /** Maps open zoomed (FinishedAddingRegions calls ZoomAndRotate); the movie's zoom button only toggles. */
    private boolean mapZoomed=true;

    UiTouchInput(Sink sink) { this.sink=sink; }
    void configure(float slop,float row) {
        if(Float.isFinite(slop)&&slop>0)this.slop=slop;
    }
    void configureMenu(float slop,float step) {
        if(Float.isFinite(slop)&&slop>0)menuSlop=slop;
        if(Float.isFinite(step)&&step>0)menuStep=step;
    }
    boolean active() { return current!=null; }
    boolean waiting() { return active()&&!classified; }
    /** True while a gesture still needs another native or UI step. */
    boolean polling() { return active(); }
    boolean begin(float x,float y) {
        if(contact!=null||pending.size()>=MAX_PENDING||!Float.isFinite(x)||!Float.isFinite(y))return false;
        Gesture next=new Gesture(x,y);
        next.started=sink.nowMillis();
        if(current!=null) {
            // Android already released the earlier finger; its native hover
            // acknowledgement may still be pending on a slow Flash frame.
            pending.addLast(next);contact=next;return true;
        }
        if(!sink.begin(x,y))return false;
        current=contact=next;classified=false;flags=0;
        poll();return active();
    }
    void move(float x,float y) {
        if(contact==null||!Float.isFinite(x)||!Float.isFinite(y))return;
        point(contact,x,y);
        advance();
    }
    void end(float x,float y) {
        if(contact==null)return;
        if(Float.isFinite(x)&&Float.isFinite(y))point(contact,x,y);
        contact.endedAt=sink.nowMillis();contact.ended=true;contact=null;advance();
    }
    private void point(Gesture gesture,float x,float y) {
        gesture.x=x;gesture.y=y;
        if(Math.hypot(x-gesture.startX,y-gesture.startY)>=menuSlop*.75f)gesture.longMoved=true;
        if(!gesture.moved&&Math.hypot(x-gesture.startX,y-gesture.startY)>slop) {
            gesture.moved=true;gesture.crossX=x;gesture.crossY=y;
        }
        if(!gesture.menuMoved&&Math.hypot(x-gesture.startX,y-gesture.startY)>menuSlop) {
            gesture.menuMoved=true;
            float dx=x-gesture.startX,dy=y-gesture.startY;
            gesture.menuAxis=Math.abs(dx)>Math.abs(dy)?1:2;
            gesture.menuDirection=gesture.menuAxis==1?(dx<0?'l':'r'):(dy<0?'u':'d');
        }
    }
    void poll() {
        if(!active())return;
        if(!classified) {
            int kind=sink.control();
            if(kind<0){cancel();return;}
            if(kind==0)return;
            flags=kind;classified=true;
            // Another tab of the Maps screen keeps the input context; its map comes back zoomed.
            if((flags&MAP_DRAG)==0)mapZoomed=true;
            current.menuPage=sink.menuPage();
            // Rows follow the finger from now on, in the game's own Tick.
            if((flags&ROWS)!=0&&(flags&DROP)==0&&!sink.scroll(HOVER)){cancel();return;}
        }
        advance();
    }
    private void advance() {
        if(!classified||!active())return;
        // Native timeline/epoch validation may have canceled a classified
        // contact since the previous callback. It must not issue a fresh DOWN.
        if(sink.control()<=0){cancel();return;}
        Gesture gesture=current;
        if((flags&MENU_SAVE_DELETE)!=0&&!gesture.longMoved&&!gesture.longPressed&&
            (gesture.ended?gesture.endedAt:sink.nowMillis())-gesture.started>=500) {
            // Native revalidates the same row, its rollover selection and all
            // modal guards. No mouse button is sent for this contact.
            if(!sink.scroll(SAVE_DELETE)){cancel();return;}
            gesture.longPressed=true;
        }
        if(gesture.longPressed) {
            if(gesture.ended) {
                if(!sink.scroll(0)){cancel();return;}
                retire();
            }
            return;
        }
        if((flags&COMBO_LOCK)!=0&&!advanceCombo(gesture))return;
        if((flags&MAP_DRAG)!=0) {
            if(!advanceMap(gesture))return;
            if(!active())return;
        }
        // Options pages work as in BioShock 1: the pointer follows the finger, a slider is dragged, a swipe changes no value.
        // Key steps made one swipe change a row by several values, and went on after the finger was up.
        boolean options=optionsPage(gesture.menuPage);
        if((flags&MENU_KEYS)!=0&&!options) {
            if(!advanceMenu(gesture))return;
            if(!active())return;
            // Only a swipe that actually emitted steps consumes the contact.
            if(gesture.menuMoved&&gesture.menuSteps>0){retire();return;}
            gesture.moved=false; // BS2 menu taps use the DOWN point.
        }
        if(gesture.moved&&!gesture.dragChecked) {
            gesture.dragChecked=true;
            float dx=gesture.crossX-gesture.startX,dy=gesture.crossY-gesture.startY;
            // Maps, pipe tiles and gene-bank slots also drag vertically.
            if((flags&DRAG)!=0&&((flags&FREE_DRAG)!=0||Math.abs(dx)>Math.abs(dy))) {
                if(!sink.pointer(gesture.startX,gesture.startY)||!sink.button(true)){cancel();return;}
                gesture.dragging=true;
            }
        }
        // A vertical wobble on a native slider never became a drag or a
        // menu step; release it as a tap rather than silently dropping it.
        if(!options && (flags&SLIDER)!=0 && gesture.ended && !gesture.dragging)gesture.moved=false;
        boolean anchorTap=options?!gesture.moved:(flags&MENU_KEYS)!=0 || ((flags&SLIDER)!=0&&!gesture.dragging);
        float pointerX=anchorTap?gesture.startX:gesture.x;
        float pointerY=anchorTap?gesture.startY:gesture.y;
        if(!sink.pointer(pointerX,pointerY)){cancel();return;}
        if(gesture.moved&&(flags&DROP)!=0) {
            // Native only offers DROP on the new-plasmid icon. No source
            // press: on release it validates and selects the destination slot.
            if(!gesture.ended)return;
            if(!sink.scroll(OPTION_TAP)){cancel();return;}
        } else if(!gesture.moved&&(flags&TAP)!=0&&((flags&OPTION)==0||(flags&DROP)!=0)) {
            if(!gesture.ended)return;
            if(!gesture.pressed) {
                if(!sink.button(true)){cancel();return;}
                gesture.pressed=true;
                return;
            }
            if(!sink.button(false)){cancel();return;}
        } else if(!gesture.ended)return;
        if(!gesture.ended)return;
        if(gesture.dragging) {
            if(!sink.button(false)){cancel();return;}
        } else if(!gesture.moved&&(flags&OPTION)!=0&&(flags&DROP)==0) {
            if(!sink.scroll(OPTION_TAP)){cancel();return;}
        }
        if(!sink.scroll(0)){cancel();return;}
        // Native queued taps may still await UI acknowledgement after Android UP.
        retire();
    }
    private void retire() {
        current=pending.pollFirst();classified=false;flags=0;
        if(current!=null&&!sink.begin(current.startX,current.startY))cancel();
    }
    /** Frames of the pause movie: 6-10 the game's options, 25 the port's settings. */
    private static boolean optionsPage(int page) { return page>=6&&page<=10||page==25; }
    private boolean advanceMenu(Gesture gesture) {
        // Keep hover on the original row: moving across adjacent rows while
        // adjusting an option must not transfer focus to another slider.
        if(!gesture.menuAnchored) {
            if(!sink.pointer(gesture.startX,gesture.startY)){cancel();return false;}
            gesture.menuAnchored=true;
        }
        if(!gesture.menuMoved)return true;
        float travel=gesture.menuAxis==1?gesture.x-gesture.startX:gesture.y-gesture.startY;
        int steps=(int)((travel-gesture.menuTravel)/menuStep);
        boolean enabled=(flags&(gesture.menuAxis==1?MENU_HORIZONTAL:MENU_VERTICAL))!=0;
        if(steps!=0&&enabled) {
            int key;
            if(gesture.menuAxis==1)key=steps<0?'A':'D';
            else if((flags&MENU_WHEEL)!=0)
                key=steps<0?WHEEL_DOWN:WHEEL_UP;
            else key=steps<0?'S':'W';
            if(!sink.menuStep(key,Math.abs(steps))){cancel();return false;}
            gesture.menuTravel+=steps*menuStep;gesture.menuSteps+=Math.abs(steps);
            String name=key==WHEEL_UP?"MouseWheelUp":key==WHEEL_DOWN?"MouseWheelDown":Character.toString((char)key);
            if(!gesture.menuKeys.contains(name))gesture.menuKeys+=(gesture.menuKeys.isEmpty()?"":"/")+name;
        }
        if(!gesture.ended)return false;
        sink.menuLog("[touch-menu] swipe page="+gesture.menuPage+" flags="+flags+
                " dir="+gesture.menuDirection+" steps="+gesture.menuSteps+
                " key="+(gesture.menuKeys.isEmpty()?"none":gesture.menuKeys));
        if(gesture.menuSteps>0) {
            if(!sink.scroll(0)){cancel();return false;}
        }
        return true;
    }
    /**
     * ComboLock. A contact that starts on a dial row never reaches the ordinary tap
     * path: its release is a tap (left arrow -1, right arrow +1, the digit +1 then -1
     * so the row is only selected) or a swipe, whose every step of travel is one
     * click, emitted while the finger moves. One DOWN/UP pair per click; the queue
     * drains after the finger lifts. Returns false when the contact is a dial gesture.
     */
    private boolean advanceCombo(Gesture g) {
        if(!g.comboTested) {
            g.comboTested=true;
            int[] side={0};
            g.comboRow=sink.comboHit(g.startX,g.startY,side);
            g.comboSide=side[0];
            if(g.comboRow<0)return true; // Cancel, Accept, the header: the ordinary tap path
        }
        if(g.comboRow<0)return true;
        if(g.comboDown) { // the UP of the click in flight, on the next poll
            if(!sink.button(false)){cancel();return false;}
            g.comboDown=false;
            return false;
        }
        comboSteps(g);
        if(g.ended&&g.comboSteps==0&&!g.comboTap) { // a tap clicks by where it went down
            g.comboTap=true;
            float dx=g.x-g.startX,dy=g.y-g.startY;
            if(g.menuMoved) // a swipe shorter than one step still turns the dial once
                g.comboDirs[g.comboCount++]=Math.abs(dx)>=Math.abs(dy)?(dx>0?1:-1):(dy>0?-1:1);
            else {
                if(g.comboSide>=0)g.comboDirs[g.comboCount++]=1; // right arrow +1; the digit: +1 then -1 selects only
                if(g.comboSide<=0)g.comboDirs[g.comboCount++]=-1; // left arrow -1; the digit: its -1
            }
        }
        if(g.comboCount>0) {
            int dir=g.comboDirs[0];
            float[] arrow=sink.comboArrow(g.comboRow,dir);
            System.arraycopy(g.comboDirs,1,g.comboDirs,0,--g.comboCount);
            if(arrow==null||!sink.pointer(arrow[0],arrow[1])||!sink.button(true)){cancel();return false;}
            g.comboDown=true;
            return false;
        }
        if(!g.ended)return true; // the ordinary path only hovers the finger
        if(!sink.scroll(0)){cancel();return false;}
        retire();
        return false;
    }
    /** A new input context (the map opened again): the movie starts zoomed. */
    void contextChanged() { mapZoomed=true; }
    /** True while the current contact is a MAP_DRAG one, once the probe has answered. */
    boolean mapDrag() { return current!=null&&classified&&(flags&MAP_DRAG)!=0; }
    /**
     * Two fingers spread (zoomIn) or close on the map: one zoom click per contact, on the movie's
     * own zoom button, after the UP of a drag or tap in flight. The movie only toggles, so the click
     * is sent only when the port believes the map is at the other level. False: no MAP_DRAG contact.
     */
    boolean mapPinch(boolean zoomIn,float mx,float my) {
        if(!mapDrag())return false;
        Gesture g=current;
        if(g.mapPinched||g.mapSpent)return true;
        g.mapPinched=true;g.mapSpent=true; // a pinched contact never ends as a tap
        sink.menuLog("[touch-menu] map pinch="+(zoomIn?"in":"out")+" at=<"+Math.round(mx)+","+Math.round(my)+">");
        if(zoomIn==mapZoomed)return true;
        float[] point=sink.mapZoomPoint();
        if(point==null) { sink.menuLog("[touch-menu] map zoom point: no live movie fit");return true; }
        g.mapZoomX=point[0];g.mapZoomY=point[1];g.mapClick=1;
        advance();
        return true;
    }
    /**
     * Maps. A contact outside the map's drag hit button keeps the ordinary path. Inside, a tap is
     * the ordinary tap and a move beyond the menu slop holds the movie's button down at the finger:
     * its own onEnterFrame pans the map, so the pointer only follows the finger until the lift.
     * Returns false when the contact needs no more of the ordinary path.
     */
    private boolean advanceMap(Gesture g) {
        if(!g.mapTested) {
            g.mapTested=true;
            g.mapZone=sink.mapHit(g.startX,g.startY);
        }
        if(g.mapZone==2&&g.pressed&&!g.mapToggled) { g.mapToggled=true;mapZoomed=!mapZoomed; }
        if(g.mapSpent) {
            if(g.mapDragging||g.pressed) {
                // The UP of a drag or tap in flight leaves before anything else.
                if(!sink.button(false)){cancel();return false;}
                if(g.mapDragging)sink.menuLog("[touch-menu] map drag=cancel at=<"+Math.round(g.x)+","+Math.round(g.y)+">");
                g.mapDragging=g.pressed=false;g.mapReleasedAt=sink.nowMillis();return false;
            }
            if(g.mapClick==1) {
                if(g.mapReleasedAt!=0&&sink.nowMillis()-g.mapReleasedAt<MAP_SETTLE_MS)return false;
                if(!sink.pointer(g.mapZoomX,g.mapZoomY)||!sink.button(true)){cancel();return false;}
                g.mapClick=2;return false;
            }
            if(g.mapClick==2) {
                if(!sink.button(false)){cancel();return false;}
                mapZoomed=!mapZoomed;g.mapClick=3;return false;
            }
            // Retiring under a finger that is still down would leave contact set: end() is never
            // called for a retired gesture, and every later begin() is refused.
            if(!g.ended)return false;
            if(!sink.scroll(0)){cancel();return false;}
            retire();return false;
        }
        if(g.mapZone!=1)return true;
        if(g.mapDragging) {
            if(!g.ended) { if(!sink.pointer(g.x,g.y)){cancel();return false;}return false; }
            if(!sink.pointer(g.x,g.y)||!sink.button(false)){cancel();return false;}
            g.mapDragging=false;
            sink.menuLog("[touch-menu] map drag=end at=<"+Math.round(g.x)+","+Math.round(g.y)+">");
            if(!sink.scroll(0)){cancel();return false;}
            retire();return false;
        }
        if(!g.menuMoved)return true; // hover, or a tap: the ordinary path
        if(g.ended)return true; // lifted before any poll saw the slop: a tap
        if(!sink.pointer(g.x,g.y)||!sink.button(true)){cancel();return false;}
        g.mapDragging=true;
        sink.menuLog("[touch-menu] map drag=begin at=<"+Math.round(g.x)+","+Math.round(g.y)+">");
        return false;
    }
    /** Clicks for the swipe steps travelled since the last call; the axis is fixed at the first step. */
    private void comboSteps(Gesture g) {
        float dx=g.x-g.startX,dy=g.y-g.startY;
        if(!g.comboAxisFixed) {
            if(Math.abs(dx)<menuStep&&Math.abs(dy)<menuStep)return;
            g.comboAxis=Math.abs(dx)>=Math.abs(dy)?1:2;
            g.comboAxisFixed=true;
        }
        int steps=(int)(((g.comboAxis==1?dx:dy)-g.comboTravel)/menuStep);
        if(steps==0)return;
        g.comboTravel+=steps*menuStep;
        g.comboSteps+=Math.abs(steps);
        // Finger up or right = the right arrow (+1); down or left = the left arrow (-1).
        int dir=g.comboAxis==1?(steps>0?1:-1):(steps>0?-1:1);
        for(int i=Math.abs(steps);i>0;i--)if(g.comboCount<COMBO_QUEUE)g.comboDirs[g.comboCount++]=dir;
    }
    void cancel() {
        if(active())sink.reset();
        current=contact=null;pending.clear();classified=false;flags=0;
        mapZoomed=true;
    }
}
