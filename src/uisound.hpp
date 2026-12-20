#pragma once

// UI sounds (Settings "UI sounds", on by default, and their volume): short tones synthesized here at start (no sample files, nothing of
// the system's), mixed on a thread of their own into an AudioOut port of their own, so the UI thread only queues them. Muted while a
// trailer is open; cursor moves are rate-limited (a held direction repeats fast).
enum UiSound
{
    UISND_MOVE,    // cursor in a list or a menu
    UISND_CONFIRM, // X
    UISND_BACK,    // O / closing
    UISND_OPEN,    // a page, a dialog or a menu opens
    UISND_ERROR,   // refused / failed
    UISND_START,   // the app is ready
};

void UiSoundPlay(UiSound s);
void UiSoundSetMuted(bool muted); // the trailer player: nothing plays while set
