# JAGE Hub

JAGE Hub installs and updates the [JAGE game engine](https://github.com/jage-engine/jage-engine), keeps several engine versions side by side and opens each project in the version it was made with. It runs on macOS, Windows and Linux, as a desktop app and on the command line.

The Hub is written in C++23 and draws its window with the engine's UI toolkit, without a web view. It is developed by SilentFuture and licensed under the Apache License, version 2.0.

## Features

- **Engine versions.** Install, update and remove engine versions. Downloads are verified against a signed index.
- **Projects.** A project records its engine version. The Hub installs that version if it is missing and opens the editor.
- **New projects.** Create a project from a template.
- **Packages and platforms.** See which packages a project uses, which updates are available and which tools a target platform still needs.
- **Documentation.** Open the guides and the manual of the installed engine version.
- **Command line.** `jage-hub` offers the same functions in a terminal, with JSON output for scripts.

## Install it

**The first release of the Hub is in the making.** Until it is here, get the engine itself from [its own releases](https://github.com/jage-engine/jage-engine/releases/latest).

Download the file for your system from [jage.io](https://jage.io/download) or from the releases of this repository. Then compare its checksum. The right one stands beside the download and in `SHA256SUMS` of the release. Type in a terminal, in the folder of the download:

| System | Command |
|---|---|
| Windows, PowerShell | `Get-FileHash .\JAGE-Hub-Setup-<version>.exe` |
| Mac | `shasum -a 256 JAGE-Hub-<version>.dmg` |
| Linux | `sha256sum JAGE-Hub-<version>-linux.tar.xz` |

If it shows other characters, the file is damaged or not ours. Delete it and download it again.

**Mac with an Apple chip, macOS 15 or newer.** Open the disk image and drag JAGE Hub onto Applications. Apple has checked the app. macOS asks once whether you want to open it. Choose Open, then Install.

**Windows.** Start the setup program. It is not code-signed, so Windows shows "Windows protected your PC". Choose "More info", then "Run anyway", then Install. It asks for no administrator password and installs for you alone. If Smart App Control is on, Windows does not start the file.

**Linux.** Unpack `JAGE-Hub-<version>-linux.tar.xz` where you like, open the folder `JAGE-Hub` and start the program `JAGE-Hub` in it. The file is not signed either. It needs no root and installs nothing by itself. You need a graphics card with a Vulkan driver and a desktop with X11 or Xwayland.

For a machine you use in a terminal there is one file that installs: `sh JAGE-Hub-<version>-linux-x86_64.sh`. After that, `jage-hub --help` shows the commands.

## Updates

On a Mac and on Linux the Hub brings itself up to date. On Windows it tells you about a new version and opens the page where you get the next setup program.

The Hub loads engines and its own updates from the releases of this repository and of the engine's on GitHub. It reads a signed list there, compares every file with the checksum the list names, and sends no account and no token.

## Build from source

You need Git, CMake 4, Ninja, Python 3 and a C++ compiler: Xcode 27 on a Mac, Visual Studio with clang-cl on Windows, Clang on Linux. The first configure downloads the engine release that `engine-release` names and the libraries it uses, so it needs a network connection. You need nothing else from us.

Get the source with `git clone` and its whole history, because the Hub reads its version from the tags. For a zip from the web page or a shallow clone, add `-DJAGE_HUB_VERSION=<version>`.

On a Mac:

```sh
cmake --preset macos-clang
cmake --build --preset macos-clang
ctest --preset macos-clang
./build/macos-clang/bin/jage-hub
```

On Linux, take `linux-clang` instead of `macos-clang`. On Windows, open the x64 developer prompt of Visual Studio and take `windows-clangcl`; the window is `build\windows-clangcl\bin\JAGE Hub.exe`.

The tests `hub.window` and `hub.instance` draw, so they need a graphics card. Leave them out with `-E "^hub\.(window|instance)$"`.

### What a Hub you built yourself does not do

- **It is unsigned.** Windows and macOS do not know who made it.
- **It does not update itself.** Our key signs our updates, and your build does not trust it. Build again when you want a newer one.
- **It does not take our engine packages by itself.** Give the configure our public key, the line `public` of [tools/release-identity.txt](tools/release-identity.txt), with `-DJAGE_EXPORT_PUBLIC_KEY=<key>`. The tests need a build without it.

[How JAGE Hub works](docs/development.md) describes the parts of the program, its commands, its tests and the release.

## Support and contributing

- Found a bug or missing a feature? Open an issue. The form asks for what we need to reproduce it.
- Want to change the Hub? Pull requests are open to invited contributors only. [CONTRIBUTING.md](CONTRIBUTING.md) says how to suggest a change and how to become a contributor.
- Found a security vulnerability? Please do not open an issue. [SECURITY.md](SECURITY.md) says how to report it.
- Anything else: support@jage.io

## License

JAGE Hub is licensed under the [Apache License, version 2.0](LICENSE). You may use it, change it and pass it on.

Apache-2.0 excludes the JAGE and SilentFuture names and the JAGE logo files, including the mark in the window and the app icon. Please do not name a changed Hub JAGE.

The libraries and fonts inside the Hub keep their own terms. A packed Hub carries them in `THIRD_PARTY_NOTICES.txt`, and [docs/licensing/credits.md](docs/licensing/credits.md) names them.
