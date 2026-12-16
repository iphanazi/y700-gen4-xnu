// SPDX-License-Identifier: BSD-2-Clause-Patent
// TouchPointer.h (K5h): the two rotations Y700Touch applies to a contact, kept apart.
//
// - The gesture rotation: the contacts are rotated into the desktop the owner sees (TouchRotation.h pat_rotate) before TouchGesture.h,
//   so two-finger scrolling, its axis lock and the slop work in the owner's up/down/left/right. Run-time property
//   "y700-touch-gesture-rotation" (y700-rotated.js tells CGDisplayRotation); until it is told it follows the pointer rotation.
// - The pointer rotation: the space of the absolute X/Y in the HID report (TouchHid.h, 0..32767). Run-time property
//   "piano-touch-rotation" (y700-rotated.js tells MAP[CGDisplayRotation / 90] from touch-rotation-map), y700-touch-rot at boot.
//
// Why two (docs/status/k5h.md): on the 12-14 desk runs a rotated pointer was wrong at both 270 (desk-wifi-join) and 90 (m1), which a
// display that takes the absolute pointer in its own logical space cannot do (one of the two is right there). The working model (not
// yet measured: y700-rotated.js probe measures it) is that macOS 27.3 maps this device's X/Y over the panel and rotates it with the
// display itself, so the pointer stays in panel space (y700-rotated.js tells rotation 0) while the gestures still need the rotated
// desktop. Both are run-time values, so another answer is a map file away. With both rotations equal this is exactly the old
// single-rotation behaviour.
//
// Header only, integer only, no C library (kernel code).
#ifndef Y700_TOUCH_POINTER_H
#define Y700_TOUCH_POINTER_H
#include <stdint.h>
#include "TouchRotation.h"

namespace y700touch {

// The run-time property for the gesture rotation (0/90/180/270), beside TouchRotation.h's PAT_PROPERTY for the pointer.
constexpr const char *kGestureRotationProperty = "y700-touch-gesture-rotation";

struct PointerSpace {
  uint32_t gestureRot;   // the desktop the gesture code works in (its x, y and size)
  uint32_t pointerRot;   // the desktop the HID report's X/Y are scaled over
};

// A gesture-space point (desktop pixels at gestureRot) as a pointer-space point (desktop pixels at pointerRot) with that space's size:
// back to the panel (pat_unrotate), then into the pointer's desktop (pat_rotate). Out-of-range points are clamped as tabletReport does.
inline PatPoint pointerFromGesture(PointerSpace s, int32_t x, int32_t y, int32_t panelW, int32_t panelH)
{
  const uint32_t g = pat_valid(s.gestureRot) ? s.gestureRot : 0, r = pat_valid(s.pointerRot) ? s.pointerRot : 0;
  if (g == r) {   // the old single rotation: the gesture's point as it is
    const PatPoint d = pat_rotate(r, 0, 0, panelW, panelH);
    PatPoint p;
    p.width = d.width;
    p.height = d.height;
    p.x = pat_clamp(x, d.width);
    p.y = pat_clamp(y, d.height);
    return p;
  }
  const PatPoint panel = pat_unrotate(g, x, y, panelW, panelH);
  return pat_rotate(r, panel.x, panel.y, panelW, panelH);
}

}  // namespace y700touch
#endif
