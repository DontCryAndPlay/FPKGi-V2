#pragma once

#include <string>

// The system's on-screen keyboard (sceImeDialog), drawn by the console over the app. Its modules are resolved
// at run time (sceKernelLoadStartModule + dlsym): if anything is missing, ImeDialogOpen returns false and the
// UI uses its own keyboard. Never available on the host.
bool ImeDialogOpen(const std::string &title, const std::string &text, int maxChars);
// While open, once per frame: 0 still open, 1 confirmed (text = what was typed), -1 cancelled or failed.
int ImeDialogPoll(std::string &text);
