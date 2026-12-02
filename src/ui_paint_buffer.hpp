#pragma once
#include <windows.h>

namespace Ui {
class PaintBuffer {
public:
    PaintBuffer(HDC target, const RECT& rect) : target(target), rect(rect) {
        if (rect.right <= rect.left || rect.bottom <= rect.top) return;
        memory = CreateCompatibleDC(target);
        if (!memory) return;
        bitmap = CreateCompatibleBitmap(target, rect.right - rect.left, rect.bottom - rect.top);
        if (bitmap) {
            previous = SelectObject(memory, bitmap);
            SetWindowOrgEx(memory, rect.left, rect.top, nullptr);
        }
    }
    ~PaintBuffer() {
        if (previous) {
            BitBlt(target, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
                memory, rect.left, rect.top, SRCCOPY);
            SelectObject(memory, previous);
        }
        if (bitmap) DeleteObject(bitmap);
        if (memory) DeleteDC(memory);
    }

    PaintBuffer(const PaintBuffer&) = delete;
    PaintBuffer& operator=(const PaintBuffer&) = delete;
    HDC dc() const { return previous ? memory : target; }

private:
    HDC target, memory{};
    RECT rect;
    HBITMAP bitmap{};
    HGDIOBJ previous{};
};
}
