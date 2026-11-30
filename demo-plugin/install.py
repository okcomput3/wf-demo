#!/usr/bin/env python3
"""Install this build for /way/wayfire, preserving the existing config text."""
from pathlib import Path
import json
import re
import shutil
import os
import tempfile

source = Path(__file__).resolve().parent
home = Path.home()
config = home / '.config/wayfire.ini'
backup = home / '.config/wayfire.ini.before-demo'
text = config.read_text()
# Restrict the plugin-list edit to the core section.
match = re.search(r'(?ms)^\[core\]\s*\n(.*?)(?=^\[|\Z)', text)
if not match:
    raise SystemExit('No [core] section; config was not changed')
core = match.group(1)
plugins = re.search(r'(?m)^(plugins\s*=\s*)(.*)$', core)
if not plugins:
    raise SystemExit('No core/plugins entry; config was not changed')
if 'demo' not in plugins.group(2).split():
    core = core[:plugins.start(2)] + 'demo ' + core[plugins.start(2):]
    text = text[:match.start(1)] + core + text[match.end(1):]
if not re.search(r'(?m)^\[demo\]\s*$', text):
    text += '\n[demo]\nrecord = true\nsegment_seconds = 5\nauto_start = false\n'
files = {
    source / 'libdemo.so': Path('/way/wayfire/lib/x86_64-linux-gnu/wayfire/libdemo.so'),
    source / 'demo.xml': home / '.local/share/wayfire/metadata/demo.xml',
    source / 'record-segment.py': Path('/way/wayfire/libexec/wayfire-demo-recorder.py'),
}
for src in files:
    if not src.is_file():
        raise SystemExit(f'Missing build file: {src}')
for src, dst in files.items():
    dst.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=dst.parent, delete=False) as tmp:
        staged = Path(tmp.name)
    try:
        shutil.copy2(src, staged)
        os.replace(staged, dst)
    finally:
        staged.unlink(missing_ok=True)
if not backup.exists():
    shutil.copy2(config, backup)
config.write_text(text)
report = dict(binary='/way/wayfire/bin/wayfire', installed=[str(p) for p in files.values()],
              config=str(config), backup=str(backup))
(source / 'installation.json').write_text(json.dumps(report, indent=2) + '\n')
print('Installed Demo and enabled it in core/plugins. Auto-start is off.')
print('Start/stop: Super+Alt+F8. Recordings: ~/Videos/Wayfire-Demo/')
