#pragma once

#include <SDL2/SDL.h>

#ifndef APP0_DIR
#define APP0_DIR "/app0"
#endif

// Start-up screen drawn as soon as the window exists (background + app icon + progress bar),
// with text once the font is loaded, so the console never shows a black screen while loading.
void SplashInit(SDL_Window *window, SDL_Renderer *renderer);
void SplashLoadFont(); // needs the FreeType module
void SplashShow(const char *status, double progress, bool spinner = false);
void SplashDone();
// First catalog load while the splash is up: the loader runs on a joinable thread and the splash
// (status, progress, spinner) is redrawn at ~30 fps until it ends. Returns true when the lists are in.
bool SplashLoadCatalog();
