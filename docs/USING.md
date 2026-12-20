# Using FPKGi V2

## Controls

The same in the three UI themes (also shown in Settings, "Controls & credits").

| Button | Action |
|---|---|
| X | Install (in a list); open the game (Updates and DLC tabs); confirm |
| Square | Details; in a game's view: install the needed updates / all DLC |
| Triangle | Search & filters (Games, Updates, DLC and All lists); details in a game's view |
| Circle | Back. In a list with a search or filter active, the first press clears them; then two presses exit |
| OPTIONS | Settings (press again to close) |
| TOUCHPAD | Download queue |
| L1 / R1 | Change tab |
| D-pad / left stick | Move; L2 / R2 (or left / right) page up and down |

## Lists

Tabs for Games, Updates, DLC and All. Games are grouped with their updates and DLC (the game's view), with
covers, size and an age-rating badge once the rating is known. Installed packages are detected and can be hidden
(Settings, "Hide installed"). Sorting (name, size, region, title id) and the regions shown are in Settings.

Every update is evaluated against the console's firmware and the installed version (needed, recommended,
installed, not needed, backport, duplicate, blocked), and "install needed updates" queues the right ones. Downloads
run one after another from the queue (TOUCHPAD); an interrupted download resumes.

## Details page

Cover, title, kind and region, status badges, genre chips, the main install button, up to four screenshot
thumbnails and a **Trailer** button when the catalog has a video. Below: size, version, release date, publisher,
developer (when it differs), age-rating badge, players, users' rating, and the description. Triangle shows the
description over the whole page.

- **Screenshots:** Right moves the focus onto the thumbnails, X opens a full-screen viewer (Left / Right for the
  others, Circle back). A screenshot that cannot be loaded is hidden.
- **Description credit:** a description that comes with a source shows it under the text ("Source: Wikipedia,
  CC BY-SA 4.0"); see [METADATA-DB.md](METADATA-DB.md).
- Where the information comes from, and how to supply it yourself: [CATALOG-FORMAT.md](CATALOG-FORMAT.md) and
  [METADATA-DB.md](METADATA-DB.md).

## Related content

When a game has an update or DLC in your lists, queueing the game (from a list or the details page) offers
**Game + update + all DLC**, **Game + update**, **Choose...** (a checklist with a running total) or **Only the
game**, each with its total size. Queue order: game, update, DLC. The update offered is the one the update
evaluation marks as needed (else recommended); DLC that is installed, queued or needs a newer firmware is left out.
The details page of a game also has a block under the cover with the update status and buttons to add the update
or the DLC without the game.

## Search and filters

Triangle in a list opens **Search & filters**:

| Row | Meaning |
|---|---|
| Search | Text; every word must appear in the name or title id. Accents and case are ignored (`pokemon` finds "Pokémon", `spider man` finds "Marvel's Spider-Man"); CJK is matched as typed. Uses the console's keyboard, with a built-in one as fallback. |
| Genres | Checklist of the genres found in your lists, most common first, with counts. Any ticked genre matches. |
| Minimum rating | Any, 2, 3, 3.5, 4 or 4.5 stars. |
| Age rating | Any, or up to 3 / 7 / 12 / 16. |
| Players / modes | Single player, local multiplayer, online play, co-op, PlayStation VR (every ticked one must apply). |

Filters apply to every tab at once (Updates and DLC follow their game's data). The list header shows the active
filters, Circle clears them. Games with no data for an active filter are left out and counted as "without data":
the data comes from the catalog entries, the metadata database's `index.json` (see [METADATA-DB.md](METADATA-DB.md))
and the details pages you have opened. The app never queries the store once per game for a list.

## Trailers

A catalog entry with a `videos` attribute gets a **Trailer** button on its details page (X opens the player). The
player streams the MP4 with the console's own decoder while it downloads; nothing is saved. X play / pause, L1 / R1
or Left / Right jump 10 seconds, Circle closes. Frame rate depends on the clip (1080p60 is the heaviest case).

## Settings

OPTIONS opens the settings, grouped under titles; every row has a help text on the right.

| Group | Rows |
|---|---|
| Downloads | Download queue, Storage, delete the partial file on cancel |
| Installation | Install after download, delete after install, clean up after install |
| Appearance | UI style (classic, PS4, PS5), Language (automatic or one of 15) |
| Content | Regions (checklist), hide installed, sort by / order, "Fetch info from PlayStation Store", Reload content |
| Advanced (fold / unfold with X) | Renderer (GPU or CPU, applies at the next start), Direct Download, Install method (BGFT or AppInstUtil), PKG portal (only if `portalHost` is set), Load lists from the web, App updates (signed), Check for app update now, Debug mode |
| FPKGi V2 | Controls & credits, Exit |

Everything is saved in `config.json` ([CONFIGURATION.md](CONFIGURATION.md)).

## Debug mode and log

Settings, Advanced, **Debug mode**: writes a log of what the app does to `/data/FPKGi/fpkgi-v2.log` (the previous one
is kept as `fpkgi-v2.old.log` once it passes 4 MB). Off by default; with it off no log is written. Attach the log when you report a problem. It contains the catalog URLs you configured, so look through it
before you share it.

## GPU renderer

The app draws with the console's GPU (Piglet / OpenGL ES 2) and falls back to a software renderer if the GPU cannot
start; the choice is Settings, Advanced, Renderer, read at the next start. If a start with the GPU crashed, the next
start uses the CPU renderer and says so.
