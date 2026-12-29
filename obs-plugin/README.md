# OBS timeline plugin

Edit a live stream a few minutes behind live, inside OBS. Sketch and reasoning:
https://claude.ai/artifact/X4e2Y63afKsriAkj3cXifd

## Status

Done: the engine. It records each scene on its own, holds the recordings for the
delay, and plays the edited result back with cuts, fades and one unbroken music
track. Nothing in OBS starts it yet: the timeline dock comes next, and with it
the Windows build.

Needs OBS 33. On OBS 30 the off-air scenes are recorded without sound.

## How it works

    scene -> tap -> own OBS video feed -> encoder -> memory -> decoder -> delayed picture
               \-> sound ----------------------------> memory -> mixer

- `src/edl.*`: the edit list, which scene is on air at each moment. Pure logic.
- `src/pcm-ring.hpp`: sound history, sample-exact. Pure logic.
- `src/track.*`: records one scene and plays it back late.
- `src/music.*`: loops a music file. It never hears about cuts.
- `src/engine.*`: the mixer, the transitions, and the "Timeline" source.

Every scene is decoded all the time, not only the one on air, so a cut is
instant. An edit must land at least 0.5 s before its moment goes out.

## Rules for using it

- Put the microphone inside each scene, on audio track 1. A microphone in OBS's
  global audio settings skips the delay.
- Stream one "On Air" scene that contains the Timeline source.

## Build and test (Linux)

    cmake -S . -B build -G Ninja -DBUILD_TESTS=ON -DCMAKE_PREFIX_PATH=<obs install>
    ninja -C build
    build/unit-tests
    xvfb-run -a build/obs-test <obs install>

`obs-test` runs headless OBS with two fake cameras that stamp every picture with
its number and beep every second. It reads those back from the output to check
the delay, the cuts, the fade, the sound and the music.
