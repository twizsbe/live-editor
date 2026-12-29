# OBS timeline plugin

Edit a live stream a few minutes behind live, inside OBS. Sketch and reasoning:
https://claude.ai/artifact/X4e2Y63afKsriAkj3cXifd

## Status

Works in OBS 33.0.3: the Timeline panel, delay, cuts, fades, looping song and
dropped sounds. Built and tested on Linux and Windows with fake cameras. Not
tried yet with real cameras, at 1080p, or with the NVIDIA encoder.

Needs OBS 33. On OBS 30 the off-air scenes are recorded without sound.

## Using it

- Tick the scenes to record, set the delay, press Start timeline. Viewers see
  black until the delay has filled up, so start it before going live.
- The red line is what viewers see now. It stays put; the blocks slide left
  towards it.
- Click a scene in OBS as usual. Viewers stay on the timeline, and the click
  becomes a cut on it.
- To change what already happened: pick a scene in the panel and drag across the
  part it should cover. Drag block edges to move a cut, right-click to remove it.
- Drop songs and sound files on the audio row. Cuts don't affect them.
- Mic and desktop audio from OBS's global settings are delayed too. OBS's audio
  settings are not changed.
- OBS's preview shows the delayed picture. Studio Mode shows live next to it;
  there, the Transition button makes the cut, not the click.
- Pressing Stop while streaming jumps viewers to live.

## How it works

    scene -> tap -> own OBS video feed -> encoder -> memory -> decoder -> delayed picture
               \-> sound ----------------------------> memory -> mixer

- `src/edl.*`: the edit list, which scene is on air at each moment. Pure logic.
- `src/pcm-ring.hpp`: sound history, sample-exact. Pure logic.
- `src/track.*`: records one scene and plays it back late.
- `src/live-sound.*`: records all sound and blanks it in what OBS sends live.
- `src/music.*`, `src/clips.*`: the looping song and the dropped sounds. They
  never hear about cuts.
- `src/engine.*`: the mixer, the transitions, and the "Timeline" source, which
  sits on OBS's top output channel and covers the live scene.
- `src/dock.*`: the panel.

Every scene is decoded all the time, not only the one on air, so a cut is
instant. An edit must land at least 0.5 s before its moment goes out.

## Install on Windows

Copy the `obs-timeline` folder from the "Windows plugin" workflow's
`obs-timeline-windows` file to `C:\ProgramData\obs-studio\plugins\`, then
restart OBS.

## Build and test (Linux)

    cmake -S . -B build -G Ninja -DBUILD_TESTS=ON -DCMAKE_PREFIX_PATH=<obs install>
    ninja -C build
    build/unit-tests
    xvfb-run -a build/obs-test <obs install>

`obs-test` runs headless OBS with fake cameras that stamp every picture with
its number and beep every second. It reads those back from the output to check
the delay, the cuts, the fade, the sound and the music.
