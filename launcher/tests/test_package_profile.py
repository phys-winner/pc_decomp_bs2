"""Offline Q12 schema, locale, real-JVM helper and Activity queue behavior checks.
No network/device/APK use. Missing Java/SDK is a failure, never a skip.
"""
import importlib.util
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
from test_hyperos import ANDROID, method, tool


def schema_checks(root, folder):
    module = importlib.util.spec_from_file_location('q12_launcher', root / 'tools/launcher.py')
    launcher = importlib.util.module_from_spec(module)
    module.loader.exec_module(launcher)
    spec = json.loads((root / 'examples/homm5.port.json').read_text(encoding='utf-8'))
    launcher.validate(spec)
    for value in ('', 'org.example.port', 'com.Example_2.Game3'):
        launcher.validate(dict(spec, app=dict(spec['app'], originalApplicationId=value)))
    for value in (None, True, 12, [], {}, 'org', '.org.game', 'org..game', 'org.2game', 'org.game-', 'org.game\n', 'org.game/other'):
        try:
            launcher.validate(dict(spec, app=dict(spec['app'], originalApplicationId=value)))
        except launcher.SpecError as failure:
            assert 'app.originalApplicationId' in str(failure)
        else:
            raise AssertionError('invalid originalApplicationId accepted: ' + repr(value))
    spec['app']['originalApplicationId'] = 'org.example.port'
    manifest = '''<manifest xmlns:android="http://schemas.android.com/apk/res/android" package="org.renamed.game" android:versionCode="1" android:versionName="1">
<uses-sdk android:minSdkVersion="30" android:targetSdkVersion="37" /><!-- launcher:manifest -->
<application><!-- launcher:application --><activity android:name="org.renamed.game.GameActivity" /></application></manifest>'''
    sp = folder / 'profile.json'; sp.write_text(json.dumps(spec), encoding='utf-8')
    mp = folder / 'manifest.xml'; mp.write_text(manifest, encoding='utf-8')
    prepared = launcher.prepare(sp, mp, folder / 'profile-prepared')
    asset = json.loads((folder / 'profile-prepared/assets/launcher/port.json').read_text(encoding='utf-8'))
    assert asset['app']['originalApplicationId'] == 'org.example.port'
    helper = next(Path(p) for p in prepared['sources'] if Path(p).name == 'PackageProfileNotice.java')
    assert 'package org.renamed.game.launcher;' in helper.read_text(encoding='utf-8')
    assert 'com.miui.securitycenter' in Path(prepared['manifest']).read_text(encoding='utf-8')
    text = (root / 'android/src/port/launcher/Texts.java').read_text(encoding='utf-8')
    table = text.split('private static final String[][] TEXTS = {', 1)[1].split('\n    };', 1)[0]
    rows = re.findall(r'\{([^{}]*)\}', table, re.S)
    assert len(rows) == 276
    for row in rows[270:]:
        translations = re.findall(r'"(?:\\.|[^"\\])*"', row)
        assert len(translations) == 8 and all(json.loads(t).strip() for t in translations)
        assert all('%' not in json.loads(t) for t in translations)
    assert 'static final int LAST = PROFILE_FAILED;' in text
    source = (root / 'android/src/port/launcher/LauncherActivity.java').read_text(encoding='utf-8')
    create = method(source, '@Override protected void onCreate(')
    assert 'state.getInt("profileNotice")' in create and 'PackageProfileNotice.due(this, spec)' in create
    assert '!getIntent().getBooleanExtra(EXTRA_SHOW, false)' in create
    assert '!getIntent().getBooleanExtra(Launch.EXTRA_PLAY, false)' in create
    saved = method(source, '@Override protected void onSaveInstanceState(')
    for name in ('profileNotice', 'boosterShowing', 'boosterNever', 'hyperosPending'):
        assert '"' + name + '"' in saved
    destroy = method(source, '@Override protected void onDestroy(')
    assert destroy.index('startupDestroying = true') < destroy.index('startupDialog.dismiss()')
    assert 'if (activity == LauncherActivity.this && profileNotice != null) profileNotice.pause();' in source
    assert 'if (activity == LauncherActivity.this) handler.post(LauncherActivity.this::continueStartup);' in source
    assert 'registerActivityLifecycleCallbacks(startupLifecycle)' in create
    assert 'unregisterActivityLifecycleCallbacks(startupLifecycle)' in destroy
    helper = (root / 'android/src/port/launcher/PackageProfileNotice.java').read_text(encoding='utf-8')
    assert 'hyperos.notice.never' not in helper and 'org.bioshock2.port' not in helper
    assert not any(token in helper for token in ('EXTRA_STREAM', 'WebView', 'HttpURLConnection', 'FileInputStream', 'ACTION_INSTALL_PACKAGE'))
    assert 'if (rendererFailureOffer()) return;' in method(source, 'private void play(')
    print('PASS Q12 schema, literal opt-in in renamed prepare, eight locales and lifecycle wiring', flush=True)


SUPPORT = r'''
package port.launcher;
import android.app.Activity;
import android.content.*;
import java.util.*;
class Work { static boolean working; static boolean busy(){return working;} }
class Storage { static boolean access=true; static boolean allFiles(Object c){return access;} }
class Probe { static boolean running(Object c){return false;} }
class RendererFailure {
    static RendererFailure value;
    static RendererFailure pending(Object c, Spec s, Object d){return value;}
    static void answered(Object c, Spec.Distribution d){value=null;}
}
class Renderers {
    static void choose(ProfileCheck c, Spec.Distribution d, Object hooks, String next){c.renderer=next;}
}
class Texts {
    static final int PROFILE_TITLE=270,PROFILE_WHY=271,PROFILE_LATER=272,PROFILE_NEVER=273,PROFILE_OPEN=274,PROFILE_FAILED=275,OK=24,ABOUT=80;
    static final int PLAY=1, RENDERER=2, TEXTURES=3;
    static String t(Object c,int id){return "#"+id;}
}
class Handler {
    Deque<Runnable> jobs=new ArrayDeque<>();
    void post(Runnable r){jobs.add(r);}
    void drain(){int guard=0;while(!jobs.isEmpty()){assert ++guard<30;jobs.remove().run();}}
}
class Ui {
    int active,max,shows;
    android.app.AlertDialog last;
    android.app.AlertDialog.Builder dialog(){return new android.app.AlertDialog.Builder();}
    android.app.AlertDialog show(android.app.AlertDialog.Builder builder){
        last=builder.dialog;last.ui=this;++shows;max=Math.max(max,++active);assert active<=1:"stacked modals";return last;
    }
}
public class ProfileCheck extends Activity {
    PackageProfileNotice.Cycle profileNotice;
    android.app.AlertDialog startupDialog;
    boolean startupDestroying,boosterRestore,boosterNever,visible=true,initializing,scanningFiles,folderPermissionPending;
    boolean rendererFailureShowing,finishAfterLaunch,autoLaunchPending=true,playRequestedPending,hyperosPending=true,filesNeeded;
    int pendingPickerRequest,gameStarts,boosters,rendererShows;Object gpu=new Object(),hooks=new Object();String busy,renderer;
    Spec.Distribution selected=new Spec.Distribution();
    Spec spec=new Spec();Ui ui=new Ui();Handler handler=new Handler();
    boolean needsGpu(Object d){return true;}boolean needsAllFiles(){return filesNeeded;}
    boolean autoLaunch(){++gameStarts;return true;}
    void playRequested(){play(selected);}
    void play(Spec.Distribution d){if(!rendererFailureOffer())++gameStarts;}
    void checkRenderer(){}void refresh(int... s){}void hyperOsFailed(){}
    void showRendererFailure(Object d,RendererFailure f){rendererFailureShowing=true;++rendererShows;}
    void showHyperOs(){
        ++boosters;boosterRestore=true;
        startupDialog=ui.show(ui.dialog().setNegativeButton("close",(d,w)->hyperOsClosed(false)));
        startupDialog.setOnDismissListener(d->{startupDialog=null;if(startupDestroying)return;boosterRestore=false;handler.post(this::continueStartup);});
    }
    %METHODS%
    static void resetProcess() throws Exception {
        for(Class<?> type:new Class<?>[]{HyperOs.class,PackageProfileNotice.class}){
            java.lang.reflect.Field f=type.getDeclaredField("shown");f.setAccessible(true);f.setBoolean(null,false);
        }
    }
    static ProfileCheck fresh(boolean ownNever,boolean boosterNever,boolean boosterEnabled) throws Exception {
        resetProcess();State.values.clear();State.values.setProperty("renderer.game","gles");
        android.os.Build.MANUFACTURER="Xiaomi";android.os.Build.VERSION.INCREMENTAL="OS3.0.1";
        Work.working=false;Storage.access=true;RendererFailure.value=null;
        ProfileCheck c=new ProfileCheck();c.spec.originalApplicationId="org.example.port";c.spec.hyperosNotice=boosterEnabled;
        if(ownNever)PackageProfileNotice.suppress(c);if(boosterNever)HyperOs.never(c,true);
        c.profileNotice=new PackageProfileNotice.Cycle(PackageProfileNotice.due(c,c.spec)?PackageProfileNotice.PENDING:PackageProfileNotice.OFF);
        c.hyperosPending=HyperOs.due(c,c.spec);return c;
    }
    static void eligibility(){
        String id="org.example.port";
        for(String v:new String[]{"OS2.0.1","OS3.0.3"})for(String m:new String[]{"Xiaomi","XIAOMI","xiaomi"})
            assert PackageProfileNotice.eligible(id,id,m,v);
        for(String m:new String[]{null,"","Google","Samsung","OPPO","vivo","HONOR","Redmi","POCO"})
            assert !PackageProfileNotice.eligible(id,id,m,"OS3.0.3");
        for(String v:new String[]{null,"","V14.0.5","OSx.0"})assert !PackageProfileNotice.eligible(id,id,"Xiaomi",v);
        assert !PackageProfileNotice.eligible(id,"org.renamed.game","Xiaomi","OS3.0.3");
        assert !PackageProfileNotice.eligible("",id,"Xiaomi","OS3.0.3");
        assert !PackageProfileNotice.eligible(null,id,"Xiaomi","OS3.0.3");
        assert PackageProfileNotice.eligible("com.other.port","com.other.port","Xiaomi","OS3.0.3");
    }
    static void independence() throws Exception {
        for(boolean enabled:new boolean[]{false,true})for(boolean own:new boolean[]{false,true})for(boolean booster:new boolean[]{false,true}){
            ProfileCheck c=fresh(own,booster,enabled);Properties before=new Properties();before.putAll(State.values);
            c.launchWhenReady();
            if(!own){
                assert c.profileNotice.phase==PackageProfileNotice.SHOWING&&c.boosters==0&&c.gameStarts==0;
                c.launchWhenReady();c.onWindowFocusChanged(true);assert c.ui.shows==1;
                c.ui.last.press("-#272");assert c.boosters==0:"only after dismiss and posted continuation";
                c.handler.drain();
            }
            assert c.boosters==((enabled&&!booster)?1:0);
            assert State.values.equals(before):"Not now must not change any preference";
            if(c.startupDialog!=null){c.ui.last.press("-close");c.handler.drain();}
            assert c.ui.max<=1;
        }
    }
    static void dismissals() throws Exception {
        for(int action=0;action<3;++action){
            ProfileCheck c=fresh(false,false,true);c.launchWhenReady();
            if(action==0)c.ui.last.press("-#272");else c.ui.last.dismiss(); // Back/outside both OnDismiss
            c.packageProfileDismissed();c.handler.drain();assert c.boosters==1;
            assert !PackageProfileNotice.never(c)&&!PackageProfileNotice.due(c,c.spec);
            resetProcess();assert PackageProfileNotice.due(c,c.spec):"new process after nonpersistent answer";
        }
        ProfileCheck c=fresh(false,true,true);Properties before=new Properties();before.putAll(State.values);
        c.launchWhenReady();c.ui.last.press("0#273");c.handler.drain();
        before.setProperty(PackageProfileNotice.NEVER,"1");assert before.equals(State.values);
        resetProcess();assert !PackageProfileNotice.due(c,c.spec)&&HyperOs.never(c);
    }
    static void browser() throws Exception {
        for(int failure=0;failure<3;++failure){
            ProfileCheck c=fresh(false,false,true);c.launchWhenReady();assert c.started.isEmpty();
            if(failure==1)c.failures.add(new ActivityNotFoundException());if(failure==2)c.failures.add(new SecurityException());
            c.ui.last.press("+#274");assert c.started.size()==1&&c.gameStarts==0&&c.boosters==0;
            assert !c.autoLaunchPending&&!c.playRequestedPending;
            Intent i=c.started.get(0);assert Intent.ACTION_VIEW.equals(i.action)&&PackageProfileNotice.URL.equals(i.data.toString());
            assert i.categories.equals(Collections.singleton(Intent.CATEGORY_BROWSABLE))&&i.extras.isEmpty()&&i.pkg==null&&i.component==null;
            assert "org.example.port".equals(c.getPackageName())&&!PackageProfileNotice.never(c)&&!HyperOs.never(c);
            if(failure!=0){
                assert c.profileNotice.phase==PackageProfileNotice.ERROR&&c.ui.active==1;
                c.launchWhenReady();assert c.boosters==0;c.ui.last.press("+#24");c.handler.drain();assert c.boosters==1;
            }else{
                c.launchWhenReady();c.onWindowFocusChanged(true);assert c.boosters==0:"must wait for browser lifecycle";
                c.visible=false;c.profileNotice.pause();c.onWindowFocusChanged(false);c.continueStartup();assert c.boosters==0;
                c.visible=true;c.continueStartup();assert c.boosters==0:"resume before focus";
                c.onWindowFocusChanged(true);c.handler.drain();assert c.boosters==1;
                c.onWindowFocusChanged(true);c.launchWhenReady();assert c.boosters==1&&c.started.size()==1;
            }
            assert c.ui.max==1&&c.gameStarts==0;
        }
        ProfileCheck c=fresh(false,true,true);c.launchWhenReady();c.ui.last.press("+#274");
        c.profileNotice.pause();c.visible=false;c.onWindowFocusChanged(true);assert c.boosters==0;
        c.visible=true;c.continueStartup();assert c.boosters==0&&c.gameStarts==0&&c.ui.active==0;
    }
    static void browserFocusBeforeResume() throws Exception {
        ProfileCheck c=fresh(false,false,true);Properties before=new Properties();before.putAll(State.values);
        c.playRequestedPending=true;c.launchWhenReady();c.ui.last.press("+#274");
        c.visible=false;c.profileNotice.pause();c.onWindowFocusChanged(false);
        c.onWindowFocusChanged(true);c.handler.drain();
        assert c.profileNotice.phase==PackageProfileNotice.BROWSER&&c.boosters==0&&c.ui.active==0
            : "focus before resume must keep the browser queue blocked";
        assert c.started.size()==1&&c.gameStarts==0&&!c.autoLaunchPending&&!c.playRequestedPending;
        c.visible=true;c.continueStartup();c.handler.drain();
        assert c.profileNotice.phase==PackageProfileNotice.ANSWERED&&c.boosters==1&&c.ui.active==1
            : "resume with focus must consume the browser wait before Booster";
        c.continueStartup();c.onWindowFocusChanged(true);c.launchWhenReady();c.handler.drain();
        assert c.boosters==1&&c.ui.shows==2&&c.ui.max==1&&c.started.size()==1&&c.gameStarts==0;
        assert State.values.equals(before)&&!PackageProfileNotice.never(c)&&!HyperOs.never(c)
            : "browser return must preserve both independent never preferences";
    }
    static void readiness() throws Exception {
        for(int block=0;block<9;++block){
            ProfileCheck c=fresh(false,false,false);
            if(block==0)c.initializing=true;if(block==1)c.scanningFiles=true;if(block==2)c.gpu=null;
            if(block==3)c.busy="work";if(block==4)Work.working=true;if(block==5)c.onWindowFocusChanged(false);
            if(block==6){c.filesNeeded=true;Storage.access=false;}if(block==7)c.pendingPickerRequest=1;if(block==8)c.folderPermissionPending=true;
            c.launchWhenReady();assert c.ui.shows==0&&c.gameStarts==0;
            c.initializing=c.scanningFiles=c.folderPermissionPending=false;c.gpu=new Object();c.busy=null;Work.working=false;
            Storage.access=true;c.pendingPickerRequest=0;c.onWindowFocusChanged(true);c.launchWhenReady();assert c.ui.shows==1;
        }
        ProfileCheck c=fresh(false,false,true);RendererFailure.value=new RendererFailure();c.launchWhenReady();
        assert c.rendererShows==1&&c.ui.shows==0;RendererFailure.value=null;c.rendererFailureShowing=false;
        c.launchWhenReady();assert c.profileNotice.phase==PackageProfileNotice.SHOWING&&c.boosters==0;
    }
    static void recreation() throws Exception {
        ProfileCheck c=fresh(false,false,true);int phase=c.profileNotice.phase;
        c.profileNotice=new PackageProfileNotice.Cycle(phase);c.launchWhenReady();assert c.ui.shows==1;
        phase=c.profileNotice.phase;c.startupDestroying=true;c.ui.last.dismiss();assert c.started.isEmpty()&&!PackageProfileNotice.never(c);
        ProfileCheck next=new ProfileCheck();next.spec=c.spec;next.autoLaunchPending=false;
        next.profileNotice=new PackageProfileNotice.Cycle(phase);assert next.profileNotice.phase==PackageProfileNotice.ANSWERED;
        next.launchWhenReady();assert next.boosters==1&&next.ui.max==1;
        c=fresh(false,false,true);c.launchWhenReady();c.ui.last.press("+#274");phase=c.profileNotice.phase;
        next=new ProfileCheck();next.spec=c.spec;next.autoLaunchPending=false;next.profileNotice=new PackageProfileNotice.Cycle(phase);
        next.visible=false;next.onWindowFocusChanged(false);next.launchWhenReady();assert next.boosters==0;
        next.visible=true;next.onWindowFocusChanged(true);assert next.boosters==1&&next.started.isEmpty();
        PackageProfileNotice.Cycle cycle=new PackageProfileNotice.Cycle(PackageProfileNotice.ERROR);assert !cycle.active();
        c=fresh(false,false,true);c.launchWhenReady();c.profileNotice.answer(PackageProfileNotice.OPEN);
        c.startupDestroying=true;c.ui.last.dismiss();assert c.started.isEmpty():"destroy is not consent to open";
    }
    static void rendererRetry() throws Exception {
        for(boolean booster:new boolean[]{false,true})for(String action:new String[]{"-#272","0#273","+#274"}){
            ProfileCheck c=fresh(false,false,booster);
            RendererFailure.value=new RendererFailure();
            c.launchWhenReady();assert c.rendererShows==1&&c.ui.shows==0;
            c.answerRendererFailure(c.selected,"vulkan");
            assert "vulkan".equals(c.renderer)&&c.playRequestedPending&&!c.autoLaunchPending;
            assert c.profileNotice.phase==PackageProfileNotice.SHOWING&&c.gameStarts==0;
            c.onWindowFocusChanged(false);
            c.ui.last.press(action);c.handler.drain();
            assert c.gameStarts==0&&c.boosters==0;
            boolean browser=action.equals("+#274");
            if(browser){
                assert c.started.size()==1&&!c.playRequestedPending;
                c.visible=false;c.profileNotice.pause();c.visible=true;
            }else assert c.playRequestedPending;
            c.onWindowFocusChanged(true);c.handler.drain();
            if(booster){
                assert c.gameStarts==0&&c.boosters==1;
                c.onWindowFocusChanged(false);
                c.ui.last.press("-close");c.handler.drain();
                assert c.gameStarts==0;
                c.onWindowFocusChanged(true);c.handler.drain();
            }
            assert c.gameStarts==(browser?0:1)&&!c.playRequestedPending&&c.rendererShows==1;
            c.launchWhenReady();c.onWindowFocusChanged(true);c.handler.drain();
            assert c.gameStarts==(browser?0:1):"no second launch";
        }
    }
    public static void main(String[] args) throws Exception {
        eligibility();independence();dismissals();browser();readiness();recreation();
        browserFocusBeforeResume();rendererRetry();
        System.out.println("PASS Q12 real JVM: eligibility, preferences, modal ordering, browser, readiness, recreation and renderer retry");
    }
}
'''


def behavior_checks(root, folder):
    work = folder / 'profile-jvm'; work.mkdir()
    sources = dict(ANDROID)
    sources.pop('port/launcher/HyperOsCheck.java')
    sources['android/content/Context.java'] = sources['android/content/Context.java'].replace('public class Context {', 'public class Context { public String getPackageName(){return "org.example.port";}')
    sources['android/content/Intent.java'] = sources['android/content/Intent.java'].replace('public class Intent {', '''public class Intent {
    public static final String ACTION_VIEW="android.intent.action.VIEW",CATEGORY_BROWSABLE="android.intent.category.BROWSABLE";
    public android.net.Uri data; public Set<String> categories=new HashSet<>();
    public Intent(String action,android.net.Uri data){this.action=action;this.data=data;}
    public Intent addCategory(String value){categories.add(value);return this;}
''')
    sources['android/app/Activity.java'] = sources['android/app/Activity.java'].replace('public class Activity extends android.content.Context {', '''public class Activity extends android.content.Context {
    boolean focus=true; public void onWindowFocusChanged(boolean value){focus=value;}
    public boolean hasWindowFocus(){return focus;}public boolean isFinishing(){return false;}public boolean isDestroyed(){return false;}
''')
    sources['android/net/Uri.java'] = '''package android.net; public class Uri { String value; private Uri(String v){value=v;} public static Uri parse(String v){return new Uri(v);} public String toString(){return value;} }'''
    sources['port/launcher/Spec.java'] = 'package port.launcher; final class Spec { static class Distribution {} boolean hyperosNotice=true; String originalApplicationId=""; }'
    sources['android/app/AlertDialog.java'] = r'''package android.app;
import java.util.*;
public class AlertDialog {
    public interface Click { void run(AlertDialog d,int w); }
    public interface Dismiss { void run(AlertDialog d); }
    public Object ui; public Dismiss listener;boolean dismissed;
    public Map<String,Click> buttons=new HashMap<>();
    public void setOnDismissListener(Dismiss l){listener=l;}
    public void press(String key){assert buttons.containsKey(key):key;buttons.get(key).run(this,0);dismiss();}
    public void dismiss(){if(dismissed)return;dismissed=true;
        try{java.lang.reflect.Field f=ui.getClass().getDeclaredField("active");f.setAccessible(true);f.setInt(ui,f.getInt(ui)-1);}catch(Exception e){throw new RuntimeException(e);}
        if(listener!=null)listener.run(this);
    }
    public static class Builder {
        public AlertDialog dialog=new AlertDialog();
        public Builder setTitle(String s){return this;}public Builder setMessage(String s){return this;}
        public Builder setPositiveButton(String s,Click c){dialog.buttons.put("+"+s,c==null?(d,w)->{}:c);return this;}
        public Builder setNegativeButton(String s,Click c){dialog.buttons.put("-"+s,c);return this;}
        public Builder setNeutralButton(String s,Click c){dialog.buttons.put("0"+s,c);return this;}
    }
}'''
    source = (root / 'android/src/port/launcher/LauncherActivity.java').read_text(encoding='utf-8')
    methods = '\n'.join(method(source, name) for name in (
        'private boolean launchWhenReady(', 'private boolean rendererFailureOffer(', 'private boolean packageProfileTip(',
        'private void answerRendererFailure(', 'private void showPackageProfile(',
        'private void packageProfileDismissed(', 'private void continueStartup(',
        'private boolean hyperOsTip(', 'private void hyperOsClosed(', 'private void hyperOsOpen(',
        '@Override public void onWindowFocusChanged('))
    sources['port/launcher/ProfileCheck.java'] = SUPPORT.replace('%METHODS%', methods)
    for name in ('HyperOs.java', 'PackageProfileNotice.java'):
        sources['port/launcher/' + name] = (root / 'android/src/port/launcher' / name).read_text(encoding='utf-8')
    paths = []
    for name, content in sources.items():
        path = work / name; path.parent.mkdir(parents=True, exist_ok=True); path.write_text(content, encoding='utf-8'); paths.append(str(path))
    subprocess.run([tool('javac'), '--release', '8', '-encoding', 'UTF-8', '-d', str(work), *paths], check=True)
    subprocess.run([tool('java'), '-ea', '-cp', str(work), 'port.launcher.ProfileCheck'], check=True)


def check(root, folder):
    schema_checks(root, folder)
    behavior_checks(root, folder)
    return True


if __name__ == '__main__':
    with tempfile.TemporaryDirectory(prefix='launcher-package-profile-') as temporary:
        check(Path(__file__).resolve().parents[1], Path(temporary))
