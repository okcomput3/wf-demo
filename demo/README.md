# Demo plugin for Wayfire

Showcases the current user’s live Wayfire effects and GTK theme,
shows a Cairo/Pango label near the bottom centre above panels, and records **a separate
MKV for every automatic preview**. Built against this installation's Wayfire 0.12.0,
plugin ABI 20260801. Uses the installed renderer-neutral scene API.

## Controls

All keys below use **Super + Alt**:

| Key | Action |
| --- | --- |
| F8 | Start / stop automatic recorded tour |
| F10 | Pause / resume; pausing restores the original setting |
| F9 | Next setting |
| F6 | Previous setting |
| Shift + F9 | Next plugin |
| F7 | Browse all XML settings without changing or recording them |

The tour runs on the output focused when started. It ends after one pass.
Starting again creates a new session directory. Resuming a paused setting makes a new clip.
Automatic start is disabled by default.

The default tour records the current desktop with its existing wallpaper and panels.
The GTK preview window inherits the session's colours, fonts and icons. Demo performs
each supported plugin's action using its live setting; Animate demonstrates the
configured open, close and minimise effects individually. It also previews every other
animation registered by Wayfire for opening and closing its own sample window.
Pixdecor reads the current user's saved themes from
`$XDG_CONFIG_HOME/wayfire/presets/plugins/pixdecor/*.ini` (normally under
`~/.config`). Each saved theme, XML effect type and overlay style gets a separate
recording. The sample requests compositor decorations. The pointer slowly
traces the title bar and window edge, then pauses so Smoke and Ink can settle.
Pixdecor settings apply across the desktop during the clip. Demo restores the
previous live values after each clip and on stop. Named effect previews temporarily
turn off random effect selection. Pixdecor requires compatible graphics rendering.

System Blur and Pixiedust each get one showcase clip when enabled with compatible
colour/opacity metadata. The sample contains the configured key colour and is dragged
over the current desktop. When both plugins run, their composited results may overlap.

Demo also reads the configured bindings for moving, resizing, both switchers,
directional focus, workspace switching, tiling, fullscreen, Alpha, Water and
2D/3D window rotation. Switchers and directional focus use two labelled sample
windows. Place uses the real placement policy. OBS opacity, brightness and
saturation each get a clip when the plugin advertises its per-window controls.
Filters uses its per-window shader control on a sample. CRT Effects Plus shows
its enabled appearance. Some effects require GPU rendering or local theme files.

Each recording folder contains `coverage.txt` with the planned segment count for
every plugin in the live enabled list, including zero. This is a plan. The
per-segment status and video describe the recording outcome. A plugin can supply
a desktop protocol, run commands, or apply rules to particular applications
without offering an independent effect Demo can stage.

Each preview inherits the user's animation timing and theme. Existing wallpaper,
panel and visualizer surfaces appear in the recording as they do on the selected
output. Start the usual visualizer and play music if it needs an active audio source.
The recorder captures video without an audio track.

To compare alternative settings, set `vary_settings = true` in `[demo]` and start a
new tour. Only that mode uses the optional `desktop_shell` background helper.

## Videos

Default location: `~/Videos/Wayfire-Demo/<timestamp-session>/`.
Each segment has a numbered plugin/setting filename, for example
`0001-wobbly-friction.mkv`, plus `.json` metadata, a recorder `.log`, and a `.status` file.
The JSON records original and preview values and the verified video duration.
Recording covers the entire selected output, including the label. Audio is off.

A segment includes a short initial label, the preview, the temporary window's close
animation, and a restored-value label. Stopping or skipping finalises the current clip.
The detached helper closes the recorder when its control pipe closes, including on
compositor exit. Clips use H.264 at 30 fps in MKV; finalisation is verified with ffprobe.

## What is demonstrated

The XML browser includes every `<plugin>` option found in Wayfire's environment,
user/plugin-manager metadata directories, and the metadata directory reported by the selected Wayfire SDK.
The tested installation contains 64 plugin entries and 718 options.

In alternative-settings mode, automatic previews operate on **enabled plugins and supported visual settings**:
explicit numeric presets for Wobbly, Decoration, Blur, Fisheye, Zoom, Magnifier,
Expo, Scale and Animate; XML-defined enumerations, colours and animation durations
for Animate, Extra Animations, Decoration, Blur, Wobbly, Pixdecor, Metaldecor,
Vertical Kube, Cube and Dancefloor.

In alternative-settings mode, open, close and minimise each tour the effects registered by the running compositor.
Each alternative gets its own clip. Zap is first when available. For an effect-specific
setting, Demo temporarily selects the matching open animation and restores it afterwards.

A temporary GTK/Cairo window opens and closes for each preview. Close and minimise previews move the pointer to the matching GTK button and click it.
Move and Wobbly previews press the title bar, drag the window and release it; Scale and Expo use their IPC activators and are closed afterwards.
Each clip displays a single large effect title, such as Wobbly or Animation Shatter.
The preview window is positioned at the top centre of the work area, above the caption.
Close and minimise previews approach the button for about 1.4 seconds before clicking.
Cube and Vertical Kube use the configured activation button and modifiers for a slow
two-axis drag. Fisheye, Magnifier, Invert and Dancefloor use their configured key
bindings. Zoom uses the configured scroll modifier. Automatic transitions wait for
the preview window's Wayfire animation hooks to finish and for the recorder to
finalise the clip. GPU-specific effects require a compatible renderer.
Unknown/custom effects need explicit demonstration code; XML alone does not describe
how to activate them. Unsupported options remain browsable. Disabled plugins are not
loaded by the tour. Commands, keybindings, input/display configuration and arbitrary
free-form strings are never automatically changed.

Each changed option is restored before advancing, stopping, pausing, output removal,
or plugin unload. If a user/config reload changes it during a preview, that newer
value is preserved. Preview values are not written into wayfire.ini.

## Settings

`demo.xml` exposes controls in compatible Wayfire configuration managers. Example:

```ini
[demo]
record = true
vary_settings = false
desktop_shell = true
segment_seconds = 5
font_size = 52
bottom_margin = 32
plugin_filter =
recording_directory =
auto_start = false
```

An empty filter means all supported enabled plugins; use `wobbly` to tour just Wobbly.
An empty recording directory selects the default above; otherwise use an absolute path.
Preview duration is 2–30 seconds, plus recording/restore padding.

## Build and install

Extract the ZIP and run `python3 install.py` from the extracted directory as the desktop user.
The installer locates the running Wayfire or its development package via pkg-config, compiles
the plugin and installs the library, XML and recording helper under the user's XDG data directory.
The target Wayfire must support the user plugin directory and the Wayfire APIs used by Demo.
This source has been tested with Wayfire 0.12.0 ABI 20260801. Other API versions may need a port.

Use `python3 install.py --check` to see the selected locations. With several installations,
pass `--prefix /path/to/wayfire-prefix` or `--pc /path/to/wayfire.pc`. Set PKG_CONFIG_PATH
for any external build dependencies. Use `--config /path/to/wayfire.ini` for a custom config.
The installer enables Demo in the existing core/plugins list and backs up the config before
changing it. Start a new Wayfire session to load the plugin.

Build dependencies include a C++17 compiler, pkg-config, matching Wayfire development headers
and their dependencies, and libxml2 development files. The desktop session must be able to find
python3 with GTK 3 / PyGObject and Cairo, wf-recorder and ffprobe on PATH. For background
startup also make wf-background available on PATH.

Optional IPC methods: `demo/start`, `demo/stop`, and `demo/status` (empty data object).

## Validation

Compiled against the actual installed headers and libraries. Catalogue tests check
bounds, exclusions and uniqueness. An isolated headless Wayfire run produced three
playable recordings. IPC integration verified restoration on stop and unload, and
preservation of concurrent user changes. Cairo overlay frames were visually inspected.
The isolated runtime uses Pixman; GPU-specific effect rendering needs verification
in the normal Wayfire GPU session. The background helper also has separate lifecycle checks.
