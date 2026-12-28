"""Use the real ZMI1 reader and Bink source selector with an isolated guest path."""
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import zipfile

HOST = Path(__file__).resolve().parents[1] / "android/host"


def test_movie_voice_zip():
    source = (HOST / "files.c").read_text(encoding="utf-8")
    prefix = r'''
#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "bioshock_movie_voice.h"
#include "zipmount.h"
#ifdef _WIN32
#include <io.h>
#define fcntl(fd,cmd,arg) _dup(fd)
#define O_CLOEXEC O_BINARY
#define O_NONBLOCK 0
#define O_NOFOLLOW 0
#define setenv(key,val,overwrite) _putenv_s(key,val)
#endif
#define WIN_MAX_PATH 260
#define void_log(...) ((void)0)
#define add_mount(...) ((void)0)
#define mkdirs(...) ((void)0)
int void_obb_stat(const char *path, struct stat *st) { return -1; }
static zm_mount *game_zip, *voices_zip;
static char game_root[1024], data_root[1024];
static const char *guest_movie;
#define MEM8(a) guest_movie[(a)-1]
#define void_vm_readable(a,n) ((a) <= strlen(guest_movie)+1)
static int movie_voice_read(const obb_file *file, uint64_t offset, void *target, size_t size)
{
    if (offset > file->size || size > file->size - offset) return 0;
    return lseek(file->fd, file->bias + offset, SEEK_SET) == file->bias + offset &&
           read(file->fd, target, size) == size;
}
static int game_asset_source(const char *path, obb_file *file)
{
    return !strcmp(path, "C:\\Games\\BioShock2\\SP\\Content\\BinkMovies\\game_rus.wav");
}
'''
    suffix = r'''
int main(void)
{
    int archive = open("voices.zip", O_RDONLY | O_CLOEXEC);
    char fd[32];
    assert(archive >= 0);
    assert(!setenv("PORT_MOUNT_GAME", "", 1));
    snprintf(fd, sizeof fd, "%d", archive);
    assert(!setenv("PORT_MOUNT_FD_VOICES", fd, 1));
    assert(!setenv("PORT_MOUNT_VOICES", "voices.zmi", 1));
    assert(void_files_init(".", ".") && voices_zip);
    obb_file out;
    guest_movie = "C:/Games/BioShock2/SP/Content/BinkMovies/Wb_LambSpeech.BIK";
    assert(!setenv("PORT_MOVIE_VOICE_LANGUAGE", "int", 1));
    assert(!void_bs2_movie_voice_source(1, &out));
    assert(!setenv("PORT_MOVIE_VOICE_LANGUAGE", "rus", 1));
    for (int i = 0; i < 2; ++i) {
        assert(void_bs2_movie_voice_source(1, &out));
        assert(out.fd >= 0 && out.fd != archive && out.bias > 30 && out.size == 88244);
        movie_voice voice;
        int16_t pcm[2];
        assert(movie_voice_init(&voice, out, 30, 30, 1));
        assert(movie_voice_fill(&voice, 1, pcm, 1, 2) && pcm[0] == 123 && pcm[1] == 123);
        assert(!close(out.fd));
    }
    guest_movie = "other.bik";
    assert(!void_bs2_movie_voice_source(1, &out));
    guest_movie = "compressed.bik";
    assert(!void_bs2_movie_voice_source(1, &out));
    guest_movie = "Game.bik";
    assert(void_bs2_movie_voice_source(1, &out));
    zm_close(voices_zip);
    assert(!close(archive));
    assert(!setenv("PORT_MOUNT_VOICES", "missing.zmi", 1));
    assert(void_files_init(".", ".") && !voices_zip);
    guest_movie = "wb_lambspeech.bik";
    assert(void_bs2_movie_voice_source(1, &out) && !out.bias && out.size == 7);
    assert(!close(out.fd));
    puts("PASS: Bink archive priority, entry offset, descriptor lifetime and fallback");
    return 0;
}
'''
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        path = folder / "voices.zip"
        leaf = "wb_lambspeech_rus.wav"
        (folder / "BinkMovies").mkdir()
        (folder / "BinkMovies" / leaf).write_bytes(b"profile")
        with zipfile.ZipFile(path, "w") as archive:
            archive.writestr("Wrong/BinkMovies/other_rus.wav", bytes(64))
            wav = struct.pack("<4sI8sIHHIIHH4sI", b"RIFF", 88236, b"WAVEfmt ", 16, 1, 1,
                              44100, 88200, 2, 16, b"data", 88200) + struct.pack("<h", 123) * 44100
            archive.writestr("SP/Content/BinkMovies/" + leaf, wav)
            archive.writestr("SP/Content/BinkMovies/compRESSED_rus.wav", bytes(64), zipfile.ZIP_DEFLATED)
        index = bytearray(struct.pack("<4sIQ32x", b"ZMI1", 3, path.stat().st_size))
        for info in archive.infolist():
            name = info.filename.encode()
            offset = info.header_offset + 30 + len(name) + len(info.extra)
            index += struct.pack("<QQIIQH", offset, info.file_size, info.CRC, bool(info.compress_type), 0, len(name)) + name
        (folder / "voices.zmi").write_bytes(index)
        test = folder / "voices.c"
        test.write_text(prefix + source[source.index("int void_files_init("):source.index("/* Normalize a Windows path")] +
                        source[source.index("static int bink_basename("):source.index("static int copy_bink_segment(")] +
                        source[source.index("static int movie_voice_from_zip("):source.index("static int bulk_file(")] +
                        suffix, encoding="utf-8")
        exe = folder / ("voices.exe" if os.name == "nt" else "voices")
        subprocess.run(["zig", "cc", "-std=gnu11", "-O2", "-I", HOST, test, HOST / "zipmount.c", "-o", exe], check=True)
        subprocess.run([exe], cwd=folder, check=True, timeout=10)


if __name__ == "__main__":
    test_movie_voice_zip()
