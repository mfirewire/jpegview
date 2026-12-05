/*  McuCrop.h - lossless-crop MCU alignment, shrunk inward.
 *
 *  F-L42: TrimRectToMCUBlockSize used to expand the crop box outward
 *  (left/top rounded down, right/bottom rounded up), so a lossless crop
 *  included pixels outside the user's selection. The box is now shrunk
 *  inward: left/top round up to the MCU grid, right/bottom round down.
 *  Inward rounding keeps the box MCU-aligned, which is what
 *  TJXOPT_PERFECT | TJXOPT_CROP in JPEGLosslessTransform::PerformCrop
 *  requires, and it can never push an edge outside the image, so the
 *  old over-width/height correction is gone.
 *
 *  The rounding is plain integer math with no MFC dependency, so the
 *  Linux test (tests/mcu_crop_test.cpp) pins it directly. CJPEGImage::
 *  TrimRectToMCUBlockSize is a thin forwarder over it.
 */

#pragma once

namespace McuCrop {

// A rectangle in image coordinates, right/bottom exclusive like CRect.
struct Rect {
    int left;
    int top;
    int right;
    int bottom;
};

// Shrinks rect inward to the MCU grid of nBlockWidth x nBlockHeight:
// left/top round up, right/bottom round down. The result may be empty
// (width or height <= 0) when the selection is smaller than one MCU
// block, or when the rounding crosses an edge; the caller must check
// for that before cropping.
inline Rect TrimRectToMcuBlockSize(int nBlockWidth, int nBlockHeight, Rect rect) {
    rect.left = (rect.left + (nBlockWidth - 1)) & ~(nBlockWidth - 1);
    rect.top = (rect.top + (nBlockHeight - 1)) & ~(nBlockHeight - 1);
    rect.right = rect.right & ~(nBlockWidth - 1);
    rect.bottom = rect.bottom & ~(nBlockHeight - 1);
    return rect;
}

} // namespace McuCrop
