"""Host checks for touch device detection, action holds and the ADAM sector."""
import os, subprocess, sys, tempfile
from pathlib import Path
root = Path(__file__).resolve().parents[1]
sdk = Path(os.environ.get("ANDROID_SDK_ROOT", Path.home() / "AppData/Local/Android/Sdk"))
jar = sdk / "platforms/android-36/android.jar"
app = Path(os.environ.get("PORT_APP_SOURCES", root / "android/app/src/org/bioshock2/port"))
model = root / "tests/touch_devices"
sources = [app / name for name in ("Bs2TouchControls.java", "Bs2TouchModel.java", "GamepadInput.java", "KeyboardBindings.java", "TouchInput.java", "TouchLayout.java")]


def radial_test(folder):
    # Run the view's actual sector and release handlers without an Android window.
    controls = (app / "GameControls.java").read_text(encoding="utf-8")
    start = controls.index("    private void closePie()")
    end = controls.index("        if(item==TouchInput.AMMO_UP)", start)
    owner = controls.index("        if(pieOpen&&id==pieId)", controls.index("    private void pointerUp("))
    template = (model / "RadialSearchTest.java.in").read_text(encoding="utf-8")
    source = template.replace("/* PIE_METHODS */", controls[start:end] + "    }")
    source = source.replace("/* POINTER_UP */", controls[owner:controls.index("\n", owner)])
    target = Path(folder) / "RadialSearchTest.java"
    target.write_text(source, encoding="utf-8")
    return target


with tempfile.TemporaryDirectory() as out:
    subprocess.run(["javac", "-nowarn", "-encoding", "UTF-8", "-d", out, "-cp", str(jar), "-sourcepath", str(model),
                    *map(str, model.rglob("*.java")), *map(str, sources), str(radial_test(out))], check=True)
    subprocess.run(["java", "-cp", out + os.pathsep + str(jar), "org.bioshock2.port.TouchHoldsTest"], check=True)
    subprocess.run(["java", "-cp", out + os.pathsep + str(jar), "org.bioshock2.port.RadialSearchTest"], check=True)
    sys.exit(subprocess.run(["java", "-cp", out + os.pathsep + str(jar), "org.bioshock2.port.TouchDevicesTest"]).returncode)
