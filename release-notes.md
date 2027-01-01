# JAGE Hub 0.2.0

JAGE Hub installs the JAGE engine, keeps it up to date and opens your projects. This is its first public version.

| Your computer | File |
|---|---|
| Mac with an Apple chip, macOS 15 or newer | `JAGE-Hub-0.2.0.dmg` |
| Windows PC, 64 bit | `JAGE-Hub-Setup-0.2.0.exe` |
| Linux PC, 64 bit | `JAGE-Hub-0.2.0-linux.tar.xz` |
| Linux in a terminal | `JAGE-Hub-0.2.0-linux-x86_64.sh` |

## Install it

**1. Compare the checksum.** `SHA256SUMS` in the list below names the right one for each file. In a terminal in the folder of your download, type:

- Windows, PowerShell: `Get-FileHash .\JAGE-Hub-Setup-0.2.0.exe`
- Linux: `sha256sum JAGE-Hub-0.2.0-linux.tar.xz`
- Mac: `shasum -a 256 JAGE-Hub-0.2.0.dmg`

If it shows other characters, the file is damaged or not ours. Delete it and download it again.

**2. Start it.**

- **Windows.** The setup program has no publisher's signature, so Windows shows "Windows protected your PC". Choose "More info", then "Run anyway". It asks for no administrator password and installs for you alone. If Smart App Control is on, Windows does not start the file.
- **Mac.** Open the image and drag "JAGE Hub" onto "Applications". Apple has checked the app. Choose "Open" when macOS asks.
- **Linux.** Unpack the file, open the folder "JAGE-Hub" and start the program "JAGE-Hub" in it. The file has no signature either. In a terminal, `sh JAGE-Hub-0.2.0-linux-x86_64.sh` installs the Hub instead, and `jage-hub --help` shows its commands.

## Updates

On a Mac and on Linux the Hub can bring itself up to date. On Windows it tells you about a new version and opens the page where you get the new setup program.
