"""Package the optional PCM tracks from the owner's PC localization.

Run on the directory with the extracted WAV files. The add-on uses the
same paths and uncompressed ZIP entries as the v2 game data.
"""
import argparse
from pathlib import Path
import re
import struct
import wave
import zipfile


def collect(source: Path, game: zipfile.ZipFile) -> dict[str, Path]:
    names = {name.casefold(): name for name in game.namelist()}
    tracks = {}
    for path in sorted(source.rglob("*")):
        if not path.is_file() or path.suffix.casefold() != ".wav":
            continue
        stem = path.stem.casefold()
        name = names.get(f"sp/content/binkmovies/{stem}.bik")
        if not name or not re.fullmatch(r"[a-z0-9_-]{1,100}", stem):
            continue
        target = f"SP/Content/BinkMovies/{stem}_rus.wav"
        if target in tracks:
            raise ValueError(f"Duplicate movie audio for {name}")
        with game.open(name) as movie:
            magic, _, frames, _, _, _, _, numerator, denominator = struct.unpack("<4s8I", movie.read(36))
        if magic[:3] != b"BIK" or not frames or not numerator or not denominator:
            raise ValueError(f"Invalid Bink header in {name}")
        with wave.open(str(path), "rb") as wav:
            if wav.getnchannels() not in (1, 2) or wav.getsampwidth() != 2 or wav.getframerate() != 44100:
                raise ValueError(f"Expected 44100 Hz 16-bit mono or stereo PCM in {path}")
            if abs(wav.getnframes() / wav.getframerate() - frames * denominator / numerator) > 0.25:
                raise ValueError(f"Audio duration differs from {name} by over 250 ms")
            wav.setpos(wav.getnframes() - 1)
            if len(wav.readframes(1)) != 2 * wav.getnchannels():
                raise ValueError(f"Incomplete WAV in {path}")
        tracks[target] = path
    if not tracks:
        raise ValueError("No matching movie audio")
    return tracks


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="directory of extracted WAVs (searched recursively)")
    parser.add_argument("game", type=Path, help="game-data ZIP with SP/Content/BinkMovies/*.bik")
    parser.add_argument("output", type=Path, help="new add-on ZIP with SP/Content/BinkMovies/*.wav")
    args = parser.parse_args()
    with zipfile.ZipFile(args.game) as game:
        tracks = collect(args.source, game)
    with zipfile.ZipFile(args.output, "x") as archive:
        for name, path in sorted(tracks.items()):
            archive.writestr(zipfile.ZipInfo(name), path.read_bytes(), compress_type=zipfile.ZIP_STORED)
    print(f"{len(tracks)} tracks in {args.output}")


if __name__ == "__main__":
    main()
