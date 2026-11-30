#!/usr/bin/env python3
"""Record one segment until the plugin closes stdin; also stop if compositor dies."""
import json
import os
from pathlib import Path
import select
import signal
import subprocess
import sys
import time


def main():
    video, output, plugin, setting, original, preview = sys.argv[1:]
    path = Path(video)
    metadata = dict(plugin=plugin, setting=setting, original=original,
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
            recorder = subprocess.Popen(['/usr/bin/wf-recorder', '--no-dmabuf', '-D',
                '-r', '30', '-c', 'libx264', '-p', 'preset=ultrafast',
                '-o', output, '-f', str(path)], stdin=subprocess.DEVNULL,
                stdout=log, stderr=log, close_fds=True)
            while True:
                if recorder.poll() is not None:
                    raise RuntimeError(f'wf-recorder exited early: {recorder.returncode}; see {path.with_suffix(".log")}')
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
            recorder.send_signal(signal.SIGINT)
            try:
                recorder.wait(timeout=10)
            except subprocess.TimeoutExpired:
                recorder.kill()
                recorder.wait()
                metadata.update(status='failed', error='Recorder did not finalise in 10 seconds')
        if metadata['status'] != 'failed':
            try:
                probe = subprocess.run(['/usr/bin/ffprobe', '-v', 'error', '-show_entries',
                    'format=duration', '-of', 'json', str(path)], capture_output=True,
                    text=True, check=True, timeout=10)
                metadata['duration'] = float(json.loads(probe.stdout)['format']['duration'])
                metadata['status'] = 'complete'
            except Exception as error:
                metadata.update(status='failed', error=f'Video verification failed: {error}')
        status.write_text(metadata['status'])
        path.with_suffix('.json').write_text(json.dumps(metadata, indent=2) + '\n')

def demo_window(action="open", title="Wayfire Demo — effect preview"):
    import gi
    gi.require_version('Gtk', '3.0')
    from gi.repository import Gtk, GLib, Gdk
    window = Gtk.Window(title=title)
    window.set_default_size(620, 360)
    window.set_position(Gtk.WindowPosition.CENTER)
    area = Gtk.DrawingArea()
    def draw(widget, cr):
        width, height = widget.get_allocated_width(), widget.get_allocated_height()
        cr.set_source_rgb(0.05, 0.08, 0.13); cr.paint()
        for x in range(0, width, 40):
            for y in range(0, height, 40):
                cr.set_source_rgba(0.1, 0.65, 0.95, 0.18 if (x+y)//40%2 else 0.07)
                cr.rectangle(x, y, 40, 40); cr.fill()
        cr.set_source_rgb(0.2, 0.8, 1); cr.arc(width/2, height/2-30, 55, 0, 6.2832); cr.fill()
        cr.set_source_rgb(0.95, 0.97, 1); cr.select_font_face('Sans', 0, 1); cr.set_font_size(28)
        cr.move_to(140, height-75); cr.show_text('WAYFIRE  /  DEMO')
        cr.set_font_size(15); cr.move_to(140, height-45); cr.show_text('Temporary preview window')
    area.connect('draw', draw)
    if action in ('close', 'minimize', 'drag'):
        window.set_decorated(False)
        box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL)
        bar = Gtk.Box()
        for symbol, label, callback in [('×', 'Close', window.close), ('−', 'Minimize', window.iconify)]:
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
        child_env['LD_LIBRARY_PATH'] = '/opt/wayfire/lib/x86_64-linux-gnu'
        try:
            with (Path(directory) / 'shell.log').open('wb') as log:
                for name in ('wf-background',):
                    if already_running(name):
                        continue
                    executable = next((str(p) for p in (Path('/way/wayfire/bin')/name, Path('/opt/wayfire/bin')/name) if p.is_file()), None) or shutil.which(name)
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
    elif sys.argv[1:2] == ['--window']:
        demo_window(*sys.argv[2:])
    else:
        main()
