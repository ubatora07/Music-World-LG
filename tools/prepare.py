"""Get the pinned source archives and extract only game data from the release APK."""
import argparse
import hashlib
from pathlib import Path
from urllib.request import urlopen
from zipfile import ZipFile

ROOT = Path(__file__).resolve().parents[1]
APK = "https://github.com/ubatora07/Music-World-LG/releases/download/v1.0.1/MusicWorldLG-1.0.1.apk"
APK_SHA256 = "440b686155cfd16f4964612357be900c21a5e6e6cd1d8c1386e96b4ad4fc8624"
SOURCES = {
    "sdl3": (
        "https://www.libsdl.org/release/SDL3-3.2.28.tar.gz",
        "1330671214d146f8aeb1ed399fc3e081873cdb38b5189d1f8bb6ab15bbc04211",
    ),
    "unicorn": (
        "https://codeload.github.com/unicorn-engine/unicorn/tar.gz/refs/tags/2.1.4",
        "ea8863f095a0136388694e5a6063afd9bb7650e30243dd6251af59c5ce5601f4",
    ),
    "zlib": (
        "https://codeload.github.com/madler/zlib/tar.gz/refs/tags/v1.3.1",
        "17e88863f3600672ab49182f217281b6fc4d3c762bde361935e436a95214d05c",
    ),
}


def fetch(url, target, digest):
    if target.is_file() and hashlib.sha256(target.read_bytes()).hexdigest() == digest:
        return
    print(f"Downloading {target.name}", flush=True)
    with urlopen(url, timeout=90) as response:
        data = response.read()
    if hashlib.sha256(data).hexdigest() != digest:
        raise SystemExit(f"Unexpected SHA-256 for {url}")
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_bytes(data)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--apk", type=Path, help="Local copy of the v1.0.1 release APK")
    args = parser.parse_args()
    for name, (url, digest) in SOURCES.items():
        fetch(url, ROOT / "vendor" / f"{name}.tar.gz", digest)
    apk = args.apk or ROOT / "build-cache" / "MusicWorldLG-1.0.1.apk"
    if args.apk is None:
        fetch(APK, apk, APK_SHA256)
    if hashlib.sha256(apk.read_bytes()).hexdigest() != APK_SHA256:
        raise SystemExit("Expected the unmodified APK from the v1.0.1 release.")
    names = ["game.pxo", "russian.bin"]
    names += [f"{i}.mp3" for i in range(1, 13)]
    names += [f"{i}.wav" for i in range(13, 23)]
    notices = ("Components", "Original", "SDL3", "Unicorn", "dr_mp3", "zlib")
    names.extend(f"licenses/{name}.txt" for name in notices)
    (ROOT / "assets/licenses").mkdir(parents=True, exist_ok=True)
    with ZipFile(apk) as package:
        for name in names:
            data = package.read("assets/" + name)
            path = ROOT / "assets" / name
            if not path.exists() or path.read_bytes() != data:
                path.write_bytes(data)
    print("Game data and dependency archives ready.")


if __name__ == "__main__":
    main()
