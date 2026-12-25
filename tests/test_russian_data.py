"""OverlayPreparer.russianData: the Russian pack in a folder, in a stored ZIP, and in a ZIP with some files compressed, which the launcher unpacks
beside it. Host models of the Android classes in russian_data/. PORT_APP_SOURCES: another folder of the app's sources."""
import os, subprocess, sys, tempfile
from pathlib import Path
root = Path(__file__).resolve().parents[1]
sdk = Path(os.environ.get("ANDROID_SDK_ROOT", Path.home() / "AppData/Local/Android/Sdk"))
jar = sdk / "platforms/android-36/android.jar"
app = Path(os.environ.get("PORT_APP_SOURCES", root / "android/app/src/org/bioshock2/port"))
model = root / "tests/russian_data"
with tempfile.TemporaryDirectory() as folder:
    built, fakes, work = (Path(folder) / name for name in ("app", "fakes", "work"))
    javac = ["javac", "-nowarn", "-encoding", "UTF-8", "-d"]
    subprocess.run([*javac, str(built), "-cp", str(jar), str(app / "OverlayPreparer.java"), str(app / "GameArchive.java")], check=True)
    subprocess.run([*javac, str(fakes), "-cp", str(built) + os.pathsep + str(jar), *map(str, model.rglob("*.java"))], check=True)
    work.mkdir()
    sys.exit(subprocess.run(["java", "-cp", os.pathsep.join(map(str, (fakes, built, jar))), "org.bioshock2.port.RussianDataTest", str(work)]).returncode)
