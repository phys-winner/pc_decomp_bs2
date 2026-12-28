"""Bs2TouchControls.passive() with the cached answer against the scan at every question (host models of the Android classes in touch_devices/)."""
import os, subprocess, sys, tempfile
from pathlib import Path
root = Path(__file__).resolve().parents[1]
sdk = Path(os.environ.get("ANDROID_SDK_ROOT", Path.home() / "AppData/Local/Android/Sdk"))
jar = sdk / "platforms/android-36/android.jar"
app = Path(os.environ.get("PORT_APP_SOURCES", root / "android/app/src/org/bioshock2/port"))
model = root / "tests/touch_devices"
sources = [app / name for name in ("Bs2TouchControls.java", "Bs2TouchModel.java", "GamepadInput.java", "KeyboardBindings.java", "TouchInput.java")]
with tempfile.TemporaryDirectory() as out:
    subprocess.run(["javac", "-nowarn", "-encoding", "UTF-8", "-d", out, "-cp", str(jar), "-sourcepath", str(model),
                    *map(str, model.rglob("*.java")), *map(str, sources)], check=True)
    subprocess.run(["java", "-cp", out + os.pathsep + str(jar), "org.bioshock2.port.TouchHoldsTest"], check=True)
    sys.exit(subprocess.run(["java", "-cp", out + os.pathsep + str(jar), "org.bioshock2.port.TouchDevicesTest"]).returncode)
