# CapsuleScope

A 3D stereo visualizer plugin (VST3). You look at a see-through capsule from the side; the sound
draws a shape at its front end, live, and copies of that shape drift to the back as history.
It does not change the audio.

Drag with the mouse to turn the capsule, use the wheel to move closer or away, double-click to
reset the view.

Four display modes, one active at a time. The first three draw into the capsule:

| Mode | What up/down and left/right mean |
|---|---|
| Frequency | Bass at the bottom, treble at the top. The right edge shows the right channel, the left edge the left channel. |
| Phase | Classic vectorscope. Mono is a vertical line, out-of-phase material spreads sideways. |
| Spikes | Peak level in each direction around the circle. Mono spikes straight up and down. |

| Mono | Flat view of a recording of what you play: time runs to the right, bass is at the bottom. Red marks what gets lost when left and right are summed to mono. |

**Speed** sets how fast the history travels, **Sensitivity** scales the picture only.

Frequency mode is built for reading values, not just watching:

- **Detail** is the FFT size, 1024 to 16384 samples (default 4096). Higher separates
  neighbouring frequencies better (up to 512 bands per side) but reacts more slowly.
- Ticks on the rim mark 50 Hz to 10 kHz; faint lines mark -12, -24, -36 and -48 dB.
- Move the mouse over the front circle to read the frequency there and the level of the
  left and right channel in dBFS. Sensitivity does not change the numbers.
- A thin pale outline holds the highest level of the last moments (peak hold).
- **Smooth** averages the drawn outline over 1/12, 1/6 or 1/3 octave, or not at all (Off).
  The mouse readout always shows the unsmoothed level.
- Each history line keeps every point of the live outline and fades as it travels back.
  Nearer shapes can hide parts of older ones, like a waterfall plot.

Mono mode finds the moment and the frequency where a mix loses something in mono:

- Brightness is the level, the colour is the loss: blue keeps its level in mono, amber loses
  some, red cancels. Quiet leftovers (36 dB or more under the loudest band) are never flagged.
- The loss compares the mono sum (L + R) / 2 with the average of left and right. A sound in the
  middle loses 0 dB. A sound on one side only, or a wide sound with unrelated left and right,
  loses 3 dB; that is normal and stays blue. Opposite polarity cancels.
- It records while the plugin window is open, in any mode, up to 15 minutes (about 100 MB at 48 kHz);
  after that the oldest part makes room. **Clear** starts a new recording. Closing the window
  ends the recording.
- The picture follows the sound and shows the last 5 seconds. The mouse wheel shows more or
  less time, from 1 second to 10 minutes. Zoomed out, a point of the picture shows the worst
  of the moments it stands for, so a short cancellation stays visible.
- The strip under the picture is the whole recording, with the same colours. Click or drag in
  it to go to that time.
- Click into the picture (or press **Freeze**) to make it stand still; the recording goes on.
  Click or drag to a spot: the top left shows its time in the recording, the frequency, the
  level of left and right in dBFS, the change in mono and, in a word, what that means
  (centred, leans left, right only, wide, weaker in mono, cancels in mono). While the host is playing it also
  shows the bar and beat of that spot, so you can find it again in your project (bars are
  counted with the current time signature). Double-click or press **Freeze** again to return
  to the live picture.
- At 48 kHz the analyzer measures 192 frequency bands every 21 ms. Each measurement uses
  256 ms of audio to separate nearby bass notes. The time axis uses the available plot width.

## Installing in FL Studio (Windows)

1. Copy the folder `CapsuleScope.vst3` into `C:\Program Files\Common Files\VST3\`.
2. In FL Studio: Options > Manage plugins > Find installed plugins.
3. Add CapsuleScope to a mixer track, for example the master.

If something looks wrong, please send your FL Studio version and a screenshot.

## Building and testing (Linux)

```
cmake -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure
```

- `CapsuleCoreTests` checks the maths with signals whose picture is known in advance.
- `HostSmokeTest` loads the built VST3 like a DAW: audio must pass through bit-identical,
  settings must survive save/restore, the window must open and close.

The standalone app is at `build/CapsuleScope_artefacts/Release/Standalone/CapsuleScope`.
It listens to an audio input and stays silent itself. On first start click **Settings...** in the
yellow bar and untick "Mute audio input". To watch whatever your computer is playing, connect
the monitor of your output device to the app's input in a PipeWire patchbay (for example qpwgraph).
`CAPSULESCOPE_START_MODE=0|1|2|3` picks the mode at launch.

## Install website (local network)

`scripts/setup-site-server.sh` serves `site/` on port 8080 and starts a timer that fetches the
newest successful Windows build from GitHub Actions every 5 minutes (`scripts/publish-site.sh`).
The page offers the build as `CapsuleScope-<version>-<commit>-Windows-x64.zip` with its checksum,
the steps to install and remove it by hand, and the latest changes. For the local network it also
hands out a small `.bat` that downloads the plugin from the same address and unpacks it into
`C:\Program Files\Common Files\VST3`.

To offer one build that you have tested instead of whatever is newest:

```
scripts/publish-site.sh --run <GitHub Actions run id> --tested "FL Studio 2025, Windows 11"
```

The timer then leaves the website alone until `scripts/publish-site.sh --latest` removes the pin.
The version comes from `project(CapsuleScope VERSION ...)` in `CMakeLists.txt`.

Needs `gh` (logged in) and `python3`; the repository is expected at `~/FruityPlugin`.

## Public downloads

GitHub Actions builds and tests the VST3 for Windows x64, macOS (Apple Silicon and Intel),
and Linux x86-64 on each push. On `main`, all three builds must pass before the workflow
uploads the ZIPs and publishes the release on [soundplugin.org](https://soundplugin.org/plugins/capsulescope).
The site shows the files, sizes and checksums from that release automatically.

CI uses the CMake major and minor version with the workflow run number as the patch version.
The plugin-scoped upload token is stored in the repository secret `SOUNDPLUGIN_TOKEN`.
