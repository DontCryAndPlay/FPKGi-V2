#pragma once

#include <string>
#include <SDL2/SDL.h>

// Asynchronous cover cache: curl + stb_image decode on worker threads, scaled there to the
// size asked for, turned into textures on the UI thread (Pump), LRU-evicted.
namespace Covers
{
void Start(SDL_Renderer *renderer);
// Returns the texture when ready, nullptr while loading or on failure (draw a placeholder).
// Requests a load if needed. box is the square size the cover is drawn in.
SDL_Texture *Get(const std::string &url, int box);
// Same, but while this size is pending returns another size of the same cover if one is loaded
// (*exact = false: draw it scaled into the box).
// request=false only looks (no decode/scale queued): used while the selection is still moving.
SDL_Texture *GetOrOther(const std::string &url, int box, bool *exact, bool request = true);
bool Failed(const std::string &url, int box);
// Moves finished decodes into textures. Returns true if something new arrived.
bool Pump();
// Frees every cover texture that has finished loading (they load again when asked for): GPU memory for the trailer player.
void ReleaseTextures();
// Drop pending requests that were not drawn recently (call when the list scrolls a lot).
void TrimQueue();
// While a trailer plays nothing new is fetched or decoded (the decoder wants the CPU); requests wait in the queue.
void SetPaused(bool paused);
} // namespace Covers
