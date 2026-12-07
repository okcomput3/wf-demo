# ULTRA-FIRE

Wayfire plugins. This repository currently contains **Demo**, an automatic tour
of supported effects in the running user's Wayfire configuration.

Demo discovers installed XML metadata, stages supported effects with preview
windows, displays a Cairo/Pango effect label and records individual clips. It
preserves the user's desktop theme and restores temporary setting changes.
Not every installed plugin has a supported automatic demonstration.

## Demo

Source and full documentation: [demo/README.md](demo/README.md).

### Requirements

- A compatible Wayfire development SDK, C++17 compiler, pkg-config and libxml2 headers.
- Python 3 with GTK 3 / PyGObject and Cairo for preview windows.
- wf-recorder or GPU Screen Recorder, plus ffmpeg/ffprobe for video operations.

The current source targets the Wayfire 0.12 development API (tested against
0.12.0, plugin ABI 20260801). Other Wayfire versions may require source changes;
plugin binaries must be compiled against the installed compositor.

### Build and install

```sh
cd demo
python3 install.py --check
python3 install.py
```

The installer detects the local SDK. For a custom installation:

```sh
python3 install.py --prefix /your/wayfire/prefix
```

To compile without installing or editing configuration:

```sh
bash build.sh --prefix /your/wayfire/prefix
```

Installation writes the user plugin, metadata and helpers into the user's data
directory and adds `demo` to the selected Wayfire config, keeping a `.before-demo`
backup when the config changes. Use `--config /path/to/wayfire.ini` to choose it.
After loading Demo, **Super+Alt+F8** starts/stops the tour. Other controls and
recording limitations are documented in the Demo README.

### Checks

```sh
python3 demo/test-shell.py
c++ -std=c++17 -DDEMO_METADATA_DIR='"/usr/share/wayfire/metadata"' demo/catalog-test.cpp -o /tmp/demo-catalog-test $(pkg-config --cflags --libs libxml-2.0)
WAYFIRE_PLUGIN_XML_PATH="$PWD/demo" /tmp/demo-catalog-test
```

No prebuilt libraries, recordings, local configs or installation reports are
included. This folder can be uploaded as the root of a GitHub repository.

## License

[MIT](LICENSE). Existing copyright attribution is preserved.
