#pragma once

#include <SDL2/SDL.h>

// Frame output. Normally the app drives VideoOut itself (DisplayInit): the UI draws into a cached
// SDL surface in the framebuffer's pixel format, and DisplayPresent copies it into one of three
// registered framebuffers and queues the flip without waiting for vsync. SDL's PS4 present cleared
// the whole framebuffer, copied the window surface and then waited for the flip (~18 ms a frame).
// If VideoOut can't be set up (or download_options.txt says video=sdl), SDL's window is used.
bool DisplayInit(int width, int height); // before SDL_Init; false = use SDL's video
bool DisplayActive();
void DisplayLogStatus();

// The surface to draw into and the present call, for either path.
SDL_Surface *FrameSurface(SDL_Window *window);
void PresentFrame(SDL_Window *window);
