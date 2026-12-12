# Building Music World LG

Run the commands from the project root in PowerShell on Windows. Both targets use CMake 3.24 or later, Ninja, Git for Windows and Python 3.9 or later.

## Game data

```powershell
python tools/prepare.py
```

This downloads the SDL3, Unicorn and zlib source archives and the v1.0.1 APK. It verifies their SHA-256 hashes and extracts the original game, localization and sound files from the APK. Both targets use the same data.

If you already have the release APK, use `python tools/prepare.py --apk path\to\MusicWorldLG-1.0.1.apk` instead.

## Windows x64

Use the x86_64 UCRT build of LLVM-MinGW. Pass the directory containing its `bin` folder.

```powershell
.\build.ps1 -Toolchain D:\llvm-mingw
```

The executable is `build\Music World LG C++.exe`. To build and run the [replay tests](tests/README.md), use the following commands.

```powershell
.\build.ps1 -Toolchain D:\llvm-mingw -QA
.\build\replay.exe assets/game.pxo tests all 10 build/results
```

## Android ARM64

Install JDK 17, Android SDK Platform 36, Build Tools 36.0.0 and NDK 27.1.12297006. Set `JAVA_HOME` to the JDK folder. Set `ANDROID_HOME` if the SDK is outside `%LOCALAPPDATA%\Android\Sdk`.

```powershell
.\build-android.ps1
```

The APK is `build-android\MusicWorldLG.apk`. The first build creates a local signing key in `build-android`. Keep it private. Builds signed with this key can update each other. They cannot replace the published APK in place.
