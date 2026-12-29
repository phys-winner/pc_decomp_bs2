"""Test voice packs and detection in installed data. BS2_TEST_V2_ZIP optionally checks a real game ZIP."""
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[1]
TRACKS = "SP/Content/BinkMovies/"
INTRO = TRACKS + "prelude_intro_rus.wav"
LAMB = TRACKS + "wb_lambspeech_rus.wav"

HARNESS = """package org.bioshock2.port.launcher;
import java.io.*;

class VoiceTest {
    public static void main(String[] args) throws Exception {
        for (int i = 0; i < args.length; i += 2) {
            int count = Integer.parseInt(args[i]);
            String path = args[i + 1];
            try (RandomAccessFile file = new RandomAccessFile(path, "r")) {
                try (Zip zip = new Zip(file.getChannel())) {
                    StoredArchive.Plan plan = MovieVoiceIndex.plan(zip);
                    if (count == 0 || !plan.root.isEmpty() || plan.items.size() != count ||
                        plan.sidecarFiles != 0 || plan.storedBytes == 0) throw new AssertionError(path);
                    String last = "";
                    for (StoredArchive.Item item : plan.items) {
                        String name = StoredArchive.key(item.path);
                        if (!item.path.equals(item.entry.name) || name.compareTo(last) <= 0)
                            throw new AssertionError(item.path);
                        last = name;
                        file.seek(item.offset);
                        if (file.readInt() != 0x52494646) throw new AssertionError(item.path);
                    }
                    StoredArchive.writeIndex(plan, zip.length(), StoredArchive.fingerprint(zip),
                                             new File("test-" + i + ".zmi"));
                } catch (IOException e) {
                    if (count != 0) throw new AssertionError(path, e);
                }
            }
        }
        System.out.println("Movie voice ZIP checks passed: " + args.length / 2);
    }
}

class GameIndex {
    public static void main(String[] args) throws Exception {
        java.util.List<Glob> needed = new java.util.ArrayList<>();
        for (int i = 2; i < args.length; i++) needed.add(new Glob(args[i]));
        try (FileInputStream file = new FileInputStream(args[0]); Zip zip = new Zip(file.getChannel())) {
            StoredArchive.Plan plan = StoredArchive.plan(zip, "", needed);
            StoredArchive.writeIndex(plan, zip.length(), StoredArchive.fingerprint(zip), new File(args[1]));
            System.out.println(args[1] + ": " + plan.items.size() + " entries, " + plan.sidecarFiles +
                               " sidecars, " + zip.length() + " bytes in ZIP");
        }
    }
}
"""


def pcm(channels=1, extra=b"", rate=44100):
    align = 2 * channels
    header = struct.pack("<4sIHHIIHH", b"fmt ", 16, 1, channels, rate, rate * align, align, 16)
    samples = bytes(align * 128)
    chunks = extra + header + struct.pack("<4sI", b"data", len(samples)) + samples
    return struct.pack("<4sI4s", b"RIFF", len(chunks) + 4, b"WAVE") + chunks


def check_installed(folder, java, package):
    spec = json.loads((ROOT / "android/port.json").read_text(encoding="utf-8"))
    needed = spec["distributions"][0]["parts"][0]["needed"]
    (folder / "track.wav").write_bytes(pcm())

    def index(label, source):
        subprocess.run([*java, package + ".GameIndex", source, label + ".zmi", *needed], cwd=folder, check=True)

    # Keep both the entry count and the archive length unchanged between editions.
    for label in ("old", "new", "mixed"):
        source = folder / (label + ".zip")
        with zipfile.ZipFile(source, "w") as archive:
            for name in (INTRO, LAMB):
                path = name.replace("_rus.wav", "_int.wav") if label == "old" else name
                method = zipfile.ZIP_DEFLATED if label == "mixed" and name == LAMB else zipfile.ZIP_STORED
                archive.writestr(path, pcm(), method)
        index(label, source)
    old, new = [(folder / (label + ".zmi")).read_bytes() for label in ("old", "new")]
    assert old[:16] == new[:16] and old[16:48] != new[16:48]
    if os.environ.get("BS2_TEST_V2_ZIP"):
        index("full", Path(os.environ["BS2_TEST_V2_ZIP"]).resolve())
    # A launcher and a subsequent game process share disk-backed State.
    for action in ("seed", "reopen"):
        subprocess.run([*java, "org.bioshock2.port.MovieVoicesTest", action], cwd=folder, check=True)


def test_movie_voice_index():
    sdk = Path(os.environ.get("ANDROID_HOME") or os.environ.get("ANDROID_SDK_ROOT")
               or Path.home() / "AppData/Local/Android/Sdk")
    jar = sdk / "platforms/android-36/android.jar"
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        launcher = json.loads(subprocess.check_output([
            sys.executable, ROOT / "launcher/tools/launcher.py", "prepare", "--spec", ROOT / "android/port.json",
            "--manifest", ROOT / "android/app/AndroidManifest.xml", "--out", folder / "launcher"]))
        harness = folder / "VoiceTest.java"
        harness.write_text(HARNESS, encoding="utf-8")
        app = ROOT / "android/app/src/org/bioshock2/port"
        subprocess.run(["javac", "--release", "8", "-Xlint:-options", "-encoding", "UTF-8", "-cp", jar,
                        "-d", folder, *launcher["sources"], *(app / "launcher").glob("MovieVoice*.java"),
                        app / "GameArchive.java", app / "MovieVoices.java", harness,
                        ROOT / "tests/MovieVoicesTest.java"], check=True)
        cases = []

        def case(label, *entries, count=0, method=zipfile.ZIP_STORED):
            path = folder / (label + ".zip")
            with zipfile.ZipFile(path, "w", method) as archive:
                for name, data in entries:
                    archive.writestr(name, data)
            cases.extend([str(count), path])
            return path

        intro = (INTRO, pcm(2))
        lamb = (LAMB, pcm(extra=b"JUNK\x01\0\0\0x\0"))
        future = (TRACKS + "future-1_rus.wav", pcm())
        case("intro", intro, count=1)
        case("lamb", lamb, count=1)
        case("new tracks", (TRACKS, b""), lamb, intro, future, count=3)
        case("empty")
        case("no anchor", future)
        case("duplicate", intro, (INTRO.upper(), pcm()))
        case("compressed", intro, method=zipfile.ZIP_DEFLATED)
        case("traversal", intro, (TRACKS + "../file_rus.wav", pcm()))
        case("wrong language", intro, (TRACKS + "other_eng.wav", pcm()))
        case("foreign", intro, ("SP/Content/map.bin", b"junk"))
        case("wrong rate", (LAMB, pcm(rate=48000)))
        case("channels", (INTRO, pcm(3)))
        case("truncated", intro, (LAMB, pcm()[:-1]))
        case("bad chunk", (LAMB, pcm(extra=b"JUNK\xff\xff\xff\xff")))
        case("missing header", (INTRO, bytes(2048)))
        case("damaged zip", intro).write_bytes(b"not a zip")
        for label, field, value in [("encrypted", 8, 1), ("bad size", 20, 2), ("bad offset", 42, 0x7fffffff),
                                    ("shared offset", 42, 0)]:
            path = case(label, intro, (LAMB, intro[1]))
            data = bytearray(path.read_bytes())
            struct.pack_into("<H" if field == 8 else "<I", data, data.rindex(b"PK\1\2") + field, value)
            path.write_bytes(data)
        addon = ROOT / "pub/bioshock2-movie-voices-ru.zip"
        if addon.is_file():
            with zipfile.ZipFile(addon) as archive:
                count = sum(not entry.is_dir() for entry in archive.infolist())
                assert count > 0
                cases.extend([str(count), addon])
        java = ["java", "-ea", "-Xmx64m", "-cp", os.pathsep.join(map(str, (folder, jar)))]
        subprocess.run([*java, launcher["package"] + ".VoiceTest", *cases], cwd=folder, check=True)
        for i in range(0, len(cases), 2):
            if int(cases[i]):
                index = (folder / f"test-{i}.zmi").read_bytes()
                assert struct.unpack_from("<4sIQ", index) == (b"ZMI1", int(cases[i]), cases[i + 1].stat().st_size)
        check_installed(folder, java, launcher["package"])


if __name__ == "__main__":
    test_movie_voice_index()
