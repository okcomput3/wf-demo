#!/usr/bin/env python3
"""Build Demo against a local Wayfire SDK and install it for the current user."""
import argparse
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import tempfile

SOURCE = Path(__file__).resolve().parent


def discover_pc(prefix):
    if prefix:
        return find_pc(prefix)
    # A running compositor identifies the intended SDK even with multiple prefixes.
    running = set()
    for proc in Path('/proc').glob('[0-9]*'):
        try:
            exe = (proc / 'exe').resolve(strict=True)
            if proc.stat().st_uid == os.getuid() and exe.name == 'wayfire':
                running.add(exe.parent.parent)
        except OSError:
            continue
    if len(running) > 1:
        raise SystemExit('Multiple Wayfire installations are running. Select one with --prefix.')
    if running:
        return find_pc(running.pop())
    executable = shutil.which('wayfire')
    if executable:
        inferred = Path(executable).resolve().parent.parent
        try:
            return find_pc(inferred)
        except FileNotFoundError:
            pass  # Wrapper scripts can live outside the SDK prefix.
    directory = subprocess.check_output(['pkg-config', '--variable=pcfiledir', 'wayfire'], text=True).strip()
    return Path(directory) / 'wayfire.pc'


def find_pc(prefix):
    prefix = Path(prefix).expanduser().resolve()
    paths = [p for pattern in ('lib/pkgconfig', 'lib64/pkgconfig', 'lib/*/pkgconfig', 'share/pkgconfig')
             for p in prefix.glob(pattern + '/wayfire.pc')]
    if len(paths) != 1:
        raise FileNotFoundError(f'Expected one wayfire.pc under {prefix}. Install matching development files or select the SDK using --pc.')
    return paths[0]


def run():
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group()
    group.add_argument('--prefix', type=Path, help='Wayfire installation prefix')
    group.add_argument('--pc', type=Path, help='exact wayfire.pc to build against')
    parser.add_argument('--config', type=Path, help='Wayfire configuration file')
    parser.add_argument('--check', action='store_true', help='show discovered locations without compiling or installing')
    parser.add_argument('--build-only', action='store_true', help='compile libdemo.so into the source directory')
    args = parser.parse_args()
    pc = (args.pc or discover_pc(args.prefix)).expanduser().resolve(strict=True)
    if pc.name != 'wayfire.pc':
        raise SystemExit('--pc must point to wayfire.pc')
    env = os.environ.copy()
    env['PKG_CONFIG_PATH'] = str(pc.parent) + os.pathsep + env.get('PKG_CONFIG_PATH', '')
    def pkg(*arguments):
        return subprocess.check_output(['pkg-config', *arguments], env=env, text=True).strip()
    def variable(name):
        return pkg('--variable=' + name, 'wayfire')
    if Path(variable('pcfiledir')).resolve() != pc.parent:
        raise SystemExit('pkg-config selected a different SDK. Check PKG_CONFIG_PATH.')
    prefix = Path(variable('prefix'))
    # Some custom builds keep Wayland/wlroots prerequisites in a sibling deps tree.
    if subprocess.run(['pkg-config', '--exists', 'wayfire'], env=env).returncode:
        deps = prefix.parent / 'deps'
        candidates = [p for pattern in ('lib/pkgconfig', 'lib64/pkgconfig', 'lib/*/pkgconfig', 'share/pkgconfig')
                      for p in deps.glob(pattern) if p.is_dir()]
        env['PKG_CONFIG_PATH'] += ''.join(os.pathsep + str(p) for p in candidates)
    metadata = Path(variable('metadatadir') or prefix / 'share/wayfire/metadata')
    data = Path(env.get('XDG_DATA_HOME') or Path.home() / '.local/share') / 'wayfire'
    config = args.config or Path(env.get('WAYFIRE_CONFIG_FILE') or
        Path(env.get('XDG_CONFIG_HOME') or Path.home() / '.config') / 'wayfire.ini')
    plugin = data / 'plugins/libdemo.so'
    helper = data / 'demo/record-segment.py'
    print(f'Wayfire {pkg("--modversion", "wayfire")} SDK: {pc}\nMetadata: {metadata}\nUser plugin: {plugin}\nConfig: {config}', flush=True)
    if args.check:
        return
    if not args.build_only:
        original = config.read_bytes()
        text = original.decode()
        core = re.search(r'(?ms)^\[core\][^\S\n]*\n(.*?)(?=^\[|\Z)', text)
        plugins = core and re.search(r'(?m)^([ \t]*plugins[ \t]*=[ \t]*)([^\r\n]*)', core[1])
        if not plugins:
            raise SystemExit('No core/plugins entry in the selected config. Use --config to select your active wayfire.ini.')
        # Prefixing the first line also preserves multiline lists and inline comments.
        if not re.search(r'(?<!\S)demo(?!\S)', plugins[2].partition('#')[0]):
            at = core.start(1) + plugins.start(2)
            text = text[:at] + 'demo ' + text[at:]
    with tempfile.TemporaryDirectory(prefix='wayfire-demo-build-') as temp:
        binary = Path(temp) / 'libdemo.so'
        # The SDK event declarations only use wlroots pointers. Some installs omit
        # generated protocol headers pulled in by its private wlroots umbrella.
        events = Path(variable('includedir')) / 'wayfire/unstable/wlr-view-events.hpp'
        (Path(temp) / 'demo-view-events.hpp').write_text(events.read_text().replace(
            '#include <wayfire/nonstd/wlroots-full.hpp>',
            'struct wlr_xdg_surface; struct wlr_xwayland_surface; struct wlr_surface;'))

        flags = shlex.split(pkg('--cflags', '--libs', 'wayfire', 'libxml-2.0'))
        subprocess.run([*shlex.split(env.get('CXX','c++')), '-std=c++17', '-O2', '-fPIC', '-shared',
            '-I' + temp, '-DWLR_USE_UNSTABLE', '-DDEMO_METADATA_DIR=' + json.dumps(str(metadata)),
            '-DDEMO_RECORDER_HELPER=' + json.dumps(str(helper)), str(SOURCE / 'demo.cpp'),
            '-o', str(binary), *flags], check=True, env=env)
        if args.build_only:
            shutil.copy2(binary, SOURCE / 'libdemo.so')
            return
        for src, dst in [(SOURCE / 'record-segment.py', helper), (SOURCE / 'join-plugin-videos.py', helper.with_name('join-plugin-videos.py')), (SOURCE / 'sample.frag', helper.with_name('sample.frag')), (SOURCE / 'demo.xml', data / 'metadata/demo.xml'), (binary, plugin)]:
            dst.parent.mkdir(parents=True, exist_ok=True)
            with tempfile.NamedTemporaryFile(dir=dst.parent, delete=False) as f:
                staged = Path(f.name)
            try:
                shutil.copy2(src, staged)
                staged.replace(dst)
            finally:
                staged.unlink(missing_ok=True)
        if config.read_bytes() != original:
            raise SystemExit('Config changed during build. Files installed. Run the installer again to enable Demo.')
        if text.encode() != original:
            backup = config.with_name(config.name + '.before-demo')
            if not backup.exists():
                shutil.copy2(config, backup)
            config.write_bytes(text.encode())
    print('Installed Demo. Start a new Wayfire session and press Super+Alt+F8.')


if __name__ == '__main__':
    try:
        run()
    except (OSError, subprocess.CalledProcessError) as error:
        sys.exit(f'Installation failed: {error}')
