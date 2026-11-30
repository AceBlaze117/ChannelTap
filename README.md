# ChannelTap

A free, open-source VST3 utility for Windows, macOS and Linux. Put it on any channel or bus: audio passes through
unchanged, and while it runs it either

- **records** the channel to a stereo WAV file (16-bit dithered, 24-bit, 32-bit integer, 32-bit float), or
- **plays** the channel on any audio output device.

| System | Download | State |
|---|---|---|
| Windows 10/11, 64-bit | `ChannelTap-win64.zip` | Used in Ableton Live 12 (version 1.0.0) |
| macOS 11 or later, Intel and Apple Silicon | `ChannelTap-macos-universal.zip` | **Beta**: not yet tried in a DAW |
| Linux x64 (built on Ubuntu 22.04) | `ChannelTap-linux-x64.zip` | **Beta**: not yet tried in a DAW |

Every build passes Steinberg's VST3 validator, pluginval at strictness 10 and the engine tests on GitHub. GitHub's
machines have no sound hardware (Linux tests a virtual device; macOS and Windows skip the device test there). Please
report what works and what does not, with your DAW, in Issues. VST3 only: hosts that need VST2, AU or AAX cannot load it.

## Install

Close your DAW, unzip, and copy the whole `ChannelTap.vst3` to:

- **Windows:** `C:\Program Files\Common Files\VST3\` (Windows asks for administrator permission)
- **macOS:** `/Library/Audio/Plug-Ins/VST3/` or `~/Library/Audio/Plug-Ins/VST3/`
- **Linux:** `~/.vst3/`

Then rescan plugins in your DAW. In Ableton Live: Settings > Plug-Ins > turn on the VST3 system folders.

The downloads are not signed by a registered developer. Windows may warn about them. macOS blocks them until you
allow the plugin: open System Settings > Privacy & Security and choose "Open Anyway" after the first attempt, or run
`xattr -dr com.apple.quarantine <path to ChannelTap.vst3>` if you trust this download.

On Linux the Browse button needs `zenity` or `kdialog` (most desktops have one).

Uninstall: delete `ChannelTap.vst3` from that folder.

## Use

- **WAV file:** Browse to choose a name, pick the bit depth, press Start, press Stop. Existing files are never
  overwritten: the next take becomes `name_002.wav`, `name_003.wav`, ...
- **Audio device:** pick a device and buffer, press Start. A bigger buffer is safer, a smaller one has less delay.
  Nothing is played to the device during an offline export.
- Settings are saved in the project. It never starts by itself when a project opens. A device saved on one
  computer shows as not connected on another.
- It records exactly what reaches its slot, so place it last to catch the other effects.
- Changing the sample rate while running stops it.
- Files over 4 GB become RF64, which some old programs cannot read.

## Build

Needs CMake 3.25 and git; CMake downloads the VST3 SDK 3.8.1. Use a short path on Windows, such as `C:\src`.

    cmake -S . -B b -G "Visual Studio 17 2022" -A x64      # Windows
    cmake -S . -B b -G Xcode -DSMTG_CODE_SIGN_IDENTITY_MAC=-   # macOS
    cmake -S . -B b -DCMAKE_BUILD_TYPE=Release             # Linux; packages are listed in .github/workflows/build.yml
    cmake --build b --config Release --target ChannelTap engine_test validator

The plugin ends up in `b/VST3/Release`. Tests: `validator <plugin>` and `engine_test <empty folder> [nodevice | huge]`.
Without an option the engine test also plays silence on the default device; `huge` writes a file over 4 GB.

Release: push a tag such as `v1.1.0`; GitHub Actions builds, tests and publishes the zips.

## License

Copyright (C) 2026 AceBlaze117. GPL-3.0-or-later, see [LICENSE](LICENSE). It uses Steinberg's VST3 SDK and VSTGUI, and
miniaudio on macOS and Linux, see [THIRD-PARTY.txt](THIRD-PARTY.txt).

ChannelTap is an independent program written from scratch. It is not affiliated with Voxengo, Steinberg or Ableton.
VST is a trademark of Steinberg Media Technologies GmbH.
