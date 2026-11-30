# ChannelTap

A free, open-source 64-bit VST3 utility for Windows. Put it on any channel or bus: audio passes through unchanged,
and while it runs it either

- **records** the channel to a stereo WAV file (16-bit dithered, 24-bit, 32-bit integer, 32-bit float), or
- **plays** the channel on any Windows playback device (WASAPI shared mode).

## Install

1. Download `ChannelTap-win64.zip` from the Releases page and unzip it. Close your DAW.
2. Copy the whole `ChannelTap.vst3` folder to `C:\Program Files\Common Files\VST3\`
   (Windows asks for administrator permission). Copy the folder, not just the file inside it.
3. Start your DAW and rescan plugins. In Ableton Live: Settings > Plug-Ins > "Use VST3 Plug-In System Folders".

The download is not code-signed, so Windows may warn about it. Uninstall: delete that folder.

## Use

- **WAV file:** Browse to choose a name, pick the bit depth, press Start, press Stop. Existing files are never
  overwritten: the next take becomes `name_002.wav`, `name_003.wav`, ...
- **Windows device:** pick a device and buffer, press Start. A bigger buffer is safer, a smaller one has less delay.
  Nothing is played to the device during an offline export.
- Settings are saved in the project. It never starts by itself when a project opens.
- It records exactly what reaches its slot, so place it last to catch the other effects.
- Changing the sample rate while running stops it.
- Files over 4 GB become RF64, which some old programs cannot read.

## Status

Used in Ableton Live 12 on Windows 11 (both modes). It passes Steinberg's VST3 validator. Other hosts, very long
sessions and high-DPI scaling have had little or no testing; reports are welcome in Issues.

## Build

Needs Visual Studio 2022 with C++, a Windows SDK and CMake, plus git. CMake downloads the MIT-licensed VST3 SDK.
Clone into a short path such as `C:\src`, because the SDK has long file names.

    cmake -S . -B b -G "Visual Studio 17 2022" -A x64
    cmake --build b --config Release --target ChannelTap engine_test validator

The plugin ends up in `b\VST3\Release`. Tests (the last one writes to an empty folder you name; without `nodevice`
it also plays silence on the default device; `huge` instead writes a file over 4 GB):

    b\bin\Release\validator.exe b\VST3\Release\ChannelTap.vst3
    b\bin\Release\engine_test.exe <empty folder> nodevice

Release: push a tag such as `v1.0.0`; GitHub Actions builds, tests and publishes the zip.

## License

Copyright (C) 2026 AceBlaze117. GPL-3.0-or-later, see [LICENSE](LICENSE). It uses Steinberg's VST3 SDK, see [THIRD-PARTY.txt](THIRD-PARTY.txt).

ChannelTap is an independent program written from scratch. It is not affiliated with Voxengo, Steinberg or Ableton.
VST is a trademark of Steinberg Media Technologies GmbH.
