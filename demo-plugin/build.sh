#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "$0")"
export PKG_CONFIG_PATH=/way/wayfire/lib/x86_64-linux-gnu/pkgconfig:/way/deps/lib/pkgconfig:/way/deps/lib/x86_64-linux-gnu/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}
g++ -std=c++17 -O2 -Wall -Wextra -Wno-unused-parameter -fPIC -shared -DWLR_USE_UNSTABLE demo.cpp -o libdemo.so $(pkg-config --cflags --libs wayfire libxml-2.0)
g++ -std=c++17 -O2 catalog-test.cpp -o catalog-test $(pkg-config --cflags --libs libxml-2.0)
./catalog-test
