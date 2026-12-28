"""Exercise the native WAV reader and the launcher-to-engine language mapping."""
from pathlib import Path
import importlib.util
import os
import struct
import subprocess
import sys
import tempfile
import wave
import zipfile

ROOT = Path(__file__).resolve().parents[1]


def test_movie_voice_pack():
    spec = importlib.util.spec_from_file_location("pack_movie_voices", ROOT / "tools/pack_movie_voices.py")
    pack = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(pack)
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        speech = folder / "wb_LambSpeech.WAV"
        with wave.open(str(speech), "wb") as stream:
            stream.setparams((1, 2, 44100, 0, "NONE", ""))
            stream.writeframes(bytes(44100 * 2))
        (folder / "unrelated.wav").write_bytes(b"ignored")
        for frames in (30, 60):
            with zipfile.ZipFile(folder / "game.zip", "w") as archive:
                archive.writestr("SP/Content/BinkMovies/WB_lambspeech.bik",
                                 struct.pack("<4s8I", b"BIKi", 28, frames, 0, 0, 0, 0, 30, 1))
            with zipfile.ZipFile(folder / "game.zip") as game:
                if frames == 30:
                    target = "SP/Content/BinkMovies/wb_lambspeech_rus.wav"
                    assert pack.collect(folder, game) == {target: speech}
                    output = folder / "voices.zip"
                    subprocess.run([sys.executable, "-B", pack.__file__, folder,
                                    folder / "game.zip", output], check=True)
                    with zipfile.ZipFile(output) as voices:
                        assert voices.namelist() == [target]
                        assert voices.getinfo(target).compress_type == zipfile.ZIP_STORED
                        assert voices.read(target) == speech.read_bytes()
                    continue
                try:
                    pack.collect(folder, game)
                except ValueError as error:
                    assert "duration" in str(error)
                else:
                    raise AssertionError("Mismatched audio accepted")


def test_movie_voice():
    source = (ROOT / "android/host/android_main.c").read_text(encoding="utf-8")
    begin = source.index("static int prepare_content_overlay(")
    end = source.index('snprintf(path, sizeof path, "%s/profile-arguments.txt"', begin)
    # Execute the real overlay setup up to the point where it needs game files.
    prefix = r'''
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define setenv(key, value, overwrite) _putenv_s(key, value)
#endif
static char game_dir[1024];
'''
    suffix = r'''
    return 0;
}
static void check(const char *text, const char *voice, const char *engine, const char *movie)
{
    assert(!setenv("PORT_OPTION_GAME_LANGUAGE", text, 1));
    assert(!setenv("PORT_OPTION_VOICE_LANGUAGE", voice, 1));
    assert(!prepare_content_overlay(NULL, 0));
    assert(!strcmp(getenv("PORT_OPTION_GAME_LANGUAGE"), engine));
    assert(!strcmp(getenv("PORT_OPTION_VOICE_LANGUAGE"), engine));
    assert(!strcmp(getenv("PORT_MOVIE_VOICE_LANGUAGE"), movie));
}
int main(void)
{
    check("rus", "rus",  "int", "rus");
    check("rus", "int",  "int", "int");
    check("rus", "same", "int", "rus");
    check("int", "same", "int", "int");
    check("deu", "rus",  "deu", "rus");
    check("int", "rus",  "int", "rus");
    return 0;
}
'''
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        language = folder / "language.c"
        language.write_text(prefix + source[begin:end] + suffix, encoding="utf-8")
        for src in (language, ROOT / "tests/test_bs2_movie_voice.c"):
            exe = folder / (src.stem + (".exe" if os.name == "nt" else ""))
            subprocess.run(["zig", "cc", "-std=gnu11", "-O2", src, "-o", exe], check=True)
            subprocess.run([exe], check=True, timeout=10)


if __name__ == "__main__":
    test_movie_voice_pack()
    test_movie_voice()
