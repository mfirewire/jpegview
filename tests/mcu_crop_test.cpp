/*  mcu_crop_test.cpp - regression cases for McuCrop.h.
 *
 *  B14 (F-L42): lossless-crop MCU alignment shrinks inward, so the crop
 *  no longer includes pixels outside the user's selection. Pinned here
 *  as pure integer logic (src/JPEGView/McuCrop.h, plain C++17, no MFC):
 *
 *      g++ -std=c++17 -Wall -Wextra -O2 -I src/JPEGView tests/mcu_crop_test.cpp -o /tmp/mcu_crop_test
 *      /tmp/mcu_crop_test
 *
 *  Cases (from the plan):
 *    (1) MCU 16, rect (10,10,100,100) -> (16,16,96,96), i.e. 80x80
 *        (the old outward code gave (0,0,112,112)).
 *    (2) MCU 8, same rect -> (16,16,96,96), i.e. 80x80.
 *    (3) Degenerate selection (0,0,5,5) -> empty (MCU 16 and MCU 8).
 *  Plus: an already-aligned rect is unchanged, exactly one MCU block
 *  survives, just under one block is empty, a non-square MCU (16x8)
 *  rounds each axis on its own grid, and rounding that crosses an edge
 *  empties the rect.
 *
 *  Exit code 0 = all checks passed, 1 = at least one failed.
 */

#include "McuCrop.h"

#include <cstdio>

namespace {

int g_failures = 0;
int g_checks = 0;

bool IsEmpty(const McuCrop::Rect& r) {
    return r.right <= r.left || r.bottom <= r.top;
}

void CheckRect(const McuCrop::Rect& got, int left, int top, int right, int bottom, const char* what) {
    ++g_checks;
    if (got.left != left || got.top != top || got.right != right || got.bottom != bottom) {
        ++g_failures;
        std::printf("FAIL  %-52s got (%d,%d,%d,%d), expected (%d,%d,%d,%d)\n",
                    what, got.left, got.top, got.right, got.bottom, left, top, right, bottom);
    }
}

void CheckEmpty(const McuCrop::Rect& got, const char* what) {
    ++g_checks;
    if (!IsEmpty(got)) {
        ++g_failures;
        std::printf("FAIL  %-52s got (%d,%d,%d,%d), expected empty\n",
                    what, got.left, got.top, got.right, got.bottom);
    }
}

} // namespace

int main() {
    using McuCrop::Rect;
    using McuCrop::TrimRectToMcuBlockSize;

    // (1) Plan case: MCU 16, (10,10,100,100) -> 80x80 at (16,16).
    CheckRect(TrimRectToMcuBlockSize(16, 16, Rect{10, 10, 100, 100}),
              16, 16, 96, 96, "MCU 16 (10,10,100,100) -> 80x80");

    // (2) Plan case: MCU 8, same rect -> 80x80 at (16,16).
    CheckRect(TrimRectToMcuBlockSize(8, 8, Rect{10, 10, 100, 100}),
              16, 16, 96, 96, "MCU 8 (10,10,100,100) -> 80x80");

    // (3) Plan case: degenerate selection -> empty.
    CheckEmpty(TrimRectToMcuBlockSize(16, 16, Rect{0, 0, 5, 5}),
               "MCU 16 (0,0,5,5) -> empty");
    CheckEmpty(TrimRectToMcuBlockSize(8, 8, Rect{0, 0, 5, 5}),
               "MCU 8 (0,0,5,5) -> empty");

    // Already MCU-aligned rects are unchanged.
    CheckRect(TrimRectToMcuBlockSize(16, 16, Rect{16, 16, 96, 96}),
              16, 16, 96, 96, "MCU 16 aligned rect unchanged");
    CheckRect(TrimRectToMcuBlockSize(8, 8, Rect{0, 0, 8, 8}),
              0, 0, 8, 8, "MCU 8 aligned rect unchanged");

    // Exactly one MCU block survives; just under one block is empty.
    CheckRect(TrimRectToMcuBlockSize(16, 16, Rect{0, 0, 16, 16}),
              0, 0, 16, 16, "MCU 16 exactly one block survives");
    CheckEmpty(TrimRectToMcuBlockSize(16, 16, Rect{0, 0, 15, 15}),
               "MCU 16 (0,0,15,15) -> empty");

    // Non-square MCU (16x8, e.g. 4:2:2): each axis rounds on its own grid.
    CheckRect(TrimRectToMcuBlockSize(16, 8, Rect{10, 10, 100, 100}),
              16, 16, 96, 96, "MCU 16x8 (10,10,100,100)");

    // Rounding that crosses an edge empties the rect.
    CheckEmpty(TrimRectToMcuBlockSize(16, 16, Rect{90, 90, 105, 105}),
               "MCU 16 (90,90,105,105) -> empty");

    std::printf("mcu_crop_test: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
