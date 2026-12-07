#!/usr/bin/env python3
"""Record one segment until the plugin closes stdin; also stop if compositor dies."""
import json
import os
from pathlib import Path
import select
import signal
import shutil
import subprocess
import sys
import time


def recording_command(backend, output, path):
    if backend in ("gpu-screen-recorder", "gpu-screen-recorder-flatpak"):
        if backend == "gpu-screen-recorder" and shutil.which("gpu-screen-recorder"):
            launcher = ["gpu-screen-recorder"]
        else:
            if not shutil.which("flatpak"):
                raise RuntimeError("Install GPU Screen Recorder or its Flatpak application.")
            launcher = ["flatpak", "run", "--command=gpu-screen-recorder",
                        "com.dec05eba.gpu_screen_recorder"]
        return launcher + ["-w", output, "-f", "30", "-k", "h264", "-c", "mkv", "-o", str(path)]
    if backend == "wf-recorder":
        return [backend, "--no-dmabuf", "-D", "-r", "30", "-c", "libx264",
                "-p", "preset=ultrafast", "-o", output, "-f", str(path)]
    raise ValueError(f"Unknown recorder: {backend}")


def main():
    video, output, plugin, setting, original, preview = sys.argv[1:7]
    backend = sys.argv[7] if len(sys.argv) > 7 else "wf-recorder"
    path = Path(video)
    metadata = dict(recorder=backend, plugin=plugin, setting=setting, original=original,
                    preview=preview, video=path.name, output=output,
                    started=time.strftime('%Y-%m-%dT%H:%M:%S%z'), status='starting')
    status = path.with_suffix('.status')
    recorder = None
    def finish_signal(*_):
        raise InterruptedError()
    signal.signal(signal.SIGTERM, finish_signal)
    signal.signal(signal.SIGINT, finish_signal)
    start = time.monotonic()
    try:
        with path.with_suffix('.log').open('wb') as log:
            command = recording_command(backend, output, path)
            metadata["command"] = command
            recorder = subprocess.Popen(command, stdin=subprocess.DEVNULL,
                stdout=log, stderr=log, close_fds=True, start_new_session=True)
            while True:
                if recorder.poll() is not None:
                    raise RuntimeError(f'{backend} exited early: {recorder.returncode}; see {path.with_suffix(".log")}')
                elapsed = time.monotonic() - start
                if elapsed >= 0.6 and metadata['status'] == 'starting':
                    metadata['status'] = 'recording'
                    status.write_text('recording')
                readable, _, _ = select.select([sys.stdin.buffer], [], [], 0.1)
                if readable and not os.read(0, 4096):
                    break
                if elapsed > 120:
                    raise RuntimeError('Segment exceeded 120 seconds')
    except InterruptedError:
        metadata['status'] = 'stopped'
    except Exception as error:
        metadata['status'] = 'failed'
        metadata['error'] = str(error)
    finally:
        if recorder is not None and recorder.poll() is None:
            try:
                os.killpg(recorder.pid, signal.SIGINT)
            except ProcessLookupError:
                pass
            try:
                recorder.wait(timeout=10)
            except subprocess.TimeoutExpired:
                try:
                    os.killpg(recorder.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
                recorder.wait()
                metadata.update(status='failed', error='Recorder did not finalise in 10 seconds')
        if metadata['status'] != 'failed':
            try:
                probe = subprocess.run(['ffprobe', '-v', 'error', '-show_entries',
                    'format=duration', '-of', 'json', str(path)], capture_output=True,
                    text=True, check=True, timeout=10)
                metadata['duration'] = float(json.loads(probe.stdout)['format']['duration'])
                metadata['status'] = 'complete'
            except Exception as error:
                metadata.update(status='failed', error=f'Video verification failed: {error}')
        status.write_text(metadata['status'])
        path.with_suffix('.json').write_text(json.dumps(metadata, indent=2) + '\n')

def demo_window(action="open", title="Wayfire Demo — effect preview", *sample_rgb):
    if action == 'border':
        os.environ['GTK_CSD'] = '0'
    import gi
    gi.require_version('Gtk', '3.0')
    from gi.repository import Gtk, GLib, Gdk
    window = Gtk.Window(title=title)
    if action == 'blur':
        visual = window.get_screen().get_rgba_visual()
        if visual:
            window.set_visual(visual)
            style = Gtk.CssProvider()
            style.load_from_data(b'window { background-image: none; background-color: rgba(40, 46, 52, .40); }')
            window.get_style_context().add_provider(style, Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION)
    window.set_default_size(620, 360)
    window.set_position(Gtk.WindowPosition.CENTER)
    # Let the active GTK theme draw the preview, including its colours and fonts.
    area = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=12)
    area.set_halign(Gtk.Align.CENTER)
    area.set_valign(Gtk.Align.CENTER)
    icon = Gtk.Image.new_from_icon_name('preferences-desktop-theme', Gtk.IconSize.DIALOG)
    area.pack_start(icon, False, False, 0)
    area.pack_start(Gtk.Label(label='Sample A' if action in ('switch', 'focus') else 'Wayfire Demo'), False, False, 0)
    if len(sample_rgb) == 3:
        rgb = tuple(max(0., min(1., float(channel))) for channel in sample_rgb)
        swatch = Gtk.DrawingArea()
        swatch.set_size_request(320, 130)
        def draw_sample(widget, cr):
            cr.set_source_rgb(*rgb)
            cr.paint()
            cr.set_source_rgb(*(1. - channel for channel in rgb))
            cr.rectangle(widget.get_allocated_width() * .75, 0,
                         widget.get_allocated_width() * .25, widget.get_allocated_height())
            cr.fill()
            return False
        swatch.connect('draw', draw_sample)
        area.pack_start(swatch, True, True, 0)
    if action in ('close', 'minimize', 'drag', 'panel_controls'):
        window.set_decorated(False)
        box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL)
        bar = Gtk.Box()
        maximized = [False]
        def toggle_maximize():
            maximized[0] = not maximized[0]
            window.maximize() if maximized[0] else window.unmaximize()
        for symbol, label, callback in [('×', 'Close', window.close), ('−', 'Minimize', window.iconify), ('□', 'Maximize / restore', toggle_maximize)]:
            button = Gtk.Button(label=symbol)
            button.set_tooltip_text(label)
            button.set_size_request(52, 44)
            button.connect('clicked', lambda widget, fn=callback: fn())
            bar.pack_start(button, False, False, 0)
        grip = Gtk.EventBox()
        grip.add(Gtk.Label(label='Wayfire Demo — drag this title bar'))
        grip.add_events(Gdk.EventMask.BUTTON_PRESS_MASK)
        def drag(widget, event):
            if event.button == 1:
                window.begin_move_drag(1, int(event.x_root), int(event.y_root), event.time)
                return True
            return False
        grip.connect('button-press-event', drag)
        bar.pack_start(grip, True, True, 0)
        box.pack_start(bar, False, False, 0)
        box.pack_start(area, True, True, 0)
        window.add(box)
    else:
        window.add(area)
    window.connect('destroy', lambda *_: Gtk.main_quit())
    def closed(*_):
        window.destroy()
        return False
    GLib.io_add_watch(0, GLib.IO_HUP | GLib.IO_IN, closed)
    GLib.timeout_add_seconds(120, closed)
    if action in ('switch', 'focus'):
        companion = Gtk.Window(title=title + ' B')
        companion.set_default_size(420, 260)
        companion.add(Gtk.Label(label='Sample B'))
        companion.show_all()
        def show_first(*_):
            window.show_all()
            window.present()
            return False
        GLib.timeout_add(300, show_first)
    else:
        window.show_all()
    Gtk.main()


def desktop_shell():
    import shutil
    import tempfile
    import re
    display = os.environ.get('WAYLAND_DISPLAY', '')
    runtime = os.environ.get('XDG_RUNTIME_DIR', '')
    def already_running(name):
        for entry in Path('/proc').iterdir():
            if not entry.name.isdigit():
                continue
            try:
                if (entry / 'comm').read_text().strip() != name:
                    continue
                env = dict(item.split(b'=', 1) for item in (entry / 'environ').read_bytes().split(b'\0') if b'=' in item)
                if env.get(b'WAYLAND_DISPLAY', b'').decode() == display and env.get(b'XDG_RUNTIME_DIR', b'').decode() == runtime:
                    return True
            except (OSError, ValueError):
                pass
        return False
    children = []
    with tempfile.TemporaryDirectory(prefix='wayfire-demo-shell-') as directory:
        # Reuse the user's normal wallpaper without starting or configuring any panel.
        source = Path(os.environ.get('XDG_CONFIG_HOME', str(Path.home() / '.config'))) / 'wf-shell.ini'
        original = source.read_text() if source.exists() else ''
        match = re.search(r'(?ms)^\[background\]\s*\n(.*?)(?=^\[|\Z)', original)
        background = match.group(0) if match else '[background]\ncolor = \\#182535ff\n'
        config = Path(directory) / 'wf-shell.ini'
        config.write_text(background)
        child_env = dict(os.environ)
        try:
            with (Path(directory) / 'shell.log').open('wb') as log:
                for name in ('wf-background',):
                    if already_running(name):
                        continue
                    executable = shutil.which(name)
                    if executable:
                        children.append(subprocess.Popen([executable, '-c', str(config)], env=child_env,
                            stdin=subprocess.DEVNULL, stdout=log, stderr=log, close_fds=True))
                # Ownership is tied to the plugin's pipe; never stop an existing user's shell.
                while os.read(0, 4096):
                    pass
        finally:
            for child in children:
                if child.poll() is None:
                    child.terminate()
            for child in children:
                try:
                    child.wait(timeout=4)
                except subprocess.TimeoutExpired:
                    child.kill(); child.wait()

if __name__ == '__main__':
    if sys.argv[1:2] == ['--control-fd']:
        fd = int(sys.argv[2])
        os.dup2(fd, 0)
        if fd != 0:
            os.close(fd)
        del sys.argv[1:3]
    if sys.argv[1:] == ['--shell']:
        desktop_shell()
    elif sys.argv[1:2] == ['--join']:
        folder = Path(sys.argv[2])
        status = folder / "join.status"
        status.write_text("joining")
        try:
            with (folder / "join.log").open("w") as log:
                subprocess.run([sys.executable, str(Path(__file__).with_name("join-plugin-videos.py")),
                                "--folder", str(folder), *sys.argv[3:]],
                               stdout=log, stderr=subprocess.STDOUT, check=True)
            status.write_text("complete")
        except Exception as error:
            status.write_text("failed: " + str(error))
    elif sys.argv[1:2] == ['--window']:
        demo_window(*sys.argv[2:])
    else:
        main()
