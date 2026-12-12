"""Package the existing ARM64 build as a locally signed test APK on Windows."""

import os
from pathlib import Path
import secrets
import subprocess
import tempfile
from zipfile import ZIP_DEFLATED, ZIP_STORED, ZipFile


ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "build-android"
ANDROID = ROOT / "android"
SDL_JAVA = BUILD / "third-party/sdl3/SDL3-3.2.28/android-project/app/src/main/java"


def run(*args):
    subprocess.run([str(a) for a in args], check=True)


def package(tmp):
    jdk = Path(os.environ["JAVA_HOME"]) / "bin"
    sdk = (Path(os.environ["ANDROID_HOME"]) if os.getenv("ANDROID_HOME")
           else Path(os.environ["LOCALAPPDATA"]) / "Android/Sdk")
    tools = sdk / "build-tools/36.0.0"
    strip = sdk / "ndk/27.1.12297006/toolchains/llvm/prebuilt/windows-x86_64/bin/llvm-strip.exe"
    platform = sdk / "platforms/android-36/android.jar"
    java = jdk / "java.exe"
    signer = (java, "-jar", tools / "lib/apksigner.jar")

    sources = sorted(SDL_JAVA.rglob("*.java"))
    if not sources:
        raise SystemExit(f"Missing SDL Java sources under {SDL_JAVA}. Configure CMake first.")
    classes = tmp / "classes"
    classes.mkdir()
    run(jdk / "javac.exe", "-encoding", "UTF-8", "-source", "8", "-target", "8",
        "-classpath", platform, "-d", classes, ANDROID / "GameActivity.java", *sources)
    run(jdk / "jar.exe", "cf", tmp / "java.jar", "-C", classes, ".")
    run(java, "-cp", tools / "lib/d8.jar", "com.android.tools.r8.D8",
        "--release", "--min-api", "28", "--lib", platform, "--output", tmp, tmp / "java.jar")

    unsigned = tmp / "unsigned.apk"
    run(tools / "aapt2.exe", "compile", "--dir", ANDROID / "res", "-o", tmp / "res.zip")
    run(tools / "aapt2.exe", "link", "-o", unsigned, "-I", platform,
        "--manifest", ANDROID / "AndroidManifest.xml", tmp / "res.zip")
    with ZipFile(unsigned, "a", compression=ZIP_DEFLATED) as apk:
        apk.write(tmp / "classes.dex", "classes.dex")
        for lib in (BUILD / "libmain.so", BUILD / "sdl/libSDL3.so"):
            with lib.open("rb") as f:
                header = f.read(20)
            if header[:6] != b"\x7fELF\x02\x01" or int.from_bytes(header[18:20], "little") != 183:
                raise SystemExit(f"Expected a 64-bit ARM Android library at {lib}")
            run(strip, "--strip-unneeded", lib, "-o", tmp / lib.name)
            apk.write(tmp / lib.name, "lib/arm64-v8a/" + lib.name, ZIP_STORED)
        # Only include files that the runtime loads. Never copy the whole project.
        names = ["game.pxo", "russian.bin"]
        names.extend(f"{i}.mp3" if i <= 12 else f"{i}.wav" for i in range(1, 23))
        notices = ("Components", "Original", "SDL3", "Unicorn", "dr_mp3", "zlib")
        names.extend(f"licenses/{name}.txt" for name in notices)
        for name in names:
            mode = ZIP_STORED if name.endswith((".mp3", ".wav")) else ZIP_DEFLATED
            apk.write(ROOT / "assets" / name, "assets/" + name, mode)

    aligned = tmp / "aligned.apk"
    run(tools / "zipalign.exe", "-P", "16", "-f", "4", unsigned, aligned)
    # Keep the test identity local so rebuilds can update the same debug install.
    key = BUILD / "debug.p12"
    password = BUILD / "debug.pass"
    if not key.exists():
        password.write_text(secrets.token_hex(24), encoding="ascii")
        run(jdk / "keytool.exe", "-genkeypair", "-storetype", "PKCS12", "-keystore", key,
            "-storepass:file", password, "-alias", "local-debug", "-keyalg", "RSA",
            "-keysize", "2048", "-validity", "10000", "-dname", "CN=Local Android Debug")
    if not password.is_file():
        raise SystemExit("The matching build-android/debug.pass is missing.")
    signed = tmp / "signed.apk"
    run(*signer, "sign", "--ks", key, "--ks-pass", "file:" + str(password),
        "--ks-key-alias", "local-debug", "--out", signed, aligned)
    run(*signer, "verify", signed)
    run(tools / "zipalign.exe", "-P", "16", "-c", "4", signed)
    print(signed.replace(BUILD / "MusicWorldLG.apk"))


if __name__ == "__main__":
    if not os.getenv("JAVA_HOME"):
        raise SystemExit("Set JAVA_HOME to your JDK 17 directory.")
    if not BUILD.is_dir():
        raise SystemExit("Build the Android native libraries in build-android first.")
    with tempfile.TemporaryDirectory(dir=BUILD) as work:
        package(Path(work))
