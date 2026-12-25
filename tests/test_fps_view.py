"""The FPS counter's view (GameActivity.fpsWidth) starts at the window's left edge, where FpsOverlay draws it as in the
view over the whole window. It must hold the counter: safe left + FPS_PANEL units, never wider than the window."""
import re, subprocess, sys, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "android/app/src/org/bioshock2/port/GameActivity.java").read_text(encoding="utf-8")
panel = re.search(r"^.*\bFPS_PANEL\s*=.*?;", source, re.M).group(0).strip()
width = re.search(r"static int fpsWidth\(.*?\n    \}", source, re.S).group(0)
assert "FPS_PANEL" in width
assert int(re.search(r"= (\d+)", panel).group(1)) >= 8 + 304 + 8  # the graph and its margins
assert "Gravity.TOP | Gravity.LEFT" in source and "fpsOverlay.addOnLayoutChangeListener" not in source
test = """
public final class FpsViewTest {
    %s
    %s
    public static void main(String[] a) {
        long n = 0, bad = 0;
        for (int q = 4; q <= 16; q++) for (int window = 1; window < 4000; window += 3) for (int safe = 0; safe < 200; safe += 7) {
            float unit = q / 4f;
            int w = fpsWidth(window, safe, unit);
            double need = safe + (double)FPS_PANEL * unit;
            n++;
            if (w < 0 || w > window || (need <= window ? w < need || w >= need + 1 : w != window)) bad++;
        }
        if (fpsWidth(0, 0, 2) != -1) bad++; // before the first layout: the whole window
        System.out.println(n + " windows, " + bad + " with a wrong width");
        if (bad != 0) System.exit(1);
    }
}
""" % (panel, width)
with tempfile.TemporaryDirectory() as d:
    f = Path(d) / "FpsViewTest.java"
    f.write_text(test, encoding="utf-8")
    subprocess.run(["javac", "-d", d, str(f)], check=True)
    sys.exit(subprocess.run(["java", "-cp", d, "FpsViewTest"]).returncode)
