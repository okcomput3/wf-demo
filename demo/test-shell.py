#!/usr/bin/env python3
"""Test shell ownership/config without starting real desktop programs."""
import importlib.util
import os
from pathlib import Path
import tempfile
from unittest.mock import patch
spec = importlib.util.spec_from_file_location('demo_helper', Path(__file__).with_name('record-segment.py'))
helper = importlib.util.module_from_spec(spec)
spec.loader.exec_module(helper)
real_iterdir = Path.iterdir
with tempfile.TemporaryDirectory() as directory:
    root = Path(directory)
    config = root / 'config'
    config.mkdir()
    (config / 'wf-shell.ini').write_text('[background]\nimage = /example/normal-wallpaper.png\n\n[panel]\nautohide = true\n')
    proc = root / '1234'
    proc.mkdir()
    (proc / 'comm').write_text('wf-background\n')
    (proc / 'environ').write_bytes(b'WAYLAND_DISPLAY=demo-test\0XDG_RUNTIME_DIR=/demo/runtime\0')
    for existing in (False, True):
        launched = []
        class Child:
            def __init__(self, command, **kwargs):
                self.command = command
                self.stopped = False
                text = Path(command[-1]).read_text()
                assert '/example/normal-wallpaper.png' in text
                assert '[panel]' not in text
                assert Path(command[0]).name != 'wf-panel'
                assert command[-2] == '-c'
                launched.append(self)
            def poll(self): return None if not self.stopped else 0
            def terminate(self): self.stopped = True
            def wait(self, timeout): assert self.stopped; return 0
        def entries(path):
            if path == Path('/proc'): return iter([proc] if existing else [])
            return real_iterdir(path)
        with patch.dict(os.environ, {'XDG_CONFIG_HOME':str(config),'WAYLAND_DISPLAY':'demo-test','XDG_RUNTIME_DIR':'/demo/runtime'}), patch.object(Path,'iterdir',entries), patch.object(helper.subprocess,'Popen',Child), patch.object(helper.os,'read',return_value=b''), patch('shutil.which', side_effect=lambda name: '/example/bin/' + name):
            helper.desktop_shell()
        names = [Path(child.command[0]).name for child in launched]
        assert names == ([] if existing else ['wf-background']), names
        assert all(child.stopped for child in launched)
print('PASS: normal wallpaper retained, no panel startup, duplicate detection, owned-process cleanup')
