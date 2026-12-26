# iRigen

A multi-effect VST3 plugin for vocals, melodies and samples.

> Early version (0.6). It has not been compiled or tested in a DAW yet.

## Features
- **Seven effects:** Color, Drive, Crush, Wide, Motion, Echo (1/8, tempo-synced) and Space
- **Performance pads:** Radio, Underwater, Stutter (tempo-synced) and Tape Stop
- **Interactive planet:** drag left/right for Echo, up/down for Space
- **Factory presets:** Wide Vocal, Broken Radio, Ghost Adlib, Worn Sample, Cloud
- **User presets:** type a name and press *Save preset*
- **Themes:** Violet, Ice, Ember, Acid
- Resizable window and DAW automation for effects and pads

## Build (Windows)
**With GitHub Actions**
1. Push these files to a GitHub repository, including the `.github` folder.
2. Open **Actions** and wait for *Build Windows* to finish.
3. Download the `iRigen-VST3` artifact.

**Locally** (CMake 3.22+, Visual Studio 2022 with C++, Git, internet connection)

    cmake -B build
    cmake --build build --config Release

JUCE and the Titan One font are downloaded during setup.

## Install
Copy `iRigen.vst3` to `C:\Program Files\Common Files\VST3`, then rescan plugins in your DAW.

## Use in FL Studio
- Load iRigen in an effect slot of a mixer insert or bus. It processes all audio on that track.
- To feed a bus, select the source tracks, right-click the send arrow of the bus
  and choose **Route to this track only**.
- **Type a value:** right-click a knob.
- **Automate:** move a control, then use **Tools > Last tweaked > Create automation clip**.

## Presets location
`%APPDATA%\iRigen\Presets`

## License
See [LICENSE](LICENSE). Copyright (c) 2026 ymMatyy.
