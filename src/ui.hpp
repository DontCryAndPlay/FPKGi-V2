#pragma once

#include <SDL2/SDL.h>

// Runs the whole interface until the user exits. Returns when the app should quit.
void RunUi(SDL_Window *window, SDL_Renderer *renderer);
