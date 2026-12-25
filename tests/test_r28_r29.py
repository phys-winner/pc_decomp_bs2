from pathlib import Path
import json
import unittest

ROOT = Path(__file__).resolve().parents[1]


class R28R29Tests(unittest.TestCase):
    def test_apk_contains_only_fixes_overlay(self):
        needed = json.loads((ROOT / "android/port.json").read_text(encoding="utf-8"))["distributions"]
        # The launcher leaves out of a ZIP (played or unpacked) whatever this filter does not name.
        self.assertIn("overlays/combined/", json.dumps(needed))
        build = (ROOT / "tools/build_apk.py").read_text(encoding="utf-8")
        self.assertIn('OVERLAY_TREES = ("fixes",)', build)
        self.assertIn('info.filename.startswith("assets/overlays/combined/")', build)
        self.assertIn("Russian localization must come from game data", build)

    def test_russian_data_is_validated_and_zip_entries_are_hashed_in_place(self):
        preparer = (ROOT / "android/app/src/org/bioshock2/port/OverlayPreparer.java").read_text(encoding="utf-8")
        archive = (ROOT / "android/app/src/org/bioshock2/port/GameArchive.java").read_text(encoding="utf-8")
        self.assertIn("RUSSIAN_MANIFEST_SHA", preparer)
        self.assertIn("GameArchive.sha256(item)", preparer)
        self.assertIn("archive.stored(\"overlays/combined/\" + relative)", preparer)
        self.assertIn("static String sha256(Item item)", archive)

    def test_missing_russian_data_falls_back_without_changing_saved_language(self):
        activity = (ROOT / "android/app/src/org/bioshock2/port/GameActivity.java").read_text(encoding="utf-8")
        hooks = (ROOT / "android/app/src/org/bioshock2/port/LauncherHooks.java").read_text(encoding="utf-8")
        self.assertIn('russianDataMissing && "rus".equals(selected) ? "int" : selected', activity)
        self.assertIn('russian != null ? "combined" : "fixes"', activity)
        # The port's own texts follow what the game shows (no Cyrillic letters without the Russian files). The player's choice is the launcher's
        # option, which the activity only reads: with the files there at the next start it is Russian again.
        self.assertEqual(activity.count('.put("language"'), 1)
        self.assertIn('portPreferences.put("language", "rus".equals(effectiveTextLanguage()) ? "RUS" : "INT");', activity)
        start = activity.index("private void prepareOverlayThenStart(")
        prepare = activity[start:activity.index("private final Runnable frameRateUpdate", start)]
        self.assertLess(prepare.index("russianDataMissing = russian == null;"), prepare.index("portLanguage();"))
        self.assertLess(prepare.index("portLanguage();"), prepare.index("startIfReady();"))
        for source in (activity, hooks):
            self.assertNotRegex(source, r'setOption\(|put(?:String)?\("game_language"')
        self.assertIn('return value != null && value.matches("int|deu|fra|esp|ita|rus") ? value : "rus"', hooks)

    def test_panvk_has_one_patched_runtime_and_no_variant_switch(self):
        deps = json.loads((ROOT / "dependencies-panvk.json").read_text(encoding="utf-8"))
        self.assertEqual(deps["variant"]["target"], "libvulkan_panfrost.so")
        self.assertEqual(deps["variant"]["sha256"], "a9906207e384860bba518e044c581a687e8228c016c549111fbba16b93876451")
        for relative in (
            "android/app/src/org/bioshock2/port/LauncherHooks.java",
            "android/app/src/org/bioshock2/port/RendererSelection.java",
            "android/render10/r10_vk_loader.c",
            "tools/build_android.py",
            "tools/build_apk.py",
        ):
            self.assertNotIn("libvulkan_panfrost_jm.so", (ROOT / relative).read_text(encoding="utf-8"))
        self.assertNotIn("PORT_PANVK_JM", (ROOT / "android/render10/r10_vk_loader.c").read_text(encoding="utf-8"))
        self.assertIn('getenv(panvk ? "PORT_PANVK_DRIVER"', (ROOT / "android/render10/r10_vk_loader.c").read_text(encoding="utf-8"))


if __name__ == "__main__":
    unittest.main()
