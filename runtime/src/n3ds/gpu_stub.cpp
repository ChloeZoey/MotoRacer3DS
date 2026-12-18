// STUB GPU backends (replaced by the citro3d backend): host::gpu and dx::gpu do nothing.
#include "host/host_gpu.h"
#include "dx/d3d_gpu.h"
namespace host::gpu {
void present_rgba(const uint32_t *, uint32_t, uint32_t, const Crop &) {}
void present_rgb16(const uint8_t *, uint32_t, uint32_t, uint32_t, bool) {}
void apply_vsync() {}
Crop widescreen_vote(bool, uint32_t game_w, uint32_t game_h) { return Crop{0, 0, game_w, game_h}; }
void set_game_size(uint32_t, uint32_t) {}
bool window_to_game(float, float, int *, int *) { return false; }
uint32_t render_scale(uint32_t, uint32_t) { return 1; }
}
namespace dx::gpu {
bool init() { return false; }
void set_target(Surface *) {}
uint32_t add_vertices(const TLVertex *, uint32_t) { return 0; }
void execute_buffer_locked(uint32_t, uint32_t) {}
bool direct_span(uint32_t, uint32_t, DirectSpan *) { return false; }
bool direct_process(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t *) { return false; }
void execute_done(uint32_t) {}
void draw(const uint32_t *, Surface *, uint32_t, uint32_t, const uint16_t *, uint32_t) {}
void clear(uint32_t, uint32_t, float) {}
void sync_to_cpu(Surface *) {}
void cpu_wrote(Surface *) {}
void surface_destroyed(Surface *) {}
bool present_flip(Surface *) { return false; }
bool present_blt(Surface *, Surface *, int32_t, int32_t, uint32_t, uint32_t) { return false; }
}
