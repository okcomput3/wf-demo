# Demo plugin for /way/wayfire

Scans installed Wayfire XML metadata, previews supported visual settings temporarily,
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

The tour starts `wf-background` if it is not already running on this Wayland display,
using your normal wallpaper from `wf-shell.ini`. It does not start or configure a panel.
Any existing panel remains managed by your session. Only the background process started
by Demo is stopped when the tour ends. The label sits inside the workarea, clear of panels.
Set `desktop_shell = false` to leave background startup entirely to your session.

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
user/plugin-manager metadata directories, and `/way/wayfire/share/wayfire/metadata`.
The tested installation contains 64 plugin entries and 718 options.

Automatic previews operate on **enabled plugins and supported visual settings**:
explicit numeric presets for Wobbly, Decoration, Blur, Fisheye, Zoom, Magnifier,
Expo, Scale and Animate; XML-defined enumerations, colours and animation durations
for Animate, Extra Animations, Decoration, Blur, Wobbly, Pixdecor, Metaldecor,
Vertical Kube, Cube and Dancefloor.

Open, close and minimise each tour the effects registered by the running compositor.
Each alternative gets its own clip. Zap is first when available. For an effect-specific
setting, Demo temporarily selects the matching open animation and restores it afterwards.

A temporary GTK/Cairo window opens and closes for each preview. Close and minimise previews move the pointer to the matching GTK button and click it.
Move and Wobbly previews press the title bar, drag the window and release it; Scale and Expo use their IPC activators and are closed afterwards.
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
desktop_shell = true
segment_seconds = 5
font_size = 20
bottom_margin = 32
plugin_filter =
recording_directory =
auto_start = false
```

An empty filter means all supported enabled plugins; use `wobbly` to tour just Wobbly.
An empty recording directory selects the default above; otherwise use an absolute path.
Preview duration is 2–30 seconds, plus recording/restore padding.

## Build and install

Run `./build.sh`, then `python3 install.py`. The installer targets this installation,
places metadata in the user metadata directory, adds `demo` to the existing plugin
list, and backs up the config as `~/.config/wayfire.ini.before-demo`.
Load it in the next Wayfire session. Do not overwrite the shared library while it is
loaded. To disable it, remove `demo` from the core plugin list.

Dependencies present on this machine: Wayfire development headers, libxml2, Cairo,
Pango, wf-recorder, ffprobe, and Python 3 with GTK 3 / PyGObject and Cairo.

Optional IPC methods: `demo/start`, `demo/stop`, and `demo/status` (empty data object).

## Validation

Compiled against the actual installed headers and libraries. Catalogue tests check
bounds, exclusions and uniqueness. An isolated headless Wayfire run produced three
playable recordings. IPC integration verified restoration on stop and unload, and
preservation of concurrent user changes. Cairo overlay frames were visually inspected.
The isolated runtime uses Pixman; GPU-specific effect rendering needs verification
in the normal Wayfire GPU session. The background support passes build
and helper lifecycle checks; its live runtime verification and installation were blocked
by the tool sandbox. No installation or live config change has been completed.
