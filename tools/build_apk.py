"""Build the BioShock ARM64 Android launcher and native runtime."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import ssl
import struct
import subprocess
import sys
import tempfile
import zipfile
from build_android import BASE_PORT, LAUNCHER, input_key, launcher_native_inputs, native_dependencies, sha
from elf_identity import assert_runtime_identity
import patch_native_settings
from shaderlib_integrity import shaderlib_receipt

ROOT = Path(__file__).resolve().parents[1]
# Deflate level of the stripped libbioshock2.so entry. The extracted ELF is unchanged.
SHIPPED_LIBRARY_COMPRESSLEVEL = 9


def run(*args):
    subprocess.run([str(arg) for arg in args], cwd=ROOT, check=True)


def x87_locals_decision(receipt, matched=True, allow_no_x87_locals=False):
    """Return (allowed, warning) for a library's native-build x87-locals receipt state."""
    if not matched or not isinstance(receipt, dict) or "x87_locals" not in receipt:
        return True, "Warning: x87-locals state is unknown for this library receipt."
    enabled = receipt["x87_locals"]
    if enabled is None or enabled is False or enabled == 0:
        message = "Native library was built without --x87-locals; refusing to package it."
        if allow_no_x87_locals:
            return True, "Warning: " + message + " Continuing because --allow-no-x87-locals was given."
        return False, message + " Rebuild with --x87-locals or use --allow-no-x87-locals for diagnostics."
    return True, None


def stage_parent(output):
    """Prefer the output directory. A stored overlay APK needs a few GB of temporary space."""
    output.parent.mkdir(parents=True, exist_ok=True)
    if shutil.disk_usage(output.parent).free >= 3 * 1024 ** 3:
        return output.parent, False
    fallback = Path(tempfile.gettempdir()) / "bs2-apk-stage"
    fallback.mkdir(parents=True, exist_ok=True)
    if shutil.disk_usage(fallback).free < 3 * 1024 ** 3:
        raise ValueError(f"Not enough free space for the overlay APK under {output.parent} or {fallback}")
    print(f"Staging the APK on {fallback} because {output.parent} has little free space", flush=True)
    return fallback, True

def launcher_sources():
    sources = list((LAUNCHER / "android/src").rglob("*.java"))
    sources.extend(LAUNCHER / name for name in ("tools/launcher.py", "tools/shader_apk.py", "native/vulkan_probe.c",
                                               "native/vulkan_requirements.h"))
    sources.extend(LAUNCHER / "native" / name for name in launcher_native_inputs())
    return {path.relative_to(LAUNCHER).as_posix(): sha(path) for path in sorted(sources)}


def calm_fps_overlay(sources, stage):
    """The launcher's FPS counter redraws its frame graph 20 times a second: about 5 % of all CPU samples of this
    port in the owner's cutscene (profile c2). Five times a second here; the shared launcher source stays as it is."""
    result = []
    for source in map(Path, sources):
        if source.name == "FpsOverlay.java":
            text = source.read_text(encoding="utf-8")
            if text.count("REDRAW_MS = 50,") != 1:
                raise ValueError("FpsOverlay.java changed: check its redraw interval")
            folder = stage / "launcher-calm"
            folder.mkdir()
            source = folder / source.name
            source.write_text(text.replace("REDRAW_MS = 50,", "REDRAW_MS = 200,"), encoding="utf-8")
        result.append(source)
    return result


def explain_packed_archive(sources, stage):
    """The import dialog only leaves out "Play from the archive" for a ZIP with compressed files. This port says why; the
    shared launcher source stays as it is."""
    old = """        android.app.AlertDialog.Builder b = ui.dialog().setTitle(Texts.t(this, Texts.IMPORT_TITLE))"""
    new = """        else if (pendingPlan.size() == 1 && pendingPlan.get(0).part.mount && pendingPlan.get(0).compressed > 0)
            body.append("\\n\\n").append("ru".equals(Texts.language(this))
                ? "Файлы в архиве сжаты: играть прямо из него нельзя, его нужно распаковать."
                : "The archive's files are compressed: the game cannot be played from it, it has to be unpacked.");
"""
    result = []
    for source in map(Path, sources):
        if source.name == "LauncherActivity.java":
            text = source.read_text(encoding="utf-8")
            if text.count(old) != 1:
                raise ValueError("LauncherActivity.java changed: check its import dialog")
            folder = stage / "launcher-packed"
            folder.mkdir()
            source = folder / source.name
            source.write_text(text.replace(old, new + old), encoding="utf-8")
        result.append(source)
    return result


def apk_git_id():
    """Identify the APK packaging tree, including untracked source files."""
    commit = subprocess.check_output(["git", "rev-parse", "--short", "HEAD"], cwd=ROOT, text=True).strip()
    dirty = subprocess.check_output(["git", "status", "--porcelain", "--untracked-files=normal"], cwd=ROOT, text=True)
    return commit + ("-dirty" if dirty else "")


def stage_native_profile_default(destination):
    source = ROOT / "gamedata/gog/SP/Builds/Binaries/Default.ini"
    data = source.read_bytes()
    destination.write_bytes(data)
    return {"source": source.relative_to(ROOT).as_posix(), "sha256": hashlib.sha256(data).hexdigest(), "bytes": len(data)}


TEXCONV = ROOT / "build/texconv/libtexconv.so"


def texture_converter():
    """Stage the launcher's converter, rebuilding it when a pinned source changed."""
    receipt_path = TEXCONV.parent / "receipt.json"

    def current():
        if not TEXCONV.is_file() or not receipt_path.is_file():
            return None
        receipt = json.loads(receipt_path.read_text())
        if receipt.get("sha256") != sha(TEXCONV) or receipt.get("tool_sha256") != sha(ROOT / "tools/build_texconv.py"):
            return None
        if any(not (ROOT / name).is_file() and not Path(name).is_file() for name in receipt["sources"]):
            return None
        if any(sha(Path(name) if Path(name).is_file() else ROOT / name) != digest
               for name, digest in receipt["sources"].items()):
            return None
        return receipt

    receipt = current()
    if receipt is None:
        run(sys.executable, ROOT / "tools/build_texconv.py")
        receipt = current()
    if receipt is None:
        raise ValueError("The texture converter differs from its receipt: run tools/build_texconv.py")
    return {"library": "lib/arm64-v8a/libtexconv.so", "sha256": receipt["sha256"]}


SHADERLIB = ROOT / "build/render10/bs_shaderlib10.bin"
SHADERLIB_ASSET = "assets/shaders/bs_shaderlib10.bin"
WARMUP = ROOT / "android/render10/bs2_warmup.bin"
WARMUP_ASSET = "assets/shaders/bs2_warmup.bin"
OVERLAY_TREES = ("fixes",)


def overlay_payload(root):
    """Manifest plus STORED assets for the fixes tree only.

    Russian localization is supplied by the user's game data, never the APK.
    The manifest sha256 is the stamp the device preparer compares.
    """
    missing = [name for name in OVERLAY_TREES if not (root / name).is_dir()]
    if missing:
        raise ValueError(
            "Overlay tree missing: " + ", ".join(str(root / name) for name in missing)
            + ". Run python -X utf8 -B tools/stage_overlays.py or pass --overlays DIR.")
    trees = {}
    for name in OVERLAY_TREES:
        base = root / name
        entries = []
        for path in sorted(item for item in base.rglob("*") if item.is_file()):
            if path.is_symlink():
                raise ValueError(f"symlink in overlay: {path}")
            relative = path.relative_to(base).as_posix()
            if not relative or relative.startswith("/") or any(part in ("", ".", "..") for part in relative.split("/")):
                raise ValueError(f"unsafe overlay path: {relative}")
            entries.append({"path": relative, "size": path.stat().st_size, "sha256": sha(path)})
        if not entries:
            raise ValueError(f"Overlay tree is empty: {base}")
        trees[name] = entries
    body = (json.dumps({"version": 1, "trees": trees}, ensure_ascii=True, indent=2) + "\n").encode("ascii")
    digest = hashlib.sha256(body).hexdigest()
    return body, digest, trees


def add_overlay_assets(apk, root):
    body, digest, trees = overlay_payload(root)
    for name, entries in trees.items():
        base = root / name
        for entry in entries:
            arcname = f"assets/overlays/{name}/{entry['path']}"
            apk.write(base / entry["path"], arcname, compress_type=zipfile.ZIP_STORED)
    for arcname, payload in (
        ("assets/overlays/manifest.json", body),
        ("assets/overlays/manifest.sha256", (digest + "\n").encode("ascii")),
    ):
        apk.writestr(arcname, payload, compress_type=zipfile.ZIP_STORED)
    return {"manifest_sha256": digest, "trees": {
        name: {"files": len(entries), "bytes": sum(entry["size"] for entry in entries)}
        for name, entries in trees.items()}}


def stage_shipping_library(library, destination, strip):
    """Keep profiling symbols and strip a separate shipping copy, never the build."""
    source = library.read_bytes()
    symbols = destination / "libbioshock2.unstripped.so"
    shipped = destination / "libbioshock2.stripped.so"
    if library.resolve() == shipped.resolve():
        raise ValueError("Shipping output must differ from the source library")
    if library.resolve() != symbols.resolve():
        shutil.copy2(library, symbols)
    run(strip, "--strip-unneeded", "-o", shipped, symbols)
    identity = assert_runtime_identity(source, shipped.read_bytes())
    if not identity.get("build_id"):
        # Without it simpleperf/llvm-symbolizer match a profile to a stale cached copy (wiki note 13, PF5c).
        raise ValueError("The game library has no GNU build ID: link it with -Wl,--build-id=sha1")
    if not identity["has_symbols"] or symbols.read_bytes() != source or library.read_bytes() != source:
        raise ValueError("Exact unstripped profiling symbols were not preserved")
    return shipped, {"library": str(shipped), "library_sha256": sha(shipped),
                     "source_library": str(library), "source_library_sha256": hashlib.sha256(source).hexdigest(),
                     "symbols_library": str(symbols), "symbols_sha256": sha(symbols),
                     "allocated_identity": identity["allocated_sha256"], "elf_identity": identity,
                     "source_library_bytes": len(source), "library_bytes": shipped.stat().st_size}


def gog_reader():
    """Use W7's already-built reader when present; never start another native build."""
    installer = ROOT / "build/gog/libinnoextract.so"
    if not installer.is_file():
        return installer, None
    header = installer.read_bytes()[:20]
    if header[:6] != b"\x7fELF\x02\x01" or int.from_bytes(header[18:20], "little") != 183:
        raise ValueError("GOG reader must be a little-endian AArch64 ELF64")
    digest = sha(installer)
    receipt_path = installer.parent / "build-receipt.json"
    receipt = json.loads(receipt_path.read_text()) if receipt_path.is_file() else {}
    if receipt and receipt.get("binary", {}).get("sha256") != digest:
        raise ValueError("GOG reader differs from W7's build receipt")
    return installer, {"library": "lib/arm64-v8a/libinnoextract.so", "sha256": digest,
                       "build_receipt": receipt, "bytes": installer.stat().st_size}


def gog_license_inputs():
    pins = json.loads((ROOT / "android/gog/dependencies.json").read_text())
    names = {"innoextract": "LICENSE", "xz": "COPYING", "bzip2": "LICENSE", "boost": "LICENSE_1_0.txt"}
    return [(ROOT / pins[name]["directory"] / file, name + "-LICENSE.txt") for name, file in names.items()]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--library", type=Path, help="Use an already built libbioshock2.so")
    parser.add_argument("--allow-no-x87-locals", action="store_true",
                        help="Allow a library built without x87 locals (diagnostics only)")
    parser.add_argument("--output", type=Path, default=ROOT / "build/apk/bioshock2.apk")
    parser.add_argument("--overlays", type=Path, default=ROOT / "build/overlays",
                        help="Directory that contains the fixes overlay tree")
    parser.add_argument("--diagnostics", action="store_true", help="Package guest diagnostic instrumentation")
    args = parser.parse_args()
    overlays = args.overlays.expanduser().resolve()
    for name in OVERLAY_TREES:
        if not (overlays / name).is_dir():
            parser.error(f"Overlay tree missing: {overlays / name}. "
                         "Run python -X utf8 -B tools/stage_overlays.py or pass --overlays DIR")
    if LAUNCHER is None:
        parser.error("The launcher base is missing: restore launcher/ or set PORT_LAUNCHER")
    launcher_inputs = launcher_sources()
    sdk = Path(os.environ.get("ANDROID_SDK_ROOT", Path.home() / "AppData/Local/Android/Sdk"))
    tools = sdk / "build-tools/37.0.0"
    android = sdk / "platforms/android-37.2/android.jar"
    java = Path(os.environ["JAVA_HOME"]) / "bin"
    library = args.library or ROOT / "build/android/libbioshock2.so"
    if not args.library:
        run(sys.executable, ROOT / "tools/build_android.py", "--shared", "--x87-locals", *(["--diagnostics"] if args.diagnostics else []))
    library = library.resolve()
    data = library.read_bytes()
    if len(data) < 64 or data[:5] != b"\x7fELF\x02" or struct.unpack_from("<HH", data, 16) != (3, 183):
        parser.error("The APK requires an AArch64 ELF shared library")
    runtime, pinned, licenses = native_dependencies()
    native_pins = {input_key(path): digest for path, digest in pinned.items()}
    receipt_path = library.with_suffix(".json")
    built = json.loads(receipt_path.read_text()) if receipt_path.is_file() else {}
    receipt_matches = built.get("sha256") == hashlib.sha256(data).hexdigest()
    allowed, warning = x87_locals_decision(built, receipt_matches, args.allow_no_x87_locals)
    if warning:
        print(warning, file=sys.stderr)
    if not allowed:
        parser.error(warning)
    if not receipt_matches or built.get("native_dependencies") != native_pins:
        parser.error("Game library receipt does not match the current native audio/Vulkan driver bundle; rebuild it first")
    if built.get("launcher_native_headers") != launcher_native_inputs():
        parser.error("Game library receipt does not match the launcher's native headers; rebuild it first")
    out = args.output.resolve()
    out.parent.mkdir(parents=True, exist_ok=True)
    machine = json.loads(Path(os.environ.get("BS2_SIGNING_CONFIG", Path.home() / ".agents/skills/adapt-arm32-game/machine_config.json")).read_text())
    signing = machine["signer"]
    signer_dir = Path(signing["dir"])
    signer = tools / "lib/apksigner.jar"
    certificate = signer_dir / signing["cert"]
    key = signer_dir / signing["key"]
    for required in (signer, certificate, key):
        if not required.is_file():
            parser.error(f"Configured portable signing input is missing: {required}")
    certificate_sha = hashlib.sha256(ssl.PEM_cert_to_DER_cert(certificate.read_text())).hexdigest()
    if certificate_sha != signing["expected_cert_sha256"]:
        parser.error("Configured signing certificate SHA256 mismatch")
    ndk = Path(os.environ.get("ANDROID_NDK_HOME", sdk / "ndk/30.0.16248370"))
    strip = ndk / "toolchains/llvm/prebuilt/windows-x86_64/bin/llvm-strip.exe"
    shipped_library, library_receipt = stage_shipping_library(library, out.parent, strip)
    stage_root, remove_stage_root = stage_parent(out)
    with tempfile.TemporaryDirectory(prefix="bioshock2-apk-", dir=stage_root) as temporary:
        stage = Path(temporary)
        classes, dex, assets = stage / "classes", stage / "dex", stage / "assets"
        for directory in (classes, dex, assets):
            directory.mkdir()
        # W10 owns the BS2 shader cook. Never auto-generate with BS1 GUID/material rules.
        shaders = None
        if SHADERLIB.is_file():
            shader_receipt = json.loads(SHADERLIB.with_suffix(".json").read_text())
            if shader_receipt.get("sha256") != sha(SHADERLIB):
                raise ValueError("BS2 shader library differs from its manifest")
            shaders = shader_receipt
        warmup_sha = None
        if WARMUP.is_file():
            if shaders is None:
                raise ValueError("BS2 warmup seed requires the BS2 shader library")
            from build_shader_warmup import library_index, validate_seed
            library_key, _ = library_index(SHADERLIB)
            validate_seed(WARMUP.read_bytes(), library_key)
            warmup_sha = sha(WARMUP)
        build_git_id = apk_git_id()
        (assets / "bs2-apk-git-id.txt").write_text(build_git_id + "\n", encoding="ascii")
        native_profile = stage_native_profile_default(assets / "native-profile-default.ini")
        for original, asset in (("DefUser.ini", "native-profile-user.ini"), ("DefPerUser.ini", "native-profile-local-user.ini")):
            shutil.copy2(ROOT / "gamedata/gog/SP/Builds/Binaries" / original, assets / asset)
        installer, installer_receipt = gog_reader()
        native_settings = patch_native_settings.build()
        (assets / "native-menu").mkdir()
        shutil.copy2(patch_native_settings.OUTPUT, assets / "native-menu/pausePC.swf")
        (assets / "native-menu/pausePC.swf.source.sha256").write_text(patch_native_settings.SOURCE_SHA256 + "\n", encoding="ascii")
        native_minigames = native_plasminow = loading_indicator = native_hud = None
        textures = texture_converter()
        for name, source in (("THIRD_PARTY_NOTICES.md", ROOT / "THIRD_PARTY_NOTICES.md"),
                             ("GPL-3.0.txt", ROOT / "LICENSE"),
                             ("pcrecomp-license.txt", BASE_PORT / "reference/pcrecomp/LICENSE"),
                             ("x87-attribution.md", BASE_PORT / "reference/ut3/reference/homm5/x87-attribution/README.md")):
            if source.is_file():
                shutil.copy2(source, assets / name)
        native_licenses = assets / "native-licenses"
        native_licenses.mkdir()
        for source in licenses:
            shutil.copy2(source, native_licenses / source.name)
        shutil.copy2(BASE_PORT / "reference/astcenc/LICENSE.txt", native_licenses / "astcenc-LICENSE.txt")
        shutil.copy2(BASE_PORT / "reference/etcpak/LICENSE.txt", native_licenses / "etcpak-LICENSE.txt")
        if installer_receipt is not None:
            for source, name in gog_license_inputs():
                shutil.copy2(source, native_licenses / name)
        sys.path.insert(0, str(LAUNCHER / "tools"))
        import launcher as port_launcher
        prepared = port_launcher.prepare(ROOT / "android/port.json", ROOT / "android/app/AndroidManifest.xml", stage / "launcher")
        shutil.copytree(Path(prepared["assets"]) / "launcher", assets / "launcher")
        min_sdk = int(port_launcher.manifest_attribute(Path(prepared["manifest"]).read_text(encoding="utf-8"),
                                                       "android:minSdkVersion"))
        manifest_sha = sha(Path(prepared["manifest"]))
        probe = port_launcher.build_probe(stage / "probe", prepared["package"], api=min_sdk) if prepared["probe"] else None
        resources = stage / "resources.zip"
        run(tools / "aapt2.exe", "compile", "--dir", ROOT / "android/app/res", "-o", resources)
        run(tools / "aapt2.exe", "link", "-I", android, "--manifest", prepared["manifest"],
            "-A", assets, resources, "-o", stage / "base.apk")
        sources = sorted((ROOT / "android/app/src").rglob("*.java")) + explain_packed_archive(calm_fps_overlay(prepared["sources"], stage), stage)
        run(java / "javac.exe", "--release", "8", "-encoding", "UTF-8", "-cp", android, "-d", classes, *sources)
        run(java / "java.exe", "-cp", tools / "lib/d8.jar", "com.android.tools.r8.D8",
            "--lib", android, "--min-api", min_sdk, "--output", dex, *sorted(classes.rglob("*.class")))
        unsigned = stage / "unsigned.apk"
        shutil.copy2(stage / "base.apk", unsigned)
        with zipfile.ZipFile(unsigned, "a", zipfile.ZIP_DEFLATED) as apk:
            apk.write(dex / "classes.dex", "classes.dex")
            apk.write(shipped_library, "lib/arm64-v8a/libbioshock2.so",
                      compresslevel=SHIPPED_LIBRARY_COMPRESSLEVEL)
            for name, source in sorted(runtime.items()):
                apk.write(source, "lib/arm64-v8a/" + name)
            apk.write(TEXCONV, textures["library"])
            if installer_receipt is not None:
                apk.write(installer, installer_receipt["library"])
            # Stored: the renderer maps the library from the APK (AAsset_getBuffer) without a copy.
            if shaders is not None:
                shader_bytes = SHADERLIB.read_bytes()
                apk.writestr(SHADERLIB_ASSET, shader_bytes, compress_type=zipfile.ZIP_STORED)
                apk.writestr("assets/shaders/bs_shaderlib10.crc", shaderlib_receipt(shader_bytes),
                             compress_type=zipfile.ZIP_STORED)
                del shader_bytes
            if warmup_sha is not None:
                apk.write(WARMUP, WARMUP_ASSET, compresslevel=9)     # deflated: 1088-byte records that differ in a few bytes
            # Stored like the shader library, before align/sign, so AssetManager can stream each file.
            overlay_receipt = add_overlay_assets(apk, overlays)
            if probe is not None:
                apk.write(probe, "lib/arm64-v8a/" + probe.name)
            probe_sha = hashlib.sha256(probe.read_bytes()).hexdigest() if probe is not None else None
        run(tools / "zipalign.exe", "-f", "-P", "16", "4", unsigned, stage / "aligned.apk")
        unsigned.unlink()
        if shaders is not None:
            run(sys.executable, LAUNCHER / "tools/shader_apk.py", stage / "aligned.apk", "--asset", SHADERLIB_ASSET, SHADERLIB)
        run(java / "java.exe", "-jar", signer, "sign", "--key", key, "--cert", certificate,
            "--out", out, stage / "aligned.apk")
        run(java / "java.exe", "-jar", signer, "verify", "--verbose", out)
        run(tools / "zipalign.exe", "-c", "-P", "16", "4", out)
    if remove_stage_root:
        try:
            stage_root.rmdir()
        except OSError:
            pass
    with zipfile.ZipFile(out) as apk:
        if warmup_sha is not None and hashlib.sha256(apk.read(WARMUP_ASSET)).hexdigest() != warmup_sha:
            raise ValueError("Packaged BS2 warmup seed changed during build")
        name = "libvulkan_panfrost.so"
        if hashlib.sha256(apk.read(f"lib/arm64-v8a/{name}")).hexdigest() != pinned[runtime[name]]:
            raise ValueError(f"Packaged {name} differs from the pinned native bundle")
        russian_assets = [info.filename for info in apk.infolist()
                          if info.filename.startswith("assets/overlays/combined/")]
        if russian_assets:
            raise ValueError("Russian localization must come from game data, not APK assets")
        overlay_manifest = apk.read("assets/overlays/manifest.json")
        overlay_stamp = apk.read("assets/overlays/manifest.sha256").decode("ascii").strip()
        if hashlib.sha256(overlay_manifest).hexdigest() != overlay_stamp or overlay_stamp != overlay_receipt["manifest_sha256"]:
            raise ValueError("Packaged overlay manifest sha256 does not match its contents")
        compressed = [info.filename for info in apk.infolist()
                      if info.filename.startswith("assets/overlays/") and info.compress_type != zipfile.ZIP_STORED]
        if compressed:
            raise ValueError("Overlay assets must be stored uncompressed: " + ", ".join(compressed[:5]))
    if installer_receipt is not None and sha(installer) != installer_receipt["sha256"]:
        raise ValueError("GOG reader changed during APK packaging")
    if any(sha(path) != digest for path, digest in pinned.items()):
        raise ValueError("Native dependencies changed during APK packaging")
    if launcher_inputs != launcher_sources():
        raise ValueError("Launcher sources changed during APK packaging")
    if sha(library) != library_receipt["source_library_sha256"] or sha(shipped_library) != library_receipt["library_sha256"]:
        raise ValueError("Source or shipping library changed during APK packaging")
    receipt = {"apk": str(out), "sha256": sha(out),
               **library_receipt,
               "package": "org.bioshock2.port", "apk_git_id": build_git_id, "native_dependencies": native_pins,
               "renderers": ["gles", "vulkan", "vulkan-turnip", "vulkan-panvk"],
               "min_sdk": min_sdk,
               "renderer": "OpenGL ES 3.2 and Vulkan 1.1 or 1.0 with VK_KHR_maintenance1",
               "shader_library": shaders, "shader_warmup_sha256": warmup_sha,
               "texture_converter": textures, "gog_installer": installer_receipt, "audio": "OpenAL Soft and generic DirectSound/WinMM compatibility",
               "native_settings": native_settings,
               "native_minigames": native_minigames,
               "native_plasminow": native_plasminow,
               "loading_indicator": loading_indicator,
               "native_hud": native_hud,
               "native_profile": native_profile,
               "overlays": overlay_receipt,
               "launcher": {"package": prepared["package"], "commit": port_launcher.git_commit(LAUNCHER),
                            "source_hashes": launcher_inputs, "manifest_sha256": manifest_sha, "probe_sha256": probe_sha},
               "guest_diagnostics": "-DRECOMP_TRACE" in built["cflags"],
               "gameplay": "NOT YET VERIFIED"}
    out.with_suffix(".json").write_text(json.dumps(receipt, indent=2) + "\n")
    print(json.dumps(receipt, indent=2))


if __name__ == "__main__":
    main()
