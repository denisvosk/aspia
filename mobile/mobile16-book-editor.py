#!/usr/bin/env python3
"""Keep Android book forms visible during asynchronous IME geometry changes."""
from pathlib import Path
import sys

def once(path, old, new):
    text = path.read_text(encoding='utf-8')
    if text.count(old) != 1:
        raise RuntimeError(f'{path}: expected one anchor {old[:80]!r}')
    path.write_text(text.replace(old, new), encoding='utf-8')

def apply(root):
    common = root / 'source/common/android'
    # This header has no Qt dependency; the exact production calculation is exercised
    # by the native regression test, including empty/floating/transient rectangles.
    (common / 'keyboard_inset_geometry.h').write_text('''#ifndef COMMON_ANDROID_KEYBOARD_INSET_GEOMETRY_H
#define COMMON_ANDROID_KEYBOARD_INSET_GEOMETRY_H

#include <algorithm>
#include <cmath>

namespace keyboard_inset {
inline int bottomMargin(double width, double height, double x, double y,
                        double keyboard_width, double keyboard_height)
{
    // QInputMethod::keyboardRectangle is in logical WINDOW coordinates.
    // An unknown or floating IME must never collapse the entire form.
    if (!std::isfinite(width) || !std::isfinite(height) || !std::isfinite(x) ||
        !std::isfinite(y) || !std::isfinite(keyboard_width) || !std::isfinite(keyboard_height) ||
        width <= 0 || height <= 0 || keyboard_width <= 0 || keyboard_height <= 0 || y < 0)
        return 0;
    const double overlap_width = std::min(width, x + keyboard_width) - std::max(0.0, x);
    if (overlap_width < width * 0.8 || y >= height || y + keyboard_height < height - 1.0)
        return 0; // floating keyboard, or Android already resized the window
    // Preserve a usable app bar and form even during a malformed/full-screen IME transition.
    return static_cast<int>(std::ceil(std::max(0.0, std::min(height - y, height - 160.0))));
}
}
#endif
''', encoding='utf-8')
    cc = common / 'keyboard_inset.cc'
    once(cc, '#include "common/android/keyboard_inset.h"',
         '#include "common/android/keyboard_inset.h"\n#include "common/android/keyboard_inset_geometry.h"')
    once(cc, '''        // The keyboard rectangle is in physical pixels.
        const int keyboard_top =
            qRound(input_method->keyboardRectangle().top() / window_->devicePixelRatioF());
        const int window_bottom = window_->mapToGlobal(QPoint(0, window_->height())).y();
        inset = qMax(0, window_bottom - keyboard_top);''', '''        const QRectF keyboard = input_method->keyboardRectangle();
        inset = keyboard_inset::bottomMargin(window_->width(), window_->height(),
            keyboard.x(), keyboard.y(), keyboard.width(), keyboard.height());''')
    once(cc, '''    // Scrolling by the exact overlap also pulls a field left too high back down to the keyboard.
    const QWidget* focus = QApplication::focusWidget();
    const QWidget* viewport = area->viewport();
    const int viewport_bottom = viewport->mapToGlobal(QPoint(0, viewport->height())).y();
    const int field_bottom = focus->mapToGlobal(QPoint(0, focus->height())).y();
    const int delta = field_bottom + kScrollMargin - viewport_bottom;
    if (delta == 0)
        return;

    QScrollBar* bar = area->verticalScrollBar();
    bar->setValue(bar->value() + delta);''', '''    // Move only when the field is clipped; switching fields must not jump a visible form.
    if (QWidget* focus = QApplication::focusWidget())
        area->ensureWidgetVisible(focus, 0, kScrollMargin);''')

if __name__ == '__main__':
    apply(Path(sys.argv[1]).resolve())
    print('Mobile16: bounded logical IME inset and visible book editor fields')
