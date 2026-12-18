// The SDL3 subset the runtime uses, on libctru (docs/notes/30-3ds-port.md). STUB: replaced by the full
// implementation (input, audio, time).
#ifdef __3DS__
#include <SDL3/SDL.h>
#define SDL_MAIN_NOIMPL
#include <SDL3/SDL_main.h>
#include <3ds.h>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include "runtime.h"

namespace { char g_error[256] = ""; uint64_t t0 = 0;
uint64_t now_us() { uint64_t t = svcGetSystemTick() / (SYSCLOCK_ARM11 / 1000000); if (!t0) t0 = t; return t - t0; }
SDL_DisplayMode g_mode = [] { SDL_DisplayMode m{}; m.displayID = 1; m.format = SDL_PIXELFORMAT_BGR565; m.w = 400; m.h = 240; m.pixel_density = 1.f; m.refresh_rate = 60.f; return m; }();
int g_window_tag, g_pad_tag; }

extern "C" {
int SDL_RunApp(int argc, char *argv[], SDL_main_func mainFunction, void *) {
    static char name[] = "motoracer"; static char *dargv[] = {name, nullptr};
    if (argc <= 0 || !argv) { argc = 1; argv = dargv; }
    return mainFunction(argc, argv);
}
bool SDL_Init(SDL_InitFlags) { return true; }
bool SDL_InitSubSystem(SDL_InitFlags) { return true; }
const char *SDL_GetError(void) { return g_error; }
bool SDL_SetError(SDL_PRINTF_FORMAT_STRING const char *fmt, ...) { va_list ap; va_start(ap, fmt); vsnprintf(g_error, sizeof g_error, fmt, ap); va_end(ap); return false; }
bool SDL_ShowSimpleMessageBox(SDL_MessageBoxFlags, const char *t, const char *m, SDL_Window *) { rt::log("%s: %s\n", t ? t : "", m ? m : ""); return true; }
void SDL_free(void *p) { free(p); }
Uint64 SDL_GetTicks(void) { return now_us() / 1000; }
Uint64 SDL_GetTicksNS(void) { return now_us() * 1000; }
void SDL_Delay(Uint32 ms) { svcSleepThread(static_cast<s64>(ms) * 1000000); }
void SDL_DelayPrecise(Uint64 ns) { svcSleepThread(static_cast<s64>(ns)); }
SDL_DisplayID SDL_GetPrimaryDisplay(void) { return 1; }
SDL_DisplayID SDL_GetDisplayForWindow(SDL_Window *) { return 1; }
const SDL_DisplayMode *SDL_GetCurrentDisplayMode(SDL_DisplayID) { return &g_mode; }
SDL_Window *SDL_CreateWindow(const char *, int, int, SDL_WindowFlags) { return reinterpret_cast<SDL_Window *>(&g_window_tag); }
void SDL_DestroyWindow(SDL_Window *) {}
bool SDL_SetWindowFullscreen(SDL_Window *, bool) { return true; }
SDL_WindowFlags SDL_GetWindowFlags(SDL_Window *) { return SDL_WINDOW_FULLSCREEN; }
SDL_WindowID SDL_GetWindowID(SDL_Window *) { return 1; }
bool SDL_GetWindowSize(SDL_Window *, int *w, int *h) { if (w) *w = 400; if (h) *h = 240; return true; }
Uint64 SDL_GetPerformanceCounter(void) { return svcGetSystemTick(); }
Uint64 SDL_GetPerformanceFrequency(void) { return static_cast<Uint64>(SYSCLOCK_ARM11); }
const char *SDL_GetScancodeName(SDL_Scancode) { return ""; }
void SDL_PumpEvents(void) {}
bool SDL_PollEvent(SDL_Event *) { return false; }
bool SDL_PushEvent(SDL_Event *) { return true; }
bool SDL_HasGamepad(void) { return false; }
SDL_JoystickID *SDL_GetGamepads(int *count) { if (count) *count = 0; return static_cast<SDL_JoystickID *>(calloc(1, sizeof(SDL_JoystickID))); }
SDL_Gamepad *SDL_OpenGamepad(SDL_JoystickID) { return reinterpret_cast<SDL_Gamepad *>(&g_pad_tag); }
void SDL_CloseGamepad(SDL_Gamepad *) {}
bool SDL_GamepadConnected(SDL_Gamepad *g) { return g != nullptr; }
SDL_JoystickID SDL_GetGamepadID(SDL_Gamepad *g) { return g ? 1 : 0; }
const char *SDL_GetGamepadName(SDL_Gamepad *) { return "3DS"; }
bool SDL_GetGamepadButton(SDL_Gamepad *, SDL_GamepadButton) { return false; }
Sint16 SDL_GetGamepadAxis(SDL_Gamepad *, SDL_GamepadAxis) { return 0; }
SDL_AudioDeviceID SDL_OpenAudioDevice(SDL_AudioDeviceID, const SDL_AudioSpec *) { return 0; }
const char *SDL_GetAudioDeviceName(SDL_AudioDeviceID) { return "none"; }
bool SDL_GetAudioDeviceFormat(SDL_AudioDeviceID, SDL_AudioSpec *, int *) { return false; }
bool SDL_SetAudioPostmixCallback(SDL_AudioDeviceID, SDL_AudioPostmixCallback, void *) { return false; }
bool SDL_SetAudioDeviceGain(SDL_AudioDeviceID, float) { return false; }
SDL_AudioStream *SDL_CreateAudioStream(const SDL_AudioSpec *, const SDL_AudioSpec *) { return nullptr; }
bool SDL_SetAudioStreamGetCallback(SDL_AudioStream *, SDL_AudioStreamCallback, void *) { return false; }
bool SDL_PutAudioStreamData(SDL_AudioStream *, const void *, int) { return false; }
bool SDL_BindAudioStream(SDL_AudioDeviceID, SDL_AudioStream *) { return false; }
void SDL_UnbindAudioStream(SDL_AudioStream *) {}
void SDL_DestroyAudioStream(SDL_AudioStream *) {}
SDL_Surface *SDL_CreateSurfaceFrom(int, int, SDL_PixelFormat, void *, int) { return nullptr; }
void SDL_DestroySurface(SDL_Surface *) {}
bool SDL_SaveBMP(SDL_Surface *, const char *) { return false; }
}
#endif
