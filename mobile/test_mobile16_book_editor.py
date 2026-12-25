#!/usr/bin/env python3
"""Compile and run the actual IME inset calculation used by the restored Qt source."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

root = Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory() as tmp:
    cc = Path(tmp) / 'inset_test.cc'
    exe = Path(tmp) / 'inset_test'
    cc.write_text(r'''
#include "common/android/keyboard_inset_geometry.h"
#include <cassert>
#include <limits>
int main() {
    using keyboard_inset::bottomMargin;
    assert(bottomMargin(400, 800, 0, 0, 0, 0) == 0); // visible before geometry arrives
    assert(bottomMargin(400, 800, 0, 500, 400, 300) == 300);
    assert(bottomMargin(800, 400, 0, 220, 800, 180) == 180); // landscape
    assert(bottomMargin(400, 500, 0, 500, 400, 300) == 0); // adjustResize
    assert(bottomMargin(400, 800, 80, 400, 240, 180) == 0); // floating
    assert(bottomMargin(400, 800, 0, 0, 400, 800) <= 640); // retain navigation
    assert(bottomMargin(400, 100, 0, 0, 400, 100) == 0);
    assert(bottomMargin(400, 800, 0, -1, 400, 301) == 0);
    assert(bottomMargin(400, 800, 0, std::numeric_limits<double>::quiet_NaN(), 400, 300) == 0);
    // Text -> numeric -> hidden: transient empty rect cannot blank the form.
    assert(bottomMargin(400, 800, 0, 480, 400, 320) == 320);
    assert(bottomMargin(400, 800, 0, 0, 0, 0) == 0);
    assert(bottomMargin(400, 800, 0, 560, 400, 240) == 240);
    for (int h = 160; h <= 1600; h += 20)
        for (int y = 0; y < h + 100; y += 10) {
            int margin = bottomMargin(400, h, 0, y, 400, 500);
            assert(margin >= 0 && margin <= h - 160);
        }
}
''')
    subprocess.run([os.environ.get('CXX', 'g++'), '-std=c++17', '-Wall', '-Wextra', '-Werror',
                    '-I', str(root / 'source'), str(cc), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print('PASS: real C++ inset geometry, empty/docked/floating/resized/landscape and navigation bounds')
