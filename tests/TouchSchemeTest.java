package org.bioshock2.port;

import java.awt.*;
import java.awt.image.BufferedImage;
import java.util.ArrayList;
import java.util.List;
import java.nio.file.Files;
import java.nio.file.Paths;

/** Host check of the button schemes: nothing overlaps on usual phone sizes, gestures give what the settings promise. Draws a sheet with an argument. */
public class TouchSchemeTest {
    static int failures,checks;
    static void check(boolean ok, String what) { ++checks;if (!ok) { ++failures; System.out.println("FAIL " + what); } }
    static final int[] ALWAYS = {TouchLayout.FIRE, TouchLayout.ALT, TouchLayout.JUMP, TouchLayout.DUCK, TouchLayout.USE, TouchLayout.WEAPON,
        TouchLayout.SWITCH, TouchLayout.ALT2, TouchLayout.MELEE, TouchLayout.AIM, TouchLayout.HACK, TouchLayout.MORE, TouchLayout.BOARD, TouchLayout.EVE, TouchLayout.DIARY, TouchLayout.TK_SHIELD};
    static java.util.Map<Integer, float[]> layout(float w, float h, float dp, int preset, int buttons, boolean two, StringBuilder moved) {
        return layout(w,h,dp,preset,buttons,two,1,moved);
    }
    static java.util.Map<Integer, float[]> layout(float w, float h, float dp, int preset, int buttons, boolean two, float wantedScale, StringBuilder moved) {
        TouchLayout.preset = preset;
        TouchLayout.hudOffset = .05f; TouchLayout.hudLeftMin = TouchLayout.leftMin(w, h, dp);
        float scale = TouchLayout.fitScale(wantedScale, h / dp);
        List<float[]> occupied = new ArrayList<>(), reserved = new ArrayList<>();
        TouchLayout.reserveHud(0, 0, w, h, reserved);
        java.util.Map<Integer, float[]> out = new java.util.LinkedHashMap<>();
        float[] pause = TouchLayout.pauseCorner(dp); occupied.add(pause); out.put(TouchLayout.PAUSE, pause);
        List<float[]> squares = new ArrayList<>();
        for (int c : TouchLayout.CLUSTER) {
            if (!TouchLayout.defaultOnScreen(c, buttons, two) || !TouchLayout.clustered(c)) continue;
            float s = TouchLayout.size(c, dp, scale); float[] at = TouchLayout.anchor(c, 0, 0, w, h, dp, scale, false);
            squares.add(new float[]{at[0] - s / 2, at[1] - s / 2, at[0] + s / 2, at[1] + s / 2});
        }
        float[] shift = TouchLayout.clusterShift(squares, 0, 0, w, h, reserved, 4 * dp, 4 * dp, false);
        if (shift == null) shift = new float[2];
        for (int c : TouchLayout.ORDER) {
            boolean used = false; for (int a : ALWAYS) used |= a == c;
            if (!used || !TouchLayout.defaultOnScreen(c, buttons, two)) continue;
            float s = TouchLayout.size(c, dp, scale); float[] at = TouchLayout.anchor(c, 0, 0, w, h, dp, scale, false);
            if (c == TouchLayout.EVE) { float[] g = TouchLayout.vitals(w, h); at = new float[]{g[0] + s / 2, g[3] + s / 2 + 4 * dp}; }
            else if (TouchLayout.clustered(c)) { at[0] += shift[0]; at[1] += shift[1]; }
            float[] r = TouchLayout.place(at[0], at[1], s, 0, 0, w, h, 4 * dp, 4 * dp, occupied, reserved);
            if (r == null) { moved.append(" none:" + TouchLayout.NAMES[c]); continue; }
            double far = Math.hypot((r[0] + r[2]) / 2 - at[0], (r[1] + r[3]) / 2 - at[1]) / dp;
            if (far > 1) moved.append(" " + TouchLayout.NAMES[c] + "+" + Math.round(far));
            occupied.add(r); out.put(c, r);
        }
        return out;
    }
    static final class UiSink implements UiTouchInput.Sink {
        int flags,page,downs,ups,steps,scrolls;
        final List<float[]> points=new ArrayList<>();
        @Override public boolean begin(float x,float y) { return true; }
        @Override public int control() { return flags; }
        @Override public boolean pointer(float x,float y) { points.add(new float[]{x,y});return true; }
        @Override public boolean button(boolean down) { if(down)++downs;else ++ups;return true; }
        @Override public boolean scroll(int request) { ++scrolls;return true; }
        @Override public boolean menuStep(int key,int count) { steps+=count;return true; }
        @Override public int menuPage() { return page; }
        @Override public void reset() { }
    }
    static String text(String path) throws Exception { return new String(Files.readAllBytes(Paths.get(path)), java.nio.charset.StandardCharsets.UTF_8); }
    static int run(float... p) { // kind, then points; the hold comes when the point is NaN
        SwitchGesture g = new SwitchGesture(); int[] items = {4, 3}; int last = 0;
        g.down(1, (int)p[0], 500, 500);
        for (int i = 1; i + 1 < p.length; i += 2) { if (Float.isNaN(p[i])) g.hold(); else { g.move(500 + p[i], 500 + p[i + 1], 1, items); last = i; } }
        int r = g.up(last == 0 ? 500 : 500 + p[last], last == 0 ? 500 : 500 + p[last + 1], 1, items);
        return r == SwitchGesture.SELECT ? 100 + g.lastCategory() * 10 + g.selected() : r;
    }
    static void testUiTouchInput() {
        for(int page:new int[]{7,25}) {
            UiSink sink=new UiSink();sink.page=page;sink.flags=UiTouchInput.MENU_KEYS|UiTouchInput.MENU_HORIZONTAL|UiTouchInput.TAP;
            UiTouchInput ui=new UiTouchInput(sink);ui.begin(100,100);ui.move(220,100);ui.end(220,100);
            check(sink.steps==0&&sink.downs==0&&sink.ups==0,"options page "+page+" horizontal plain-row swipe");
        }
        UiSink slider=new UiSink();slider.page=25;slider.flags=UiTouchInput.TAP|UiTouchInput.DRAG|UiTouchInput.SLIDER;
        UiTouchInput drag=new UiTouchInput(slider);drag.begin(100,100);drag.move(160,101);drag.end(160,101);
        check(slider.downs==1&&slider.ups==1&&slider.points.size()>=3&&slider.points.get(0)[0]==100&&
            slider.points.get(slider.points.size()-1)[0]==160,"options slider down/move/up");
        UiSink tap=new UiSink();tap.page=25;tap.flags=UiTouchInput.TAP|UiTouchInput.MENU_KEYS;
        UiTouchInput click=new UiTouchInput(tap);click.begin(33,44);click.end(33,44);click.poll();
        check(tap.downs==1&&tap.points.size()>0&&tap.points.get(0)[0]==33&&tap.points.get(0)[1]==44,
            "options tap remains at the down point");
        UiSink root=new UiSink();root.page=0;root.flags=UiTouchInput.MENU_KEYS|UiTouchInput.MENU_HORIZONTAL|UiTouchInput.TAP;
        UiTouchInput menu=new UiTouchInput(root);menu.begin(100,100);menu.move(220,100);menu.end(220,100);
        check(root.steps==2&&root.downs==0,"root menu still steps horizontally");
    }
    static void testUseAndAmmo() throws Exception {
        // Which flags the game side really sends in which context: tests/test_bs2_touch_prompt.py.
        int valid=TouchVisibility.VALID,use=TouchVisibility.USE,hack=TouchVisibility.HACK;
        long until=TouchVisibility.keepUseUntil(valid|use,0,1000);
        check(until-1000==TouchVisibility.HIDE_DELAY_MS&&TouchVisibility.showUse(valid|use,false,false,until,1000),
            "Use visible for prompt with a 200 ms hide delay");
        check(TouchVisibility.showUse(valid|hack,false,false,until,1050),"Use visible for hack prompt");
        check(TouchVisibility.keepUseUntil(valid,until,1100)==until,"Use hide delay is not extended after prompt ends");
        check(TouchVisibility.showUse(valid,false,false,until,until-1)&&!TouchVisibility.showUse(valid,false,false,until,until),
            "Use hides at 200 ms timeout");
        check(TouchVisibility.showUse(0,false,false,0,5000),"unknown Use state stays visible");
        check(TouchVisibility.showUse(valid,false,true,0,5000)&&TouchVisibility.showUse(valid,true,false,0,5000),
            "held Use and layout editor stay visible");
        String def=text("gamedata/gog/SP/Builds/Binaries/DefUser.ini");
        int resurrection=def.indexOf("[InResurrectionStation]");
        check(resurrection>=0&&def.indexOf("F=Use",resurrection)>=0,"resurrection context binds F=Use");
        check(text("android/host/bioshock_touch_bs2.h").contains("\"InResurrectionStation\""),
            "resurrection is a live gameplay context with unknown-focus Use visibility");
        check(TouchInput.AMMO_DOWN==(1<<19),"AMMO_DOWN retains touch bit 19");
        String input=text("android/host/input.c");
        check(def.contains("Alt=TKShield")&&def.contains("StartTKShield | onRelease ReleaseTKShield")&&
            def.contains("R=HandleReload")&&def.contains("DaddySenseTriggerButtonPressed | onHold DaddySenseTriggerButtonHeld | onRelease DaddySenseTriggerButtonReleased")&&
            def.contains("B=HackHarvestAndExitScout")&&def.contains("M=ShowHelp"),"original shield, search, harvest and help aliases");
        check(TouchInput.RELOAD==(1<<23)&&TouchInput.HACK==(1<<25)&&TouchInput.TK_SHIELD==(1<<26)&&TouchInput.HELP==(1<<12)&&
            input.contains("'R',0xA2,'B',0xA4")&&input.contains("case 0xA4: return 0x38")&&input.contains("'Q','L','M'"),
            "R, B and M stay distinct from left Alt and right click");
        check(input.contains("0x75,0xDD,'T','Z'")&&input.contains("case 0xDD: return 0x1B"),
            "AMMO_DOWN maps to VK_OEM_6 and DIK_RBRACKET");
        check(input.contains("touch_key_locked(keys[bit], down)")&&input.contains("touch_keys[vk] = down != 0")&&
            input.contains("uint32_t dik = void_vk_to_dik(vk)")&&input.contains("uint32_t scan = (dik & 0x7Fu) << 16")&&
            input.contains("pend(down ? 0x0100u : 0x0101u, message_vk, lparam)")&&
            input.contains("void_input_keyboard_snapshot"),"ammo key reaches VK, DI scan, key message, and polled state");
        check(def.contains("RightBracket=AmmoSelectionUp"),"profile User.ini seed binds right bracket to ammo up");
        String controls=text("android/app/src/org/bioshock2/port/GameControls.java");
        check(controls.contains("if(item==TouchInput.AMMO_UP){activity().pulseExtraTouchKey(item,0xDB,cursorContext);return;}")&&
            input.contains("case 0xDB: return 0x1A"),"previous ammo type is VK_OEM_4, DIK_LBRACKET");
        // In every context of the game with a key for the ammo type, the two brackets are the two directions.
        int up=0,down=0,both=0;
        for(String part:def.replace("\r","").split("\n\\[")) {
            boolean next=part.contains("\nRightBracket=AmmoSelectionUp\n"),previous=part.contains("\nLeftBracket=AmmoSelectionDown\n");
            if(next)++up;if(previous)++down;if(next&&previous)++both;
        }
        check(both>0&&up==both&&down==both,"brackets bound in both directions: "+up+" "+down+" "+both);
    }
    static void testSlotRequests() {
        final int w=Loadout.WEAPONS,p=Loadout.PLASMIDS;
        SlotRequests slots=new SlotRequests();
        check(slots.current(w,2,1000)==2&&slots.pending(w)<0,"nothing asked: the reported slot");
        slots.swipe(w,3,1000);
        check(slots.current(w,2,1100)==3&&slots.current(p,1,1100)==1,"a weapon swipe leaves the plasmids alone");
        check(slots.take(w)==3&&slots.take(w)<0,"a slot is sent once");
        // The case of the review: swipe to A, B on the wheel, a plasmid swipe, a weapon swipe.
        check(slots.pick(w,5,2,1200),"the wheel sends its slot");
        slots.swipe(p,2,2600);slots.take(p);
        check(slots.current(w,2,2650)==5,"the next weapon swipe starts from the slot of the wheel");
        check(slots.current(w,4,2750)==4&&slots.current(p,1,2750)==2,"each category has its own deadline");
        slots=new SlotRequests();
        slots.swipe(w,3,0);slots.take(w);
        check(slots.pick(w,2,2,100),"back to the slot that is still reported while another one is on its way");
        check(!new SlotRequests().pick(w,2,2,100),"the slot in the hands is not asked for again");
        slots=new SlotRequests();
        slots.swipe(w,3,0);
        check(slots.pick(w,5,2,50)&&slots.pending(w)<0,"a direct choice replaces a swipe that was not sent yet");
        slots.reported(w,5,true);
        check(slots.current(w,1,200)==1,"arrived: from then on the game's report counts, also for its own changes");
        slots.swipe(w,3,300);slots.take(w);slots.reported(w,2,true);
        check(slots.current(w,2,400)==3,"a slot on the way there is not the end of it");
        slots.reported(w,2,false);
        check(slots.current(w,2,400)==2,"other slots: the old number means nothing");
        slots.swipe(w,3,500);slots.refused(w);
        check(slots.current(w,2,600)==2,"a refused request is forgotten");
    }
    static PortPreferences profile(java.io.File folder,String... values) throws Exception {
        for(java.io.File old:folder.listFiles())old.delete();
        PortPreferences p=new PortPreferences(folder);
        for(int i=0;i<values.length;i+=2)p.put(values[i],values[i+1]);
        p.save();
        return new PortPreferences(folder);
    }
    static void testMigration() throws Exception {
        java.io.File folder=Files.createTempDirectory("bs2-controls").toFile();
        String[] places={"touchXfire",".71","touchYfire",".62","touchSizefire","90","touchDisplayfire","1","touchXuse",".5","touchYuse",".4"};
        for(String version:new String[]{null,"2","3"}) {
            String name="controls version "+version+": ";
            java.util.function.Function<String[],String[]> with=more->{
                List<String> all=new ArrayList<>(java.util.Arrays.asList(places));
                if(version!=null)all.addAll(java.util.Arrays.asList("controlsVersion",version));
                all.addAll(java.util.Arrays.asList(more));
                return all.toArray(new String[0]);
            };
            String[][] cases={ // what stands in the profile, then whether the separate switch button was the player's own
                {"0"},{"0","touchSwitch","0"},{"0","touchSwitch","1"},
                {"0","touchSwitch","1","touchXswitch",".3","touchYswitch",".8"},{"1","touchSwitch","0","touchXswitch",".3","touchYswitch",".8"},
                {"1","touchXswitch",".3","touchYswitch",".8"},{"1","touchSizeswitch","80"},{"1","touchOpacityswitch","40"},
                {"0","touchXswitch","","touchYswitch","","touchSizeswitch","","touchDisplayswitch","","touchOpacityswitch",""},
                {"1","touchSwitch","1","touchDisplayswitch","1"},{"0","touchSwitch","0","touchDisplayswitch","0","touchXswitch",".3","touchYswitch",".8"},
                {"0","touchDisplayswitch","2"}};
            for(String[] c:cases) {
                String[] values=java.util.Arrays.copyOfRange(c,1,c.length);
                PortPreferences p=profile(folder,with.apply(values));
                check(ControlsMigration.run(p),name+"moves");
                boolean own=c[0].equals("1");
                check(p.getInt("touchSwitch",-1)==(own?1:0),name+"switch button "+java.util.Arrays.toString(values));
                // As GameControls.displayMode: the player's own choice, else the default of the setting.
                int display=p.getInt("touchDisplayswitch",-1);
                boolean shown=TouchLayout.validDisplay(display)?(display&TouchLayout.ON_SCREEN)!=0:TouchLayout.defaultOnScreen(TouchLayout.SWITCH,8,p.getInt("touchSwitch",0)==1);
                check(shown==own,name+"switch button on the screen "+java.util.Arrays.toString(values));
                for(int i=0;i<places.length;i+=2)check(places[i+1].equals(p.getString(places[i],null)),name+places[i]+" stays");
                for(int i=0;i<values.length;i+=2)if(!values[i].equals("touchSwitch"))check(values[i+1].equals(p.getString(values[i],null)),name+values[i]+" stays");
                p.save();
                PortPreferences again=new PortPreferences(folder);
                check(again.getInt("controlsVersion",0)==4&&!ControlsMigration.run(again),name+"moves once");
                again.put("touchSwitch","1");check(!ControlsMigration.run(again)&&again.getInt("touchSwitch",0)==1,name+"a later choice stays");
            }
            PortPreferences p=profile(folder,with.apply(new String[]{"touchFireLook","false","touchMore","true","touchDisplayMore","1"}));
            ControlsMigration.run(p);
            check("2".equals(p.getString("touchFireCamera",null))==(version==null),name+"Look with Fire only from version 1");
            check(p.getBoolean("touchMore",false)=="3".equals(version)&&p.getInt("touchDisplayMore",-1)==("3".equals(version)?1:-1),name+"More comes back only by the player's choice in version 3");
        }
        for(java.io.File old:folder.listFiles())old.delete();
        folder.delete();
    }
    public static void main(String[] args) throws Exception {
        final float N = Float.NaN;
        testUiTouchInput();
        testUseAndAmmo();
        testSlotRequests();
        testMigration();
        check(run(2) == SwitchGesture.TAP, "switch tap");
        check(run(2, 60, 5) == SwitchGesture.NEXT_WEAPON, "swipe right");
        check(run(2, -60, 5) == SwitchGesture.PREVIOUS_WEAPON, "swipe left");
        check(run(2, 5, -60) == SwitchGesture.NEXT_PLASMID, "swipe up");
        check(run(2, 5, 60) == SwitchGesture.PREVIOUS_PLASMID, "swipe down");
        check(run(2, N, N) == SwitchGesture.NONE, "hold only");
        check(run(2, N, N, 0, -40, 0, -140) == 100, "hold, up, up again = weapon 0");
        check(run(2, N, N, 0, 40, 60, 80) == 111, "hold, down, right down = plasmid 1");
        check(run(2, 20, 0, N, N, 60, 0) == SwitchGesture.NEXT_WEAPON, "a slow swipe stays a swipe");
        check(run(0) == SwitchGesture.TAP && run(1) == SwitchGesture.TAP, "tap on reload and plasmid buttons");
        check(run(0, N, N, 0, -40, 0, -140) == 100 && run(0, N, N, 0, 40, 60, 80) == 111 && run(1, N, N, 60, 0) == 111, "wheels of the held reload and plasmid buttons");
        check(run(0, 40, 0, 0, 0) == SwitchGesture.NONE, "a swipe that comes back is no reload");
        SwitchGesture swipe=new SwitchGesture();swipe.down(1,SwitchGesture.WEAPON,500,500);
        swipe.move(572,500,1,new int[]{4,3});int one=swipe.takeSwipeDelta();
        check(one==1&&swipe.swipeCategory()==Loadout.WEAPONS,"reload swipe advances one weapon");
        swipe.cancel();swipe.down(1,SwitchGesture.WEAPON,500,500);
        swipe.move(716,500,1,new int[]{4,3});int three=swipe.takeSwipeDelta();
        check(three==4,"long reload swipe passes four items");
        swipe.up(716,500,1,new int[]{4,3});check(swipe.takeSwipeDelta()==0,"finger up does not add another step");
        swipe.cancel();swipe.down(1,SwitchGesture.WEAPON,500,500);
        swipe.move(716,500,1,new int[]{4,3});int forward=swipe.takeSwipeDelta();
        swipe.move(500,500,1,new int[]{4,3});int backward=swipe.takeSwipeDelta();
        check(forward==4&&backward==-4,"reload swipe steps back across the loadout");
        swipe.cancel();swipe.down(1,SwitchGesture.WEAPON,500,500);
        swipe.move(512,504,1,new int[]{4,3});
        check(swipe.takeSwipeDelta()==0&&swipe.up(512,504,1,new int[]{4,3})==SwitchGesture.TAP,
            "small reload wobble does not switch and still counts as a tap");
        swipe.cancel();swipe.down(1,SwitchGesture.PLASMID,500,500);
        swipe.move(500,428,1,new int[]{4,3});
        check(swipe.takeSwipeDelta()==1&&swipe.swipeCategory()==Loadout.PLASMIDS,"plasmid button swipes to next plasmid");
        String controls=text("android/app/src/org/bioshock2/port/GameControls.java");
        check(!TouchLayout.defaultOnScreen(TouchLayout.SWITCH,8,false)&&TouchLayout.defaultOnScreen(TouchLayout.SWITCH,8,true)&&
            TouchLayout.defaultOnScreen(TouchLayout.BOARD,8,false)&&TouchLayout.NAMES.length==TouchLayout.COUNT&&
            TouchLayout.NAMES[TouchLayout.SWITCH].equals("switch")&&controls.contains("p.getFloat(\"touchX\"+name")&&
            controls.contains("p.getFloat(\"touchY\"+name"),
            "saved SWITCH id/name still loads, opt-in only, while defaults use BOARD");
        // A wheel opened near an edge is drawn further in: the item under the finger is the chosen one (realme, 2026-12-24: it was the neighbour).
        float[][] opened={{SwitchGesture.WEAPON,1738,947,1738,1045},{SwitchGesture.PLASMID,465,337,465,337},{SwitchGesture.PLASMID,1390,632,1390,632}};
        for(float[] o:opened)for(int count=1;count<=8;++count) {
            float dp=3.5f,radius=132*dp;int[] have={count,count};
            for(int item=0;item<count;++item) {
                SwitchGesture wheel=new SwitchGesture();wheel.down(1,(int)o[0],o[1],o[2]);wheel.area(2780,1264,radius+8*dp);wheel.hold();
                wheel.move(o[3],o[4],dp,have);
                check(wheel.category()==SwitchGesture.PLASMID&&wheel.selected()<0,"an open wheel waits for the finger");
                float cx=wheel.centerX(),cy=wheel.centerY();
                check(cx-radius>=0&&cx+radius<=2780&&cy-radius>=0&&cy+radius<=1264,"the wheel is on the screen");
                double angle=TouchLayout.sectorAngle(item,count);
                float x=cx+(float)Math.sin(angle)*radius*.66f,y=cy-(float)Math.cos(angle)*radius*.66f;
                wheel.move((o[3]+x)/2,(o[4]+y)/2-90,dp,have);wheel.move(x,y,dp,have);
                check(wheel.selected()==item,"wheel item under the finger "+item+" of "+count+" at "+o[1]+","+o[2]+": "+wheel.selected());
                check(wheel.up(x,y,dp,have)==SwitchGesture.SELECT,"wheel release selects");
            }
        }
        Loadout l = new Loadout("Drill,RivetGun*,MachineGun|ElectroBolt*");
        check(l.known && l.count(0) == 3 && l.current(0) == 1 && l.step(0, 1) == 2 && l.step(0, -1) == 0 && l.step(1, 1) == -1, "loadout");
        Loadout gaps=new Loadout("A*,,B,C|");
        check(gaps.stepFrom(0,0,1)==2&&gaps.stepFrom(0,0,2)==3&&gaps.stepFrom(0,2,-1)==0,
            "multi-step loadout swipes skip empty slots exactly once");
        check(!new Loadout("").known && new Loadout("|").known && new Loadout("|").count(0) == 0, "empty loadout");
        check(!new Loadout(null).telekinesisEquipped()&&!new Loadout("|TelekinesisBasicAbility").telekinesisEquipped()&&
            !new Loadout("Drill*|TelekinesisBasicAbility,SecurityCommandBasicAbility*").telekinesisEquipped()&&
            new Loadout("Drill*|TelekinesisBasicAbility*,SecurityCommandBasicAbility").telekinesisEquipped()&&
            new Loadout("|PlayerTelekinesisBasicAbility2*").telekinesisEquipped(),"only the equipped plasmid exposes the shield");
        check(TouchLayout.mirrored(TouchLayout.TK_SHIELD)&&!TouchLayout.defaultRadial(TouchLayout.TK_SHIELD)&&
            "tkshield".equals(TouchLayout.NAMES[TouchLayout.TK_SHIELD]),"shield follows handedness and has its own editor id");
        int heldObject=TouchVisibility.TK_HOLDING;
        check(TouchVisibility.showShield(heldObject,true)&&!TouchVisibility.showShield(heldObject,false)&&
            !TouchVisibility.showShield(0,true)&&!TouchVisibility.showShield(heldObject|TouchVisibility.MOVEMENT_ONLY,true),
            "shield requires an object in Telekinesis and unrestricted gameplay");
        check(l.name(0, 1, true).equals("Клепальный молоток") && new Loadout("NewGun|").name(0, 0, false).equals("New Gun") &&
            new Loadout("PlayerRivetGun|IncinerationBasicAbility").name(0, 0, false).equals("Rivet Gun") &&
            new Loadout("|IncinerationBasicAbility2").name(1, 0, false).equals("Incinerate!"), "names");
        float[][] screens = {{2800, 1260, 3.5f}, {2400, 1080, 2.75f}, {1920, 1080, 3}, {2560, 1600, 2}, {2340, 1080, 3}};
        String[] names = {"joint", "hands", "triggers"};
        BufferedImage sheet = new BufferedImage(1200, 3 * 180 * 3 / 3, BufferedImage.TYPE_INT_RGB); Graphics2D g = sheet.createGraphics();
        g.setRenderingHint(RenderingHints.KEY_ANTIALIASING, RenderingHints.VALUE_ANTIALIAS_ON); g.setFont(new Font("Arial", Font.PLAIN, 10));
        for (float[] s : screens) for (int preset = 0; preset < 3; ++preset) for (int buttons : TouchLayout.BUTTON_COUNTS) for (int two = 0; two < 2; ++two) {
            StringBuilder moved = new StringBuilder();
            java.util.Map<Integer, float[]> all = layout(s[0], s[1], s[2], preset, buttons, two == 1, moved);
            check(all.containsKey(TouchLayout.TK_SHIELD),"shield fits "+names[preset]+" "+s[0]+" "+buttons+" "+two);
            java.util.List<Integer> keys = new ArrayList<>(all.keySet());
            for (int i = 0; i < keys.size(); ++i) for (int k = 0; k < i; ++k) {
                float[] a = all.get(keys.get(i)), b = all.get(keys.get(k));
                double d = Math.hypot((a[0] + a[2] - b[0] - b[2]) / 2, (a[1] + a[3] - b[1] - b[3]) / 2) - (a[2] - a[0] + b[2] - b[0]) / 2;
                check(d > 0, names[preset] + " " + TouchLayout.NAMES[keys.get(i)] + " on " + TouchLayout.NAMES[keys.get(k)]);
            }
            float[] f = all.get(TouchLayout.FIRE), a = all.get(TouchLayout.ALT);
            float[] j = f == null || a == null ? null : TouchLayout.joint((f[0] + f[2]) / 2, (f[1] + f[3]) / 2, (f[2] - f[0]) / 2, (a[0] + a[2]) / 2, (a[1] + a[3]) / 2, (a[2] - a[0]) / 2, s[2]);
            check((j != null) == (preset == 0), "joint only in its scheme: " + names[preset] + " " + s[0]);
            if (two == 0) System.out.println((int)s[0] + "x" + (int)s[1] + " " + names[preset] + " " + buttons + ":" + (moved.length() == 0 ? " as designed" : moved));
            if (s == screens[0] && two == 0) {
                int col = buttons == 8 ? 0 : buttons == 10 ? 1 : 2; g.translate(col * 400, preset * 180); g.setClip(0, 0, 398, 178); g.setColor(new Color(40, 50, 60)); g.fillRect(0, 0, 398, 178); float k = 398 / s[0];
                float[] v = TouchLayout.vitals(s[0], s[1]); g.setColor(Color.GREEN); g.drawRect((int)(v[0] * k), (int)(v[1] * k), (int)((v[2] - v[0]) * k), (int)((v[3] - v[1]) * k));
                for (int c : keys) { float[] r = all.get(c); g.setColor(c == 0 ? new Color(150, 50, 40) : c == 1 || c == 27 ? new Color(40, 80, 180) : new Color(15, 20, 25)); g.fillOval((int)(r[0] * k), (int)(r[1] * k), (int)((r[2] - r[0]) * k), (int)((r[3] - r[1]) * k)); g.setColor(Color.WHITE); g.drawString(TouchLayout.NAMES[c], (int)(r[0] * k), (int)((r[1] + r[3]) / 2 * k) + 4); }
                if (j != null) { g.setColor(new Color(160, 90, 220)); g.fillOval((int)((j[0] - j[2]) * k), (int)((j[1] - j[2]) * k), (int)(2 * j[2] * k), (int)(2 * j[2] * k)); }
                g.setClip(null); g.translate(-col * 400, -preset * 180);
            }
        }
        check(TouchLayout.DY[TouchLayout.BOARD]==292,"default BOARD moves up 56 dp");
        for(int preset=0;preset<3;++preset) {
            TouchLayout.preset=preset;
            for(boolean leftHanded:new boolean[]{false,true}) {
                float[] shield=TouchLayout.anchor(TouchLayout.TK_SHIELD,0,0,960,720,1,1,leftHanded);
                float[] fire=TouchLayout.anchor(TouchLayout.ALT,0,0,960,720,1,1,leftHanded);
                check((shield[0]<480)!=(fire[0]<480),"shield and plasmid fire sit on opposite sides for two thumbs");
            }
            float[] board=TouchLayout.anchor(TouchLayout.BOARD,0,0,960,720,1,1,false);
            float expected=preset==1?288:292;
            check(720-board[1]==expected,"BOARD preset vertical shift "+preset);
        }
        float[] ratios={16f/9f,16f/10f,18f/9f,20f/9f,4f/3f};
        for(float ratio:ratios)for(float requested:new float[]{.65f,1.6f})for(int preset=0;preset<3;++preset) {
            float h=720,w=h*ratio;StringBuilder moved=new StringBuilder();
            java.util.Map<Integer,float[]> all=layout(w,h,1,preset,8,false,requested,moved);
            float[] board=all.get(TouchLayout.BOARD);
            check(board!=null&&board[0]>=0&&board[1]>=0&&board[2]<=w&&board[3]<=h,
                "BOARD stays on screen ratio="+ratio+" scale="+requested+" preset="+preset);
            if(board!=null) {
                List<float[]> hud=new ArrayList<>();TouchLayout.reserveHud(0,0,w,h,hud);
                for(float[] reserved:hud)check(!TouchLayout.overlaps(board,reserved,0),"BOARD overlaps HUD ratio="+ratio+" scale="+requested);
                for(java.util.Map.Entry<Integer,float[]> entry:all.entrySet())if(entry.getKey()!=TouchLayout.BOARD)
                    check(!TouchLayout.overlaps(board,entry.getValue(),0),"BOARD overlaps "+TouchLayout.NAMES[entry.getKey()]+" ratio="+ratio+" scale="+requested);
            }
        }
        if (args.length > 0) javax.imageio.ImageIO.write(sheet, "png", new java.io.File(args[0]));
        System.out.println(failures == 0 ? "PASS ("+checks+" checks)" : failures + " failures of "+checks); System.exit(failures == 0 ? 0 : 1);
    }
}
