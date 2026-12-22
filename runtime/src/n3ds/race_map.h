// Track map on the bottom screen during races (docs/notes/30-3ds-port.md, "Track map"): the track's
// centre line as a soft ribbon and every rider as a dot, drawn over the HUD's gradient and under the HUD
// elements, in the space the HUD leaves free (middle left). MOTORACER_3DS_MAP=0 turns it off.
#pragma once
#include <cstdint>

#include "dx/d3d_gpu.h"

namespace n3ds_map {

// What one frame's replay draws (a copy goes with the recorded frame to the render thread).
struct Snap {
    const dx::gpu::TLVertex *outline = nullptr;   // static linear buffer of the current track
    const uint16_t *outline_idx = nullptr;
    uint32_t outline_n = 0;                      // indices
    const dx::gpu::TLVertex *dots = nullptr;     // this frame's rider dots (the recording arena)
    uint32_t dots_n = 0;                         // indices into dot_indices()
};

// A HUD group's box on the bottom screen (pixels).
struct Rect { float x0, y0, x1, y1; };

// Game thread, race frames only, before the frame's arena is flushed: reads the track and the riders
// from guest memory and fills `s` (empty when off or when the data is not there). `hud`: the boxes of the
// HUD groups as placed on the bottom screen this frame; the map is fitted into the space they leave.
void snapshot(Snap &s, const Rect *hud, int nhud);
// Replaying thread, on the bottom target after its background, before the HUD.
void draw(const Snap &s);

}  // namespace n3ds_map
