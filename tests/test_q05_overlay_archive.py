"""Offline production ZIP reader and overlay publication checks; no Android runtime required.

Run compilation under tools/build_lock.py. Q05_SHARED_LAUNCHER optionally checks a
second source tree. Java sources are generated outside all archive input folders.
Android/manifest services below are controlled fixtures, not a SAF emulation.
"""
import os
import base64
from pathlib import Path
import subprocess
import zipfile

import pytest

ROOT = Path(__file__).resolve().parents[1]


def method(text, signature):
    start = text.index("    " + signature)
    brace = text.index("{", start)
    depth, end = 1, brace + 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def run(args):
    p = subprocess.run(args, capture_output=True, text=True, encoding="utf-8", timeout=90)
    assert p.returncode == 0, (p.stdout + p.stderr)[-6000:]


def encoded(path):
    # This Windows JDK's launcher uses the native code page for argv. Decode in
    # Java so the filesystem test is independent of that host-only conversion.
    return base64.b64encode(str(path).encode("utf-8")).decode("ascii")


@pytest.fixture(scope="module")
def host(tmp_path_factory):
    base = tmp_path_factory.mktemp("q05-host")
    src = base / "src"
    src.mkdir()
    overlay = (ROOT / "android/app/src/org/bioshock2/port/OverlayPreparer.java").read_text(encoding="utf-8")
    methods = "\n".join(method(overlay, s) for s in [
        "static Result prepare(", "private static File destination(",
        "private static String readStamp(", "private static void writeStamp(",
        "private static void deleteTree(", "private static void deleteQuietly(",
    ])
    # Keep actual prepare/copy/rename/rollback/stamp code; stub only Android and manifest inputs.
    fixture = r'''
import java.io.*;import java.nio.charset.StandardCharsets;import java.nio.file.*;import java.util.*;
class AssetManager {}
class GameArchive {static class Item {}}
class JSONObject {}
class JSONArray {int length(){return 1;}}
class Host {
 static final String MANIFEST="manifest",MANIFEST_SHA="sha";
 static final long FREE_MARGIN=50L*1024*1024;
 static String relative="data/файл.bin"; static boolean collision=false; static File game;
 interface Progress {void update(int p);}
 static class Result {}
 static byte[] readAsset(AssetManager a,String p){return "fixture".getBytes(StandardCharsets.UTF_8);}
 static String sha256(byte[] b){return "fixture";}
 static JSONArray filesOf(byte[] b,String t){return new JSONArray();}
 static JSONArray archivedOut(android.content.Context c,GameArchive a,String t,JSONArray l,Map<String,GameArchive.Item> m){return l;}
 static JSONObject entry(JSONArray a,int i){return new JSONObject();}
 static long sizeOf(JSONObject o){return 3;}
 static String pathOf(JSONObject o){return relative;}
 static boolean sizesMatch(File t,JSONArray a){return false;}
 static boolean sumsMatch(android.content.Context c,String t,File f,JSONArray a){return false;}
 static boolean full=false;
 static long available(File f){return full?0:Long.MAX_VALUE;}
 static long megabytes(long n){return n/1048576;}
 static InputStream openAsset(AssetManager a,String p){return new ByteArrayInputStream(new byte[]{1,2,3});}
 static void report(Progress p,int n)throws IOException {}
 static Result finish(String a,String t,int c,long n,long s,Map<String,GameArchive.Item> m){return new Result();}
'''
    main = r'''
 public static void main(String[] args)throws Exception {
   game=new File(new String(Base64.getDecoder().decode(args[0]),StandardCharsets.UTF_8));game.mkdirs();
   String mode=args[1];
   if(mode.equals("full"))full=true;
   if(mode.equals("invalid")){
     for(String p:new String[]{"../escape","/absolute","a\\b","a/../b","C:escape","a//b"}) {
       boolean refused=false;try{destination(game,p);}catch(IOException ok){refused=true;}
       if(!refused)throw new AssertionError(p);
     }return;
   }
   if(mode.equals("stale")){File p=new File(game,"overlays/.fixes.partial");p.mkdirs();Files.write(new File(p,"stale").toPath(),new byte[]{4});}
   if(mode.equals("failure"))collision=true;
   prepare(new android.content.Context(),game,"fixes",null,null);
   if(!new File(game,"overlays/fixes/.port-overlay-stamp").isFile())throw new AssertionError("missing stamp");
   if(new File(game,"overlays/fixes/stale").exists())throw new AssertionError("stale survived");
 }
}
'''
    # Failure injection is at the real rename call, leaving validation untouched.
    methods = methods.replace("partial.renameTo(target)", "(!collision && partial.renameTo(target))")
    (src / "Host.java").write_text(fixture + methods + main, encoding="utf-8")
    ctx = src / "android/content/Context.java"
    ctx.parent.mkdir(parents=True)
    # Default package types cannot be imported: use a packaged AssetManager stub.
    asset = src / "android/content/res/AssetManager.java"
    asset.parent.mkdir(parents=True)
    asset.write_text("package android.content.res; public class AssetManager {}", encoding="utf-8")
    ctx.write_text("package android.content; public class Context {public android.content.res.AssetManager getAssets(){return new android.content.res.AssetManager();}}", encoding="utf-8")
    p = src / "Host.java"
    p.write_text(p.read_text(encoding="utf-8").replace("class AssetManager {}", "" ).replace("import java.io.*;", "import android.content.res.AssetManager;import java.io.*;"), encoding="utf-8")
    run(["javac", "-encoding", "UTF-8", "-d", str(base), *map(str, src.rglob("*.java"))])
    return base


@pytest.mark.parametrize("mode", ["normal", "long", "stale", "invalid", "failure", "full"])
def test_overlay_publication(host, tmp_path, mode):
    game = tmp_path / "game" if mode == "normal" else tmp_path / ("каталог-" + "x" * 80) / ("nested-" + "y" * 80)
    args = ["java", "-Dstderr.encoding=UTF-8", "-cp", str(host), "Host", encoded(game), mode]
    if mode not in ("failure", "full"):
        run(args)
    else:
        p = subprocess.run(args, capture_output=True, text=True, encoding="utf-8", timeout=30)
        assert p.returncode != 0
        assert ("Не удалось установить оверлей fixes." if mode == "failure" else "Недостаточно места") in p.stderr
        assert not (game / "overlays/fixes/.port-overlay-stamp").exists()
        assert not (game / "overlays/.fixes.partial").exists()


def test_archive_names_and_both_launchers(tmp_path):
    roots = [ROOT / "launcher"]
    if os.environ.get("Q05_SHARED_LAUNCHER"):
        roots.append(Path(os.environ["Q05_SHARED_LAUNCHER"]))
    for number, root in enumerate(roots):
        src = root / "android/src/port/launcher"
        classes = tmp_path / f"classes-{number}"
        classes.mkdir()
        harness = classes / "ArchiveHost.java"
        harness.write_text('''package port.launcher;
import java.io.*;import java.nio.channels.*;import java.util.Base64;import java.nio.charset.StandardCharsets;
class ArchiveHost {public static void main(String[] args)throws Exception {
 boolean bad=args[1].equals("bad");
 String path=new String(Base64.getDecoder().decode(args[0]),StandardCharsets.UTF_8);
 try(Zip z=new Zip(new FileInputStream(path).getChannel())) {
  if(bad)throw new AssertionError("invalid ZIP accepted");
  if(z.entries.size()!=1)throw new AssertionError();
  Zip.Entry e=z.entries.get(0);
  if(!e.name.equals("data/файл.bin"))throw new AssertionError(e.name);
  try(InputStream in=z.open(e)){if(in.readAllBytes().length!=3)throw new AssertionError();}
 }catch(IOException expected){if(!bad)throw expected;}
}}''', encoding="utf-8")
        run(["javac", "-encoding", "UTF-8", "-d", str(classes),
             *[str(src / f"{name}.java") for name in ("Zip", "Failure", "Deflate64")], str(harness)])
        for i, name in enumerate(["normal.zip", "я" * 100 + ".zip", "a" * 240 + ".zip", "bad.zip"]):
            folder = tmp_path / f"input-{number}-{i}" / ("каталог" + "d" * 80) / ("e" * 80)
            folder.mkdir(parents=True)
            archive = folder / name
            if name == "bad.zip":
                archive.write_bytes(b"not a zip")
            else:
                with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED) as z:
                    z.writestr("data/файл.bin", b"abc")
            run(["java", "-Dstderr.encoding=UTF-8", "-cp", str(classes), "port.launcher.ArchiveHost", encoded(archive), "bad" if name == "bad.zip" else "ok"])
        activity = (src / "LauncherActivity.java").read_text(encoding="utf-8")
        assert 'new File(State.folder(this), "mount-" + part.distribution.id + "-" + part.part.id)' in activity
        assert "Storage.seekable(fd)" in activity
        assert "takePersistableUriPermission" in activity
