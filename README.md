# Live editor

**Now being built as an OBS plugin: see [obs-plugin](obs-plugin/).** The standalone
app below is kept for reference.

A Windows app that sits between two cameras (webcam + phone) and OBS, holds
the picture back by a broadcast delay, and lets you cut between cameras inside
that delay. See the v1 plan: https://claude.ai/artifact/3qriyf9YD1hi9eXhccEGmR

## Status: milestone 1, "proof of plumbing"

- Shows both cameras side by side in a preview window.
- Sends one camera (plus the default microphone) to OBS over SRT on this PC.
- Prints the frame rate every 10 seconds and writes a log to `logs/`.

## Build tools (Windows)

1. Visual Studio 2022 Build Tools with "Desktop development with C++"
2. Rust (rustup, MSVC toolchain)
3. GStreamer for MSVC 64-bit, runtime and development packages
   (gstreamer.freedesktop.org/download). Its `bin` folder must be on PATH and
   `PKG_CONFIG_PATH` must point at its `lib\pkgconfig` folder.

Then: `cargo build --release`

## Running

    live-editor --list               # show camera names
    live-editor                      # webcam + DroidCam, webcam goes to OBS
    live-editor --on-air phone       # send the phone instead
    live-editor --test               # test patterns, no cameras needed
    live-editor --help               # all options

## OBS setup

1. Sources > + > Media Source > name it "Live editor".
2. Untick "Local File".
3. Input: `srt://127.0.0.1:9000`
4. Input format: `mpegts`
5. Tick "Restart playback when source becomes active". Leave "Use hardware decoding when available" on.

## Milestone 1 test

Run the app, add the OBS source, and watch for 30 minutes. Pass = no freezes,
stutters or audio dropouts in OBS, and the app keeps printing about 30 fps.

## Code layout

- `src/sources.rs` – camera sources. Each camera is a pluggable `Source`; a
  remote phone over SRT (v2) is a new variant here.
- `src/output.rs` – H.264 (NVIDIA NVENC, CPU fallback) + AAC in MPEG-TS over SRT.
- `src/main.rs` – picks cameras, wires the pipeline, preview window, logging.
