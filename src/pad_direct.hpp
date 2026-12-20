#pragma once

// Left stick from the pad itself, in SDL's axis range (-32768..32767). False if unavailable.
bool PadDirectLeftStick(int *x, int *y);
