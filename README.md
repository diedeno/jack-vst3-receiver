[![License: GPL v3](https://img.shields.io/badge/License-GPL%20v3-blue.svg)](https://www.gnu.org/licenses/gpl-3.0.en.html)

# PipeWire Audio In — MuseScore JACK/VST3 Bridge

A VST3 plugin for **MuseScore Studio 4** that receives stereo audio from PipeWire/JACK and injects it into MuseScore's mixer, so you can route an external synth, DAW, or hardware instrument back into a MuseScore score.

Built with [DPF](https://github.com/DISTRHO/DPF).

---

## What it does

- Opens a JACK client (`MuseScore-Audio-In`) and registers a stereo input pair.
- Receives audio on that pair and exposes it to MuseScore as a stereo VST3 instrument output.
- Keeps its JACK ports and connections alive across transport stop/play, so you don't have to reconnect after every pause.
---

## Requirements

- Linux with PipeWire (JACK compatibility layer enabled) or a real JACK server.
- MuseScore Studio 4.x (VST3 support).
- JACK development headers to build: `libjack-jackd2-dev` (Debian/Ubuntu) or `jack-devel` (Fedora).

---

## Building

### Local build

1. Clone this repository and fetch DPF as a subdirectory:

       git clone https://github.com/diedeno/jack-vst3-receiver.git
       cd jack-vst3-receiver
       git clone --depth 1 --recursive https://github.com/DISTRHO/DPF.git DPF

2. **Patch DPF** to remove the spurious VST3 assertion that MuseScore triggers (see [The DPF patch](#the-dpf-patch) below):

       sed -i 's/DISTRHO_SAFE_ASSERT_RETURN(outparamsptr != nullptr,);/\/* patched *\//' \
           DPF/distrho/src/DistrhoPluginVST3.cpp

3. Install build dependencies (Debian/Ubuntu):

       sudo apt-get install build-essential pkg-config \
           libjack-jackd2-dev libdbus-1-dev \
           libx11-dev libxcursor-dev libxext-dev libxrandr-dev \
           libgl1-mesa-dev libglu1-mesa-dev

4. Build:

       cd plugin
       make

   The VST3 bundle is written to `bin/PipeWireAudioIn.vst3` at the repository root.

---

## The DPF patch

MuseScore calls the VST3 `process()` function without an output-parameter array. DPF's VST3 wrapper asserts that this array is non-null:

    DISTRHO_SAFE_ASSERT_RETURN(outparamsptr != nullptr,);

For a plugin with zero parameters — like this one — the check is meaningless, but the assert fires on every process call, floods the log, and eventually kills the plugin. Building with `-DDISTRHO_DEBUG=0` does **not** remove it, because `DISTRHO_SAFE_ASSERT_RETURN` is not gated on that flag in current DPF. The only fix is to patch the line out, which the build instructions and the CI workflow both do.

The patch is applied to a **local clone of DPF**, not to DPF upstream. If you update DPF, re-apply it.

---

## License

GPLv3.
