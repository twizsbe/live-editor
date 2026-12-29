# OBS timeline plugin

Edit a live stream a few minutes behind live, inside OBS. Sketch and reasoning:
https://claude.ai/artifact/X4e2Y63afKsriAkj3cXifd

## Status

Works in OBS 33.0.3: the Timeline panel, delay, cuts, fades, previews, a
second playhead with sound, and tracks for videos, music and sound effects. The automatic tests use fake cameras at
640x360, on Linux and Windows.

Needs OBS 33. On OBS 30 the off-air scenes are recorded without sound.

## Using it

- Tick the scenes to record, set the delay, press Start timeline. Viewers see
  black until the delay has filled up, so start it before going live.
- The clips stay still. The red line, what viewers see now, moves over them; the
  dashed line is this moment. When they run out of room the page turns.
- The blue line is your own playhead. Click the timeline to place it and press
  Play or space to see and hear that part. Listen to the edit, or to one camera
  to catch a cue. Viewers never hear it.
- It plays on OBS's monitoring device (Settings > Audio). If OBS's desktop audio
  records that same device, desktop audio is left out of the stream while you
  listen. Pick another monitoring device to avoid that.
- The blue line stays where you put it, also after the red line has passed it. What
  went out in the last minute can still be played.
- The Timeline preview panel and the camera pictures show the moment at the blue
  line. Without a blue line, the pictures are live and the panel shows the next shot.
- Scroll over the timeline, or use - and +, to zoom. Shift and scroll moves sideways.
- Click a scene in OBS as usual. Viewers stay on the timeline, and the click
  becomes a cut on it.
- To change what already happened: click a camera's picture and drag across the
  part it should cover. Drag block edges to move a cut, right-click to remove it.
- To move a part: hold A and drag it. Without A that works too, unless a camera's
  picture is selected. Its picture and sound go along, and the camera
  before or after it fills the old place. Right-click a block to split it, or to go
  back and show another camera's side of the same moment right after it.
  Right-click a moved part to put it back, remove it or change its volume. Only what hasn't gone
  out yet can be moved, what went out in the last minute can be shown again, and a moved part covers what the cameras saw at its new place.
- Drop files on the Music or Sound effects track, as many as you like. A song
  stops where the next one starts; effects can overlap. Drag to move, drag
  either end to trim, drag the dots in the top corners to fade in or out. Right-click
  to split, fade, set the volume or remove. Cuts don't affect them.
- Drop a video on the Videos track to cover the cameras with it. Its sound takes
  the place of all live sound; right-click it to keep live sound on. A video
  without sound leaves live sound on.
- Clip saves the last 30 seconds viewers saw, ending at the red line, as an .mp4
  in OBS's recording folder and in the Videos box. It starts on a keyframe, so
  it can be up to a second longer.
- The Videos, Songs and Sound effects boxes keep files ready between streams. Drop files
  in, then drag them to a track, or double-click to play one at this moment.
  Right-click a song to loop it whenever no other song plays.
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
- `src/music.*`, `src/clips.*`: the looping song and the three file tracks.
  They never hear about cuts.
- `src/review.*`: the blue line. Plays any moment that is still to go out, on
  the editor's own speakers.
- `src/video-file.*`: reads pictures from video files, ahead of time.
- `src/clip-saver.*`: keeps the last half minute of OBS's output for Clip.
- `src/previews.*`: small pictures of every scene, live and looking back.
- `src/engine.*`: the mixer, the transitions, and the "Timeline" source, which
  sits on OBS's top output channel and covers the live scene.
- `src/dock.*`, `src/timeline-view.*`, `src/widgets.*`: the panel, the drawn
  timeline, and the pictures and boxes above it.

Every scene is decoded all the time, not only the one on air, so a cut is
instant. An edit must land at least 0.5 s before its moment goes out.

When a sound source runs dry for a moment, OBS plays it 21 ms late from then on,
with or without this plugin. The timeline keeps what OBS plays.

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
the delay, the cuts, the fade, the sound and the music, then saves a clip and
plays it back on the timeline.
