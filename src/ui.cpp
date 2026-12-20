#include "ui.hpp"
#include "uisound.hpp"
#include "gpu.hpp"
#include "render.hpp"
#include "config.hpp"
#include "content.hpp"
#include "covers.hpp"
#include "pad_direct.hpp"
#include "i18n.hpp"
#include "display.hpp"
#include "http.hpp"
#include "download.hpp"
#include "filters.hpp"
#include "ime.hpp"
#include "gfx.hpp"
#include "installer.hpp"
#include "install_paths.hpp"
#include "log.hpp"
#include "metadata.hpp"
#include "portal.hpp"
#include "regions.hpp"
#include "related.hpp"
#include "selfupdate.hpp"
#include "system.hpp"
#include "tasks.hpp"
#include "updates_eval.hpp"
#include "video.hpp"
#include "util.hpp"

#include "assets.hpp"
#include "threads.hpp"

#include <orbis/libkernel.h>
#include <stdio.h>
#include <algorithm>
#include <atomic>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#define APP_VERSION "2.00"
#ifndef APP0_DIR
#define APP0_DIR "/app0"
#endif

#ifdef HOST_SMOKE
bool HostSmokeTick(SDL_Window *window); // tests/hostsmoke: scripted input + screenshots
static std::set<SDL_Texture *> s_themeTextures; // alive theme textures: destroying one twice aborts the smoke run
#endif

static void DestroyThemeTexture(SDL_Texture *t)
{
#ifdef HOST_SMOKE
    if (!s_themeTextures.erase(t))
    {
        printf("HOSTSMOKE FAIL: theme texture %p destroyed twice\n", (void *)t);
        fflush(stdout);
        abort();
    }
#endif
    RDestroyTexture(t);
}

namespace
{
const int W = 1920;
const int H = 1080;

const int LIST_X = 60;
const int LIST_Y = 165;
const int LIST_W = 1800;
const int LIST_H = 790;
const int ROW_H = 96;
const int ROWS = 8;
const int THUMB = 80;
const int BIG_COVER = 440;
const int DETAILS_COVER = 340; // smaller on the details page: the description gets the room

const Rgba C_TEXT = {240, 241, 246, 255};
const Rgba C_DIM = {165, 171, 188, 255};
const Rgba C_ACCENT = {0, 140, 255, 255};
const Rgba C_GOOD = {70, 200, 120, 255};
const Rgba C_WARN = {240, 170, 50, 255};
const Rgba C_BAD = {235, 80, 80, 255};
const Rgba C_NEUTRAL = {110, 116, 132, 255};
const Rgba C_PANEL = {18, 21, 32, 235};

// SDL joystick button numbers of the PS4 port (see samples/SDL2 Game.h).
enum PadButton
{
    PAD_CROSS = 0,
    PAD_CIRCLE = 1,
    PAD_SQUARE = 2,
    PAD_TRIANGLE = 3,
    PAD_L1 = 4,
    PAD_R1 = 5,
    PAD_OPTIONS = 9,
    PAD_L3 = 11,
    PAD_R3 = 12,
    PAD_UP = 13,
    PAD_DOWN = 14,
    PAD_LEFT = 15,
    PAD_RIGHT = 16,
    PAD_TOUCH = 17,
    PAD_L2 = 18,
    PAD_R2 = 19
};

enum Key
{
    K_NONE,
    K_UP,
    K_DOWN,
    K_LEFT,
    K_RIGHT,
    K_CROSS,
    K_CIRCLE,
    K_SQUARE,
    K_TRIANGLE,
    K_L1,
    K_R1,
    K_L2,
    K_R2,
    K_OPTIONS,
    K_TOUCH
};

enum Screen
{
    SCR_LOADING,
    SCR_BROWSE,
    SCR_GAME,
    SCR_DETAILS,
    SCR_DOWNLOADS,
    SCR_SETTINGS,
    SCR_DISKS,
    SCR_CREDITS,
    SCR_FILTERS, // search & filters of the browse lists
    SCR_KEYBOARD, // built-in keyboard (when the system's IME dialog isn't available)
    SCR_PLAYER    // trailer player (full screen)
};

enum Tab
{
    TAB_GAMES,
    TAB_UPDATES,
    TAB_DLCS,
    TAB_ALL,
    TAB_COUNT
};

const char *kTabNames[TAB_COUNT] = {"Games", "Updates", "DLCs", "All"};

enum IconKind
{
    ICON_CROSS,
    ICON_CIRCLE,
    ICON_SQUARE,
    ICON_TRIANGLE,
    ICON_TEXT
};

struct Group
{
    std::string titleId;
    std::string name;
    std::string cover;
    int baseIndex = -1;            // catalog index of the game itself, -1 if not in the catalog
    std::vector<int> items;        // catalog indices (visible ones)
    std::vector<UpdateEval> evals; // parallel to items (updates only)
    uint64_t size = 0;
    int installable = 0;           // updates: Needed + Recommended
    int blocked = 0;               // updates: Not for your FW
};

struct TabView
{
    std::vector<int> items;    // flat tabs (after the search & filters)
    std::vector<Group> groups; // Updates / DLCs (after the search & filters)
    std::vector<int> allItems; // before them
    std::vector<Group> allGroups;
    int noData = 0;            // left out only because a metadata filter has no data for them
    int cursor = 0;
    int scroll = 0;
};

enum
{
    CONFIRM_STATIC = 1,
    CONFIRM_LIVE = 2
};

struct Confirm
{
    bool active = false;
    std::string title;
    std::vector<std::string> lines;
    std::function<void()> onYes;
    bool info = false; // one "OK" button; X and Circle both close it and run onYes
    // A list of choices instead of Yes / No (Up/Down, X picks one, Circle closes).
    std::vector<std::string> options;
    std::vector<std::string> optionSizes; // shown on the right of each choice ("" = none)
    std::vector<std::function<void()>> optionFns;
    // A checklist (X ticks a row; the last row is the "Add to queue" button). baseBytes is always in the total.
    std::vector<std::string> checks;
    std::vector<uint64_t> checkBytes;
    std::vector<std::string> checkNotes; // instead of the sizes when set (and no "Total")
    std::string checkButton;             // "" = "Add to queue"
    std::vector<bool> checked;
    uint64_t baseBytes = 0;
    std::function<void(const std::vector<bool> &)> onChecked;
    size_t minChecked = 0; // rows that must stay ticked (Apply and unticking the last one are refused)
    std::string minCheckedHint;
    int cursor = 0, scroll = 0;
};

// How a Settings row looks and what X does with it (the value is drawn the same way in every row of a kind).
enum
{
    ROW_VALUE = 0,     // On/Off or one of a few values: X / Right next, Left previous
    ROW_OPEN,          // opens a screen or a list; the value is a summary
    ROW_ACTION,        // does something now; no value
    ROW_HEADER,        // section title, never focused
    ROW_HEADER_TOGGLE, // section title that X folds / unfolds
};

struct SettingRow
{
    std::string label;
    std::string value;
    std::string help;
    std::function<void(int dir)> change; // dir: +1 (X / right) or -1 (left)
    int kind;                            // ROW_*; 0 (ROW_VALUE) when left out of the braces
};

class Ui
{
public:
    Ui(SDL_Window *window, SDL_Renderer *renderer) : m_window(window), m_r(renderer) {}
    void Run();

private:
    // --- setup / data ---
    void LoadBase();
    void RebuildViews();
    bool RegionAllowed(const std::string &region) const;
    std::vector<std::string> RegionOptions();
    std::string RegionSummary();
    void ShowRegionChoice();
    bool IsBaseKind(int kind) const { return kind != KIND_UPDATES && kind != KIND_DLC; }
    bool AppInstalledCached(const std::string &titleId);
    std::string InstalledVersionCached(const std::string &titleId);
    std::string ItemContentId(const Item &it);   // catalog field, [CONTENT-ID] in name/URL, downloaded pkg; cached
    bool DlcInstalledCached(const Item &it);     // /user/addcont/<id>/<label>/ac.pkg (also on extended storage)
    bool ItemInstalled(const Item &it);          // game/app on the console, or that DLC
    void RefreshInstalledState();                // after an install: re-read and re-evaluate
    void SortItems(std::vector<int> &items);
    void BuildGroups(int kind, std::vector<Group> &out);
    void EvaluateGroup(Group &g, bool log);
    double ItemRequiredFw(const Item &item) const;

    // --- actions ---
    void OpenGame(const Group &g, int kind);
    void OpenDetails(int itemIndex);
    void RequestInstall(int itemIndex, const UpdateEval *eval);
    void EnqueueItems(const std::vector<int> &items, const std::string &what, bool tryAnyway = false);
    void InstallGroupBatch();
    // Related content (the game's update and DLCs in the catalog), see related.hpp.
    RelatedPlan PlanFor(int gameIndex);
    void QueueGame(int itemIndex, const std::string &name); // with the "add its update and DLCs too?" dialog
    void ShowRelatedChoice(int game, const RelatedPlan &plan, const std::string &name); // Choose... checklist
    void UpdateDetailsRelated();
    std::vector<int> DetailsRelatedButtons() const; // 0 update, 1 all DLCs, 2 choose
    void DetailsRelatedAction(int button);
    void AskExit();
    // --- search & filters of the browse lists (filters.hpp) ---
    void ApplyFilters();     // allItems/allGroups -> items/groups of every tab
    void FiltersChanged();   // after the user changed them: back to the top of each list
    void ClearFilters();
    void OpenFilters();
    void OpenKeyboard();
    void ShowGenreChoice();
    void ShowModeChoice();
    const FilterMeta &FilterMetaOf(const std::string &titleId, int baseIndex);
    std::vector<SettingRow> BuildFilterRows();
    std::string FilterSummary(); // active filters in one line ("" when none)
    void HandleFilters(Key key);
    void HandleKeyboard(Key key);
    void DrawFilters();
    void DrawKeyboard();
    void DrawFilterLine();
    void Toast(const std::string &text, int ms = 2500);
    void ShowConfirm(const std::string &title, const std::vector<std::string> &lines, std::function<void()> onYes);

    // --- input ---
    void PollInput();
    void PressKey(Key key);
    void HandleKey(Key key);
    void HandleKeyInner(Key key);
    bool ToastIsRefusal(const std::string &toast) const;
    void HandleBrowse(Key key);
    void HandleGame(Key key);
    void HandleDetails(Key key);
    void HandleDownloads(Key key);
    void HandleSettings(Key key);
    void MoveCursor(int &cursor, int &scroll, int count, int delta, int visible);

    // --- drawing ---
    void Render();
    void DrawScene(uint64_t &t1, uint64_t &t2);
    void DrawHeader(const std::string &subtitle);
    void DrawFooter(const std::vector<std::pair<IconKind, std::string>> &hints);
    void DrawBrowse();
    void DrawGame();
    void DrawDetails();
    struct DetailsAction
    {
        std::string label;
        bool enabled = true;
        bool warn = false;
        std::string why; // toast when it can't be done
    };
    DetailsAction DetailsPrimary();
    void DrawDownloads();
    void DrawSettings();
    void DrawDisks();
    void DrawCredits();
    void DrawLoading();
    // parts: CONFIRM_STATIC (dim, panel, title, text) | CONFIRM_LIVE (rows, totals, hints).
    void DrawConfirm(int parts);
    void DrawChoices(int parts);
    void DrawToast();
    void DrawMiniStatus();
    void DrawItemRow(int itemIndex, int x, int y, int w, int h, bool selected, const UpdateEval *eval);
    void DrawGroupRow(const Group &g, int kind, int x, int y, int w, int h, bool selected);
    // requestBox: size asked from the cover cache (0 = box); a different size is stretched into box.
    // The big cover of the focused entry is only requested once the selection rests (kSelectionRestMs).
    void DrawCover(const std::string &url, int x, int y, int box, int requestBox = 0);
    void DrawRowFrame(int x, int y, int w, int h, bool selected);
    void DrawScrollbar(int count, int scroll, int visible, int listX, int listY, int listW, int listH);
    // --- themes (Classic / PS4 / PS5): only drawing and layout differ ---
    void ApplyTheme();
    void BuildThemeBackground();
    void DrawBackground();
    void DrawPanel(int x, int y, int w, int h);
    void DrawFocus(int x, int y, int w, int h);
    int FocusY(int targetY, int context);
    void DrawTabs();
    void DrawTabIcon(int tab, int x, int cy, Rgba c);
    void DrawCard(const std::string &cover, const std::string &title, const std::vector<std::pair<std::string, std::string>> &lines,
                  const std::vector<std::pair<std::string, Rgba>> &badges);
    int GameRows() const { return (m_lay.card ? m_lay.rows : m_lay.rows - 1) - (m_everything.empty() ? 0 : 1); }
    void ComputeEverything();
    void InstallEverything();
    int DrawBadge(int rightX, int y, const std::string &text, Rgba color);
    int DrawAgeBadge(int rightX, int y, const std::string &rating, bool compact); // coloured by class, white text
    int AgeBadgeWidth(const std::string &rating, bool compact);
    void DrawIcon(int cx, int cy, IconKind kind, const std::string &text);
    // size / gap: 0 / -1 = the theme's. Returns the x after the hint and its gap.
    int DrawHint(int x, int y, IconKind kind, const std::string &label, int labelSize = 0, int gap = -1);
    int MeasureHint(IconKind kind, const std::string &label, int labelSize, int gap);
    void DrawProgressBar(int x, int y, int w, int h, double fraction, Rgba color);
    int DrawWrapped(int x, int y, const std::string &text, int size, Rgba color, int maxWidth, int maxLines);
    void DrawDescription(const std::string &lead, const std::string &text, bool loading, int x, int y, int w, int h, int size);
    int DrawChips(int x, int y, const std::vector<std::string> &chips, int maxW);
    // A screenshot fitted into the rectangle (placeholder + spinner while it loads); fetches are logged once.
    bool DrawShot(const std::string &url, int x, int y, int w, int h, int box);
    void DrawShotViewer(const GameMeta &meta);
    // "Source: Wikipedia, CC BY-SA 4.0" under a description that needs the credit; returns the height used.
    int DrawDescriptionCredit(const GameMeta &meta, int x, int y, int w);
    std::vector<SettingRow> BuildSettings();
    void SettingsFixView(const std::vector<SettingRow> &rows);

    SDL_Window *m_window;
    SDL_Renderer *m_r;
    SDL_Joystick *m_pad = nullptr;
    SDL_Texture *m_base = nullptr;   // Classic: background + panels
    SDL_Texture *m_themeBg = nullptr; // PS4 waves (scrolled) / PS5 gradient
    // PS4 waves pre-blended with the panel / row-frame colours, in the window's pixel format: every
    // frame is opaque row copies from these (no blending, no layer rebuild when the waves move).
    SDL_Texture *m_wave[3] = {nullptr, nullptr, nullptr}; // plain, under a panel, under a row frame
    SDL_Texture *MakeOpaqueTexture(SDL_Surface *s);
    void BlitWave(int variant, int x, int y, int w, int h);
    void DrawPs4Background(bool panel);
    Font m_font;

    enum Theme
    {
        TH_CLASSIC,
        TH_PS4,
        TH_PS5
    };
    struct Layout
    {
        int listX, listY, listW, listH, rowH, rowGap, rows, thumb;
        bool card;
        int cardX, cardY, cardW, cardH;
    };
    Theme m_theme = TH_CLASSIC;
    Theme m_bgTheme = TH_CLASSIC; // theme m_themeBg was built for
    Layout m_lay = {LIST_X, LIST_Y, LIST_W, LIST_H, ROW_H, 0, ROWS, THUMB, false, 0, 0, 0, 0};
    float m_focusY = -1.0f;
    float m_focusFrom = 0;
    int m_focusTo = 0;
    int64_t m_focusStartMs = 0;
    int m_focusContext = -1;
    bool m_animating = false;
    bool m_showAdvanced = false;  // Settings: technical rows
    size_t m_regionScanned = (size_t)-1;      // catalog size the extra region codes were read for
    std::set<std::string> m_catalogRegions;   // every region code of the catalogs
    int m_lastDrawnScreen = -1;   // screen changes start a short fade-in
    int64_t m_fadeStart = 0;
    bool m_spinner = false;       // a spinner was drawn in the last frame: redraw at ~30 fps
    int64_t m_lastSpinFrame = 0;
    int64_t m_lastAnimFrame = 0;
    // Static layer: background + panels + idle row frames composed once into a target texture and
    // copied opaque each frame (alpha blending is what the software renderer can't afford at 1080p).
    SDL_Texture *m_layer = nullptr;
    // CPU renderer: while a dialog is open, what is behind it (and its static part) is drawn once into
    // this texture and copied each frame; blending the dim and the panel over 1080p every frame cost
    // ~180 ms on the console (related-content checklist at 5 fps).
    SDL_Texture *m_backdrop = nullptr;
    std::string m_backdropKey;
    int m_confirmGen = 0;
    bool m_layerFailed = false;
    std::string m_layerKey;
    bool m_cardBaked = false, m_rowsBaked = false; // what the current layer already contains
    int m_waveOff = 0;            // PS4 waves offset; moves only while idle
    int64_t m_lastInputMs = 0;
    int64_t m_lastFrameMs = 0;
    int64_t m_selChangeMs = 0;   // last cursor move (big covers wait until it rests)
    bool m_restPending = false;  // a frame is owed once the selection rests
    static const int kSelectionRestMs = 150;
    // Render timing, logged every 10 s.
    uint64_t m_tLayer = 0, m_tCopy = 0, m_tContent = 0, m_tPresent = 0, m_tDialog = 0;
    int m_tFrames = 0, m_tRecompose = 0, m_tAnimFrames = 0, m_tSpinFrames = 0;
    int64_t m_tSince = 0;
    void ComposeLayer(const std::string &key, bool panel);
    void DrawStaticFrames();
    Screen m_settingsReturn = SCR_BROWSE;
    bool m_updateCheckStarted = false;
    bool m_manualUpdateCheck = false;
    bool m_gpuToastShown = false;
    uint64_t m_free = 0;
    int64_t m_freeAt = 0;
    uint64_t FreeSpaceCached(bool now = false); // "renderer": "gpu" fell back to the CPU this session
    void PollSelfUpdate();
    void EnterBrowse(); // catalog loaded: build the views and show the lists
    void ShowWelcome(); // first run only
    void PrefetchNextPage();

    bool m_running = true;
    bool m_dirty = true;
    Screen m_screen = SCR_LOADING;
    std::string m_toastKey; // the English text of the current toast (UI sound "error" for refusals)
    Screen m_detailsReturn = SCR_BROWSE;
    Screen m_downloadsReturn = SCR_BROWSE;
    int m_tab = TAB_GAMES;
    TabView m_views[TAB_COUNT];

    // game view
    Group m_game;
    int m_gameKind = KIND_UPDATES;
    std::vector<int> m_gameOrder; // indices into m_game.items
    int m_gameCursor = 0, m_gameScroll = 0; // cursor -1 = the "Install everything needed" button
    std::set<std::string> m_updateTitles; // installed games with a needed update
    TaskStatus m_frameStatus;             // task state read once per frame (row badges)
    std::vector<int> m_everything;          // catalog indices that button queues
    uint64_t m_everythingBytes = 0;

    int m_detailsItem = -1;
    UpdateEval m_detailsEval;
    bool m_detailsHasEval = false;
    bool m_detailsAdvanced = false; // Square: technical info instead of the friendly facts
    bool m_descExpanded = false;     // Triangle: the description over the whole page
    int m_descScroll = 0, m_descMaxScroll = 0; // in lines
    std::string m_descKey;           // text + width + size + language the lines below were wrapped for
    std::vector<std::string> m_descLines; // "" = gap between paragraphs
    size_t m_descLeadLines = 0;           // from this line on: the dim notes (age rating details, features)
    RelatedPlan m_detailsRelated;         // the game's update and DLCs (base kinds only)
    int m_detailsFocus = 0;               // 0 = the main button, 1.. = DetailsRelatedButtons()
    int m_shotFocus = -1;                 // a screenshot thumbnail next to the main button has the focus (0..3)
    bool m_trailerFocus = false;          // the "Trailer" button next to the main button has the focus
    // Trailer player (video.hpp): the frame size for the aspect, last input for the controls overlay.
    int m_playerW = 0, m_playerH = 0;
    int64_t m_playerInputMs = 0;
    int64_t m_playerStatsMs = 0, m_playerConvertMs = 0; // once-a-second counters of the player screen
    int m_playerDecoded = 0, m_playerLate = 0, m_playerConverted = 0, m_playerDraws = 0;
    uint64_t m_playerVblanks = 0;
    bool m_playerZeroCopy = false;        // a zero-copy frame was converted since the player opened
    std::string m_playerTitle;
    VideoInfo m_playerVideo;
    void FreeThemeBackground();
    void OpenTrailer();
    void ClosePlayer();
    void ReopenTrailerWithoutZeroCopy();
    void HandlePlayer(Key key);
    void DrawPlayer();
    int m_shotViewer = -1;                // that screenshot over the whole screen (Left/Right for the others)
    std::map<std::string, int> m_shotLog; // "box|url" -> 1 asked, 2 result logged
    std::set<std::string> m_shotFailed;   // screenshot URLs that failed this session: hidden, never asked again
    std::vector<int> ShotIndices(const GameMeta &meta) const; // the screenshots to show (not failed), at most 4

    int m_settingsCursor = 0, m_settingsScroll = 0;

    FilterState m_filter;
    int m_filterCursor = 0;
    std::unordered_map<std::string, FilterMeta> m_filterMeta; // by title id, for the current data and language
    unsigned m_filterMetaGen = 0;
    std::string m_filterMetaLang;
    bool m_imeOpen = false;            // the system keyboard is up: pad input is ignored
    std::string m_kbdText, m_kbdBefore; // built-in keyboard: the text, and the search to restore on Circle
    int m_kbdRow = 1, m_kbdCol = 0;
    std::vector<DiskInfo> m_disks;

    Confirm m_confirm;
    std::string m_toast;
    int64_t m_toastUntil = 0;
    int64_t m_exitPressAt = 0;

    Key m_heldKey = K_NONE;
    int64_t m_heldSince = 0, m_lastRepeat = 0;
    // The PS4 SDL port sends both a d-pad button and a hat event for one press: once a d-pad
    // button event has been seen, hat events are ignored; a direction repeated within 40 ms is too.
    bool m_dpadButtons = false;
    Key m_lastDir = K_NONE;
    int64_t m_lastDirMs = 0;
    int m_stickX = 0, m_stickY = 0; // left stick axes (centred)
    int m_stickCenterX = 0, m_stickCenterY = 0, m_stickLastRawX = 0, m_stickLastRawY = 0, m_stickLogs = 0;
    bool m_stickCalibrated = false;
    int64_t m_stickLastLogMs = 0, m_stickPushMs = 0;
    void PollStick();
    Key m_stickDir = K_NONE;        // direction the stick is held in
    int64_t m_lastStatusDraw = 0;
    int64_t m_lastPadCheck = 0;
    bool m_wasBusy = false;
    int m_lastDone = 0, m_lastFailed = 0;

    std::unordered_map<std::string, int> m_appExists;          // -1 unknown, 0/1
    std::unordered_map<std::string, std::string> m_appVersion;
    std::unordered_map<std::string, std::string> m_itemContentId;          // by URL
    std::unordered_map<std::string, std::set<std::string>> m_dlcInstalled; // title id -> installed labels
    int m_installRefreshes = 0;   // re-reads still due after an install (the console may update appmeta late)
    int64_t m_nextInstallRefresh = 0;
    std::map<std::string, int> m_baseByTitle;                  // title id -> catalog index
};

// ----------------------------------------------------------------------------------------
// Setup

// Last UI_TRACE label and frame count, for the watchdog thread: if the main loop stops moving,
// the log says where it stands (the console gives no backtrace).
// The update evaluation's reason in the UI language (updates_eval.cpp keeps the English one for the log).
static std::string ReasonText(const UpdateEval &e) { return e.reasonKey.empty() ? e.reason : TFv(e.reasonKey.c_str(), e.reasonArgs); }

static std::atomic<const char *> g_uiLastTrace("start");
static const unsigned kUiTraceRing = 64;
static std::atomic<const char *> g_uiTraceRing[kUiTraceRing];
static std::atomic<unsigned> g_uiTraceNext(0);
static std::atomic<long> g_uiLoopCount(0);

static void StartUiWatchdog()
{
    StartThread("ui watchdog", []() {
        long last = -1;
        int stuckFor = 0;
        while (true)
        {
            SleepMs(2000);
            long now = g_uiLoopCount.load();
            if (now == last)
            {
                stuckFor += 2;
                if (stuckFor <= 20)
                {
                    // klog first, without locks or malloc: if the heap or log lock is what's stuck,
                    // LogFmt below never returns, and this line says who holds it.
                    char line[256];
                    uintptr_t heap = LibcHeapLockOwner(), files = LibcFileLockOwner();
                    snprintf(line, sizeof(line),
                             "[FPKGiV2] UI watchdog: stuck %d s at \"%s\" (frame %ld); heap lock: %s, file lock: %s, heap locks %lu\n",
                             stuckFor, g_uiLastTrace.load(), now, ThreadNameOf(heap), ThreadNameOf(files), LibcHeapLockCount());
                    sceKernelDebugOutText(0, line);
                    LogFmt(LOG_WARN, "UI watchdog: main loop stuck %d s at \"%s\" (frame %ld)", stuckFor,
                           g_uiLastTrace.load(), now);
                    if (stuckFor == 2)
                    {
                        // The steps before it, oldest first.
                        unsigned end = g_uiTraceNext.load();
                        for (unsigned i = end > kUiTraceRing ? end - kUiTraceRing : 0; i < end; i++)
                        {
                            const char *step = g_uiTraceRing[i & (kUiTraceRing - 1)].load();
                            if (step)
                                LogFmt(LOG_WARN, "UI watchdog: step %u: %s", i, step);
                        }
                    }
                }
            }
            else
                stuckFor = 0;
            last = now;
        }
    });
}

// The UI's steps go to an in-memory ring (string literals, no locks), dumped only by the watchdog when the loop is stuck: logging the first
// 8 frames step by step (~85 lines a frame, each a file open/write/close under the log lock) stalled the start-up by ~3 s.
#define UI_TRACE(what)                                                                                                   \
    do                                                                                                                   \
    {                                                                                                                    \
        g_uiLastTrace.store(what);                                                                                       \
        g_uiTraceRing[g_uiTraceNext.fetch_add(1) & (kUiTraceRing - 1)].store(what);                                      \
    } while (0)

void Ui::LoadBase()
{
    SDL_Surface *base = SDL_CreateRGBSurfaceWithFormat(0, W, H, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!base)
        return;

    std::string why;
    const std::string &png = AssetData(ASSET_BACKGROUND);
    SDL_Surface *bg = DecodeImage(png.data(), png.size(), &why);
    if (bg)
    {
        SDL_Surface *scaled = (bg->w == W && bg->h == H) ? SDL_ConvertSurfaceFormat(bg, SDL_PIXELFORMAT_ARGB8888, 0)
                                                         : ScaleSurface(bg, W, H);
        SDL_FreeSurface(bg);
        if (scaled)
        {
            SDL_BlitSurface(scaled, nullptr, base, nullptr);
            SDL_FreeSurface(scaled);
        }
    }
    else
    {
        LogFmt(LOG_WARN, "Background image not decoded: %s", why.c_str());
        SDL_FillRect(base, nullptr, SDL_MapRGB(base->format, 14, 18, 30));
    }

    // Darken once here instead of blending an overlay every frame.
    for (int y = 0; y < H; y++)
    {
        uint32_t *row = (uint32_t *)((uint8_t *)base->pixels + y * base->pitch);
        for (int x = 0; x < W; x++)
        {
            uint32_t p = row[x];
            uint32_t r = ((p >> 16) & 0xFF) * 45 / 100, g = ((p >> 8) & 0xFF) * 45 / 100, b = (p & 0xFF) * 45 / 100;
            row[x] = 0xFF000000 | (r << 16) | (g << 8) | b;
        }
    }

    SDL_Renderer *sr = SDL_CreateSoftwareRenderer(base);
    if (sr)
    {
        FillRect(sr, 0, 0, W, 150, RGBA(0, 0, 0, 150));
        FillRect(sr, 0, 148, W, 2, RGBA(0, 140, 255, 160));
        FillRect(sr, LIST_X, LIST_Y, LIST_W, LIST_H, RGBA(8, 10, 18, 170));
        FillRect(sr, 0, 968, W, H - 968, RGBA(0, 0, 0, 170));
        SDL_RenderPresent(sr);
        SDL_DestroyRenderer(sr);
    }

    m_base = RCreateTextureFromSurface(m_r, base);
    if (m_base)
        RSetTextureBlendMode(m_base, SDL_BLENDMODE_NONE);
    SDL_FreeSurface(base);
}

void Ui::ApplyTheme()
{
    UI_TRACE("theme: apply");
    Theme theme = g_config.uiStyle == "ps4" ? TH_PS4 : g_config.uiStyle == "ps5" ? TH_PS5 : TH_CLASSIC;
    m_theme = theme;
    switch (theme)
    {
    case TH_CLASSIC:
        m_lay = {LIST_X, LIST_Y, LIST_W, LIST_H, ROW_H, 0, ROWS, THUMB, false, 0, 0, 0, 0};
        break;
    case TH_PS4:
        m_lay = {700, 172, 1160, 790, 110, 8, 7, 86, true, 60, 172, 600, 790};
        break;
    case TH_PS5:
        m_lay = {110, 124, 1700, 844, 104, 12, 8, 76, false, 0, 0, 0, 0};
        break;
    }
    if (theme != TH_CLASSIC && (!m_themeBg || m_bgTheme != theme))
        BuildThemeBackground();
    UI_TRACE("theme: layout");

    // Keep cursors visible with the new row count.
    for (int t = 0; t < TAB_COUNT; t++)
    {
        TabView &v = m_views[t];
        if (v.cursor >= v.scroll + m_lay.rows)
            v.scroll = v.cursor - m_lay.rows + 1;
    }
    if (m_gameCursor >= 0 && m_gameCursor >= m_gameScroll + GameRows())
        m_gameScroll = m_gameCursor - GameRows() + 1;
    m_focusY = -1.0f;
    m_dirty = true;
    LogFmt(LOG_INFO, "UI style: %s", g_config.uiStyle.c_str());
    UI_TRACE("theme: done");
}

void Ui::FreeThemeBackground()
{
    // m_wave[0] is m_themeBg itself in the PS4 theme: destroy each texture once. (Destroying m_themeBg and then
    // m_wave[0] freed it twice, which hung the console on a PS4 -> PS5 switch.)
    UI_TRACE("theme bg: free");
    for (SDL_Texture *&t : m_wave)
    {
        if (t && t != m_themeBg)
            DestroyThemeTexture(t);
        t = nullptr;
    }
    if (m_themeBg)
    {
        DestroyThemeTexture(m_themeBg);
        m_themeBg = nullptr;
    }
}

void Ui::BuildThemeBackground()
{
    FreeThemeBackground();
    UI_TRACE("theme bg: paint");
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, W, H, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!s)
        return;

    if (m_theme == TH_PS4)
    {
        // Dark blue gradient with soft light ribbons. Every wave has a whole number of periods
        // across W, so the texture tiles horizontally and can be scrolled forever.
        struct Ribbon
        {
            double base, amp, periods, phase, sigma, strength;
        };
        const Ribbon ribbons[] = {{0.58, 0.07, 1, 0.0, 26, 0.55}, {0.64, 0.05, 2, 1.3, 40, 0.35},
                                  {0.70, 0.09, 1, 2.4, 18, 0.45}, {0.52, 0.04, 3, 4.1, 60, 0.25}};
        const int nr = sizeof(ribbons) / sizeof(ribbons[0]);
        // exp(-(d/sigma)^2) table over d/sigma in [0, 3)
        float falloff[300];
        for (int i = 0; i < 300; i++)
        {
            double t = i / 100.0;
            falloff[i] = (float)SDL_exp(-t * t);
        }
        std::vector<double> centers((size_t)nr * W);
        for (int k = 0; k < nr; k++)
            for (int x = 0; x < W; x++)
                centers[(size_t)k * W + x] = H * (ribbons[k].base + ribbons[k].amp * SDL_sin(2 * 3.14159265358979 * ribbons[k].periods * x / W + ribbons[k].phase));

        for (int y = 0; y < H; y++)
        {
            double g = (double)y / H;
            double br = 6 + 4 * (1 - g), bg = 18 + 16 * (1 - g), bb = 52 + 22 * (1 - g);
            uint32_t *row = (uint32_t *)((uint8_t *)s->pixels + y * s->pitch);
            for (int x = 0; x < W; x++)
            {
                double light = 0;
                for (int k = 0; k < nr; k++)
                {
                    double d = (y - centers[(size_t)k * W + x]) / ribbons[k].sigma;
                    if (d < 0)
                        d = -d;
                    if (d < 2.99)
                        light += ribbons[k].strength * falloff[(int)(d * 100)];
                }
                double r = br + light * 70, gg = bg + light * 120, b = bb + light * 190;
                // header / footer bands darkened (full width, so scrolling doesn't move them)
                double shade = y < 150 ? 0.55 : y >= 968 ? 0.5 : 1.0;
                r *= shade;
                gg *= shade;
                b *= shade;
                row[x] = 0xFF000000 | ((uint32_t)(r > 255 ? 255 : r) << 16) | ((uint32_t)(gg > 255 ? 255 : gg) << 8) |
                         (uint32_t)(b > 255 ? 255 : b);
            }
            if (y == 150 || y == 967)
                for (int x = 0; x < W; x++)
                    row[x] = 0xFF3C78C8;
        }
    }
    else
    {
        // PS5: clean vertical gradient with a soft glow in the upper left.
        for (int y = 0; y < H; y++)
        {
            uint32_t *row = (uint32_t *)((uint8_t *)s->pixels + y * s->pitch);
            double g = (double)y / H;
            for (int x = 0; x < W; x++)
            {
                double dx = (x - 420.0) / 1300.0, dy = (y - 120.0) / 900.0;
                double glow = 1.0 - (dx * dx + dy * dy);
                if (glow < 0)
                    glow = 0;
                double r = 14 + 14 * (1 - g) + 22 * glow, gg = 15 + 15 * (1 - g) + 24 * glow, b = 20 + 20 * (1 - g) + 34 * glow;
                row[x] = 0xFF000000 | ((uint32_t)r << 16) | ((uint32_t)gg << 8) | (uint32_t)b;
            }
        }
    }

    UI_TRACE("theme bg: texture");
    m_themeBg = MakeOpaqueTexture(s);
    if (m_theme == TH_PS4)
    {
        // Same blends DrawPanel / DrawRowFrame do, applied once to the whole texture.
        const Rgba tints[2] = {RGBA(4, 14, 40, 150), RGBA(10, 30, 80, 110)};
        m_wave[0] = m_themeBg;
        SDL_Surface *v = SDL_ConvertSurfaceFormat(s, SDL_PIXELFORMAT_ARGB8888, 0);
        for (int k = 0; k < 2 && v; k++)
        {
            SDL_BlitSurface(s, nullptr, v, nullptr);
            const Rgba c = tints[k];
            uint32_t a = c.a, ia = 255 - a;
            for (int y = 0; y < H; y++)
            {
                uint32_t *row = (uint32_t *)((uint8_t *)v->pixels + y * v->pitch);
                for (int x = 0; x < W; x++)
                {
                    uint32_t p = row[x];
                    uint32_t r = (c.r * a + ((p >> 16) & 0xFF) * ia + 127) / 255;
                    uint32_t g = (c.g * a + ((p >> 8) & 0xFF) * ia + 127) / 255;
                    uint32_t b = (c.b * a + (p & 0xFF) * ia + 127) / 255;
                    row[x] = 0xFF000000 | (r << 16) | (g << 8) | b;
                }
            }
            UI_TRACE("theme bg: panel textures");
            m_wave[k + 1] = MakeOpaqueTexture(v);
        }
        if (v)
            SDL_FreeSurface(v);
    }
    m_bgTheme = m_theme;
    SDL_FreeSurface(s);
}

SDL_Texture *Ui::MakeOpaqueTexture(SDL_Surface *s)
{
    // In the window surface's format, so copying it is a plain row memcpy.
    SDL_Surface *ws = FrameSurface(m_window);
    Uint32 fmt = ws && ws->format ? ws->format->format : SDL_PIXELFORMAT_ARGB8888;
    SDL_Surface *conv = SDL_ConvertSurfaceFormat(s, fmt, 0);
    SDL_Texture *tex = nullptr;
    if (conv)
    {
        tex = RCreateTexture(m_r, fmt, SDL_TEXTUREACCESS_STATIC, conv->w, conv->h);
        if (tex && RUpdateTexture(tex, nullptr, conv->pixels, conv->pitch) != 0)
        {
            RDestroyTexture(tex);
            tex = nullptr;
        }
        SDL_FreeSurface(conv);
    }
    if (!tex)
        tex = RCreateTextureFromSurface(m_r, s);
    if (tex)
        RSetTextureBlendMode(tex, SDL_BLENDMODE_NONE);
#ifdef HOST_SMOKE
    if (tex)
        s_themeTextures.insert(tex);
#endif
    return tex;
}

// Copies the screen rectangle from a wave texture scrolled by m_waveOff (tiles horizontally).
void Ui::BlitWave(int variant, int x, int y, int w, int h)
{
    SDL_Texture *tex = m_wave[variant] ? m_wave[variant] : m_wave[0];
    if (!tex || w <= 0 || h <= 0)
        return;
    int sx = (x + m_waveOff) % W;
    int w1 = std::min(w, W - sx);
    SDL_Rect s1 = {sx, y, w1, h}, d1 = {x, y, w1, h};
    RRenderCopy(m_r, tex, &s1, &d1);
    if (w1 < w)
    {
        SDL_Rect s2 = {0, y, w - w1, h}, d2 = {x + w1, y, w - w1, h};
        RRenderCopy(m_r, tex, &s2, &d2);
    }
}

void Ui::DrawPs4Background(bool panel)
{
    // Each pixel is copied once: the panel / card / row rectangles from their pre-blended variant,
    // the rest of the screen from the plain waves (band by band, only the uncovered gaps).
    struct Region
    {
        SDL_Rect r;
        int variant;
    };
    Region regions[48];
    int n = 0;
    m_cardBaked = m_rowsBaked = false;
    if (panel)
        regions[n++] = Region{{LIST_X, LIST_Y, LIST_W, LIST_H}, 1};
    if (m_lay.card && (m_screen == SCR_BROWSE || m_screen == SCR_GAME))
    {
        regions[n++] = Region{{m_lay.cardX, m_lay.cardY, m_lay.cardW, m_lay.cardH}, 1};
        m_cardBaked = true;
    }
    if (m_screen == SCR_BROWSE)
    {
        const TabView &v = m_views[m_tab];
        bool grouped = m_tab == TAB_UPDATES || m_tab == TAB_DLCS;
        int count = grouped ? (int)v.groups.size() : (int)v.items.size();
        int rowW = m_lay.listW - 30;
        for (int row = 0; row < m_lay.rows && v.scroll + row < count && n < 46; row++)
            regions[n++] = Region{{m_lay.listX + 10, m_lay.listY + 11 + row * m_lay.rowH + 3, rowW, m_lay.rowH - 6}, 2};
        m_rowsBaked = true;
    }

    int ys[2 * 48 + 2];
    int ny = 0;
    ys[ny++] = 0;
    ys[ny++] = H;
    for (int i = 0; i < n; i++)
    {
        ys[ny++] = std::max(0, regions[i].r.y);
        ys[ny++] = std::min(H, regions[i].r.y + regions[i].r.h);
    }
    std::sort(ys, ys + ny);
    ny = (int)(std::unique(ys, ys + ny) - ys);
    for (int k = 0; k + 1 < ny; k++)
    {
        int y0 = ys[k], y1 = ys[k + 1];
        if (y1 <= y0)
            continue;
        // Regions covering this band, left to right.
        const Region *cover[48];
        int nc = 0;
        for (int i = 0; i < n; i++)
            if (regions[i].r.y <= y0 && regions[i].r.y + regions[i].r.h >= y1)
                cover[nc++] = &regions[i];
        std::sort(cover, cover + nc, [](const Region *a, const Region *b) { return a->r.x < b->r.x; });
        int x = 0;
        for (int i = 0; i < nc; i++)
        {
            if (cover[i]->r.x > x)
                BlitWave(0, x, y0, cover[i]->r.x - x, y1 - y0);
            x = std::max(x, cover[i]->r.x + cover[i]->r.w);
        }
        if (x < W)
            BlitWave(0, x, y0, W - x, y1 - y0);
    }
    for (int i = 0; i < n; i++)
        BlitWave(regions[i].variant, regions[i].r.x, regions[i].r.y, regions[i].r.w, regions[i].r.h);

    const Rgba line = RGBA(140, 190, 255, 90);
    if (panel)
        FillRect(m_r, LIST_X, LIST_Y, LIST_W, 2, line);
    if (m_cardBaked)
        FillRect(m_r, m_lay.cardX, m_lay.cardY, m_lay.cardW, 2, line);
}

void Ui::DrawBackground()
{
    if (m_theme == TH_CLASSIC || !m_themeBg)
    {
        if (m_base)
            RRenderCopy(m_r, m_base, nullptr, nullptr);
        else
        {
            RSetRenderDrawColor(m_r, 14, 18, 30, 255);
            RRenderClear(m_r);
        }
        return;
    }
    if (m_theme == TH_PS4)
    {
        // ~24 px/s drift, drawn as two slices of the tiling texture.
        int off = m_waveOff % W;
        SDL_Rect a = {off, 0, W - off, H}, da = {0, 0, W - off, H};
        RRenderCopy(m_r, m_themeBg, &a, &da);
        if (off > 0)
        {
            SDL_Rect b = {0, 0, off, H}, db = {W - off, 0, off, H};
            RRenderCopy(m_r, m_themeBg, &b, &db);
        }
        return;
    }
    RRenderCopy(m_r, m_themeBg, nullptr, nullptr);
}

bool Ui::RegionAllowed(const std::string &region) const
{
    return RegionListed(g_config.regions, region);
}

// Every choice of the Regions list (see RegionOptionList); the catalogs' codes are read once per catalog size.
std::vector<std::string> Ui::RegionOptions()
{
    const std::vector<Item> &all = GetCatalog().items;
    if (m_regionScanned != all.size())
    {
        m_regionScanned = all.size();
        m_catalogRegions.clear();
        for (const Item &it : all)
            m_catalogRegions.insert(it.region);
    }
    return RegionOptionList(m_catalogRegions, g_config.regions);
}

std::string Ui::RegionSummary()
{
    std::vector<std::string> options = RegionOptions();
    std::string names;
    size_t picked = 0;
    for (const std::string &o : options)
        if (RegionPicked(g_config.regions, o))
        {
            picked++;
            names += (names.empty() ? "" : ", ") + std::string(T(o.c_str()));
        }
    if (picked == 0)
        return "Region free only";
    return picked == options.size() ? "All" : names;
}

void Ui::ShowRegionChoice()
{
    ShowConfirm("Regions", {"Shows the titles of the ticked regions. Titles with no region always show."}, nullptr);
    m_confirm.checkButton = "Apply";
    m_confirm.minChecked = 1;
    m_confirm.minCheckedHint = T("At least one region must stay ticked");
    std::vector<std::string> options = RegionOptions();
    for (const std::string &o : options)
    {
        m_confirm.checks.push_back(T(o.c_str()));
        m_confirm.checkBytes.push_back(0);
        m_confirm.checkNotes.push_back("");
        m_confirm.checked.push_back(RegionPicked(g_config.regions, o));
    }
    m_confirm.onChecked = [this, options](const std::vector<bool> &picks) {
        g_config.regions.clear();
        for (size_t i = 0; i < picks.size() && i < options.size(); i++)
            if (picks[i])
                g_config.regions.push_back(options[i]);
        SaveConfig();
        RebuildViews();
    };
}

bool Ui::AppInstalledCached(const std::string &titleId)
{
    auto it = m_appExists.find(titleId);
    if (it != m_appExists.end())
        return it->second == 1;
    bool exists = AppExists(titleId);
    m_appExists[titleId] = exists ? 1 : 0;
    return exists;
}

std::string Ui::ItemContentId(const Item &it)
{
    auto found = m_itemContentId.find(it.url);
    if (found != m_itemContentId.end())
        return found->second;
    std::string cid = IsContentId(it.contentId) ? it.contentId : ContentIdIn(it.name);
    if (cid.empty())
        cid = ContentIdIn(it.url);
    if (cid.empty() && TaskPackageDownloaded(it)) // never downloaded just for this
        cid = PkgContentId(TaskPackagePath(it));
    m_itemContentId[it.url] = cid;
    return cid;
}

bool Ui::DlcInstalledCached(const Item &it)
{
    if (it.kind != KIND_DLC)
        return false;
    ContentIdParts parts = ParseContentId(ItemContentId(it));
    if (!parts.ok)
        return false;
    auto found = m_dlcInstalled.find(parts.titleId);
    if (found == m_dlcInstalled.end())
    {
        // Once per title and list load: every DLC label of that title in the catalog.
        std::vector<std::string> labels;
        for (const Item &other : GetCatalog().items)
            if (other.kind == KIND_DLC && (other.titleId == parts.titleId || other.titleId == it.titleId))
            {
                ContentIdParts p = ParseContentId(ItemContentId(other));
                if (p.ok && p.titleId == parts.titleId)
                    labels.push_back(p.label);
            }
        found = m_dlcInstalled.emplace(parts.titleId, InstalledDlcLabels(parts.titleId, labels, AddcontRoots())).first;
        LogFmt(LOG_DEBUG, "DLCs of %s: %zu of %zu installed.", parts.titleId.c_str(), found->second.size(), labels.size());
    }
    return found->second.count(parts.label) > 0;
}

bool Ui::ItemInstalled(const Item &it)
{
    if (it.kind == KIND_DLC)
        return DlcInstalledCached(it);
    return IsBaseKind(it.kind) && AppInstalledCached(it.titleId);
}

void Ui::RefreshInstalledState()
{
    m_appExists.clear();
    m_appVersion.clear();
    m_dlcInstalled.clear();
    m_itemContentId.clear(); // a DLC just downloaded may now have its pkg to read
    RebuildViews();          // the Updates groups are evaluated again with the installed versions
    if (m_detailsItem >= 0)
        UpdateDetailsRelated();
    if (m_screen == SCR_GAME || (m_screen == SCR_DETAILS && m_detailsReturn == SCR_GAME))
    {
        for (const Group &g : m_views[m_gameKind == KIND_UPDATES ? TAB_UPDATES : TAB_DLCS].allGroups)
            if (g.titleId == m_game.titleId)
            {
                int cursor = m_gameCursor, scroll = m_gameScroll;
                Screen screen = m_screen;
                OpenGame(g, m_gameKind);
                m_gameCursor = std::min(cursor, (int)m_gameOrder.size() - 1);
                m_gameScroll = std::min(scroll, std::max(0, m_gameCursor));
                m_screen = screen;
                break;
            }
    }
    m_dirty = true;
}

std::string Ui::InstalledVersionCached(const std::string &titleId)
{
    auto it = m_appVersion.find(titleId);
    if (it != m_appVersion.end())
        return it->second;
    std::string v = AppInstalledCached(titleId) ? InstalledAppVersion(titleId) : "";
    m_appVersion[titleId] = v;
    return v;
}

void Ui::SortItems(std::vector<int> &items)
{
    const std::vector<Item> &all = GetCatalog().items;
    const std::string &type = g_config.sortType;
    const bool asc = g_config.ascending;
    std::stable_sort(items.begin(), items.end(), [&](int a, int b) {
        const Item &x = all[a], &y = all[b];
        int c = 0;
        if (type == "size")
            c = x.size < y.size ? -1 : x.size > y.size ? 1 : 0;
        else if (type == "region")
            c = x.region.compare(y.region);
        else if (type == "titleid")
            c = x.titleId.compare(y.titleId);
        if (c == 0)
            c = ToLower(x.name).compare(ToLower(y.name));
        return asc ? c < 0 : c > 0;
    });
}

double Ui::ItemRequiredFw(const Item &item) const
{
    double minFw = ParseFwNumber(item.minFw);
    double tag = FwTagFromText(item.url + " " + item.name);
    return tag > minFw ? tag : minFw;
}

void Ui::EvaluateGroup(Group &g, bool log)
{
    const std::vector<Item> &all = GetCatalog().items;
    std::vector<UpdateEntry> entries;
    for (int idx : g.items)
    {
        const Item &it = all[idx];
        UpdateEntry e;
        e.url = it.url;
        e.titleId = it.titleId;
        e.name = it.name;
        e.version = it.version;
        e.minFw = it.minFw;
        e.region = it.region;
        entries.push_back(e);
    }
    BaseGameInfo base;
    if (g.baseIndex >= 0)
    {
        base.known = true;
        base.url = all[g.baseIndex].url;
        base.name = all[g.baseIndex].name;
        base.version = all[g.baseIndex].version;
    }
    std::string installed = InstalledVersionCached(g.titleId);
    g.evals = EvaluateUpdates(entries, base, GetFWNumber(), installed);
    g.installable = 0;
    g.blocked = 0;
    for (auto &e : g.evals)
    {
        g.installable += IsInstallable(e.verdict);
        g.blocked += e.verdict == UPD_NOT_FOR_FW;
    }

    if (log)
    {
        LogFmt(LOG_INFO, "Update check [%s] %s: FW %.2f, installed %s, base %s", g.titleId.c_str(), g.name.c_str(),
               GetFWNumber(), installed.empty() ? "-" : installed.c_str(), base.known ? base.version.c_str() : "not in list");
        for (size_t i = 0; i < g.items.size(); i++)
            LogFmt(LOG_INFO, "  v%s req %.2f %s: %s (%s)", all[g.items[i]].version.c_str(), g.evals[i].requiredFw,
                   VerdictLabel(g.evals[i].verdict), g.evals[i].reason.c_str(), all[g.items[i]].name.c_str());
    }
}

void Ui::BuildGroups(int kind, std::vector<Group> &out)
{
    const std::vector<Item> &all = GetCatalog().items;
    std::map<std::string, size_t> index;
    out.clear();

    for (size_t i = 0; i < all.size(); i++)
    {
        const Item &it = all[i];
        if (it.kind != kind || !RegionAllowed(it.region))
            continue;
        if (g_config.hideInstalled && (TaskPackageDownloaded(it) || (kind == KIND_DLC && DlcInstalledCached(it))))
            continue;
        auto found = index.find(it.titleId);
        if (found == index.end())
        {
            Group g;
            g.titleId = it.titleId;
            auto base = m_baseByTitle.find(it.titleId);
            if (base != m_baseByTitle.end())
            {
                g.baseIndex = base->second;
                g.name = all[base->second].name;
                g.cover = all[base->second].coverUrl;
            }
            else
            {
                g.name = kind == KIND_UPDATES ? StripTypePrefix(it.name) : it.titleId;
                g.cover = it.coverUrl;
            }
            if (g.cover.empty())
                g.cover = it.coverUrl;
            index[it.titleId] = out.size();
            out.push_back(g);
            found = index.find(it.titleId);
        }
        Group &g = out[found->second];
        g.items.push_back((int)i);
        g.size += it.size;
    }

    if (kind == KIND_UPDATES)
    {
        int needed = 0, blocked = 0;
        for (auto &g : out)
        {
            EvaluateGroup(g, false);
            if (g_config.hideInstalled)
            {
                // Hide updates the console already has.
                std::vector<int> keep;
                std::vector<UpdateEval> keepEval;
                for (size_t i = 0; i < g.items.size(); i++)
                    if (g.evals[i].verdict != UPD_INSTALLED)
                    {
                        keep.push_back(g.items[i]);
                        keepEval.push_back(g.evals[i]);
                    }
                g.items.swap(keep);
                g.evals.swap(keepEval);
            }
            needed += g.installable;
            blocked += g.blocked;
        }
        out.erase(std::remove_if(out.begin(), out.end(), [](const Group &g) { return g.items.empty(); }), out.end());
        LogFmt(LOG_INFO, "Updates: %zu games, %d needed/recommended, %d not for this FW.", out.size(), needed, blocked);
    }

    std::stable_sort(out.begin(), out.end(), [](const Group &a, const Group &b) {
        return ToLower(a.name) < ToLower(b.name);
    });
}

void Ui::RebuildViews()
{
    const std::vector<Item> &all = GetCatalog().items;

    m_baseByTitle.clear();
    for (size_t i = 0; i < all.size(); i++)
    {
        const Item &it = all[i];
        if (!IsBaseKind(it.kind) || it.titleId.empty())
            continue;
        auto found = m_baseByTitle.find(it.titleId);
        if (found == m_baseByTitle.end() || (all[found->second].kind != KIND_GAMES && it.kind == KIND_GAMES))
            m_baseByTitle[it.titleId] = (int)i;
    }

    for (int t = 0; t < TAB_COUNT; t++)
    {
        int cursor = m_views[t].cursor, scroll = m_views[t].scroll;
        m_views[t] = TabView();
        m_views[t].cursor = cursor;
        m_views[t].scroll = scroll;
    }

    for (size_t i = 0; i < all.size(); i++)
    {
        const Item &it = all[i];
        if (!RegionAllowed(it.region))
            continue;
        bool hidden = false;
        if (g_config.hideInstalled)
            hidden = TaskPackageDownloaded(it) || ItemInstalled(it);
        if (hidden)
            continue;
        if (it.kind == KIND_GAMES)
            m_views[TAB_GAMES].allItems.push_back((int)i);
        m_views[TAB_ALL].allItems.push_back((int)i);
    }
    SortItems(m_views[TAB_GAMES].allItems);
    SortItems(m_views[TAB_ALL].allItems);
    BuildGroups(KIND_UPDATES, m_views[TAB_UPDATES].allGroups);
    BuildGroups(KIND_DLC, m_views[TAB_DLCS].allGroups);
    m_updateTitles.clear();
    for (const Group &g : m_views[TAB_UPDATES].allGroups)
        if (g.installable > 0 && AppInstalledCached(g.titleId))
            m_updateTitles.insert(g.titleId);
    m_filterMeta.clear(); // the catalog may have changed
    ApplyFilters();
}

const FilterMeta &Ui::FilterMetaOf(const std::string &titleId, int baseIndex)
{
    auto found = m_filterMeta.find(titleId);
    if (found != m_filterMeta.end())
        return found->second;
    const std::vector<Item> &all = GetCatalog().items;
    const Item *base = baseIndex >= 0 && baseIndex < (int)all.size() ? &all[baseIndex] : nullptr;
    return m_filterMeta[titleId] = FilterDataFor(titleId, base);
}

void Ui::ApplyFilters()
{
    const std::vector<Item> &all = GetCatalog().items;
    unsigned gen = FilterDataGeneration();
    std::string lang = I18nCurrent();
    if (gen != m_filterMetaGen || lang != m_filterMetaLang)
    {
        m_filterMeta.clear();
        m_filterMetaGen = gen;
        m_filterMetaLang = lang;
    }
    bool active = m_filter.Active();
    static const FilterMeta kNone;
    for (int t = 0; t < TAB_COUNT; t++)
    {
        TabView &v = m_views[t];
        v.noData = 0;
        if (!active)
        {
            v.items = v.allItems;
            v.groups = v.allGroups;
        }
        else
        {
            v.items.clear();
            v.groups.clear();
            for (int idx : v.allItems)
            {
                const Item &it = all[idx];
                auto base = m_baseByTitle.find(it.titleId);
                const FilterMeta &meta = m_filter.MetaActive() ? FilterMetaOf(it.titleId, base == m_baseByTitle.end() ? -1 : base->second) : kNone;
                FilterResult r = FilterMatch(m_filter, DisplayName(it), it.titleId, meta);
                if (r == FILTER_YES)
                    v.items.push_back(idx);
                else if (r == FILTER_NO_DATA)
                    v.noData++;
            }
            for (const Group &g : v.allGroups)
            {
                const FilterMeta &meta = m_filter.MetaActive() ? FilterMetaOf(g.titleId, g.baseIndex) : kNone;
                FilterResult r = FilterMatch(m_filter, g.name, g.titleId, meta);
                if (r == FILTER_YES)
                    v.groups.push_back(g);
                else if (r == FILTER_NO_DATA)
                    v.noData++;
            }
        }
        int count = (t == TAB_UPDATES || t == TAB_DLCS) ? (int)v.groups.size() : (int)v.items.size();
        if (v.cursor >= count)
            v.cursor = count > 0 ? count - 1 : 0;
        if (v.scroll > v.cursor)
            v.scroll = v.cursor;
        if (v.cursor >= v.scroll + m_lay.rows)
            v.scroll = v.cursor - m_lay.rows + 1;
    }
    m_dirty = true;
}

void Ui::FiltersChanged()
{
    for (int t = 0; t < TAB_COUNT; t++)
        m_views[t].cursor = m_views[t].scroll = 0;
    m_focusY = -1.0f;
    ApplyFilters();
    LogFmt(LOG_INFO, "Filters: text \"%s\", %zu genres, rating >= %.1f, age <= %d, modes 0x%x: %zu of %zu in this tab, %d without data.",
           m_filter.text.c_str(), m_filter.genres.size(), m_filter.minRating, m_filter.maxAge, m_filter.modes,
           (m_tab == TAB_UPDATES || m_tab == TAB_DLCS) ? m_views[m_tab].groups.size() : m_views[m_tab].items.size(),
           (m_tab == TAB_UPDATES || m_tab == TAB_DLCS) ? m_views[m_tab].allGroups.size() : m_views[m_tab].allItems.size(),
           m_views[m_tab].noData);
}

void Ui::ClearFilters()
{
    m_filter = FilterState();
    FiltersChanged();
}

// ----------------------------------------------------------------------------------------
// Actions

void Ui::Toast(const std::string &text, int ms)
{
    m_toastKey = text;
    m_toast = T(text.c_str());
    m_toastUntil = NowMs() + ms;
    m_dirty = true;
}

void Ui::ShowConfirm(const std::string &title, const std::vector<std::string> &lines, std::function<void()> onYes)
{
    m_confirm.active = true;
    m_confirmGen++;
    m_confirm.title = T(title.c_str());
    m_confirm.lines.clear();
    for (const std::string &l : lines)
        m_confirm.lines.push_back(T(l.c_str()));
    m_confirm.onYes = onYes;
    m_confirm.info = false;
    m_confirm.options.clear();
    m_confirm.optionSizes.clear();
    m_confirm.optionFns.clear();
    m_confirm.checks.clear();
    m_confirm.checkBytes.clear();
    m_confirm.checkNotes.clear();
    m_confirm.checkButton.clear();
    m_confirm.checked.clear();
    m_confirm.baseBytes = 0;
    m_confirm.onChecked = nullptr;
    m_confirm.minChecked = 0;
    m_confirm.minCheckedHint.clear();
    m_confirm.cursor = m_confirm.scroll = 0;
    m_dirty = true;
}

void Ui::ShowWelcome()
{
    ShowConfirm("Welcome to FPKGi V2", // keys of the lines below are their English text
                {"Pick a game and press X: it downloads and installs by itself.",
                 "L1 / R1 switch between Games, Updates, DLCs and All.",
                 "In Updates and DLCs, open a game to install everything it needs at once.",
                 "TOUCHPAD shows your downloads; they keep going while you browse.",
                 "OPTIONS opens Settings. Controls are always shown at the bottom."},
                []() {
                    g_config.welcomeShown = true;
                    SaveConfig();
                });
    m_confirm.info = true;
}

void Ui::OpenGame(const Group &g, int kind)
{
    m_game = g;
    m_gameKind = kind;
    if (kind == KIND_UPDATES)
        EvaluateGroup(m_game, true);

    const std::vector<Item> &all = GetCatalog().items;
    m_gameOrder.clear();
    for (size_t i = 0; i < m_game.items.size(); i++)
        m_gameOrder.push_back((int)i);

    if (kind == KIND_UPDATES)
    {
        std::stable_sort(m_gameOrder.begin(), m_gameOrder.end(), [&](int a, int b) {
            int oa = VerdictOrder(m_game.evals[a].verdict), ob = VerdictOrder(m_game.evals[b].verdict);
            if (oa != ob)
                return oa < ob;
            return VersionKey(all[m_game.items[a]].version) > VersionKey(all[m_game.items[b]].version);
        });
    }
    else
    {
        std::stable_sort(m_gameOrder.begin(), m_gameOrder.end(), [&](int a, int b) {
            return ToLower(StripTypePrefix(all[m_game.items[a]].name)) < ToLower(StripTypePrefix(all[m_game.items[b]].name));
        });
    }
    ComputeEverything();
    m_gameCursor = m_everything.empty() ? 0 : -1; // the main action has the focus first
    m_gameScroll = 0;
    m_screen = SCR_GAME;
    m_dirty = true;
}

// The game itself if it isn't installed, its needed updates and all its DLCs (what isn't queued yet).
void Ui::ComputeEverything()
{
    m_everything.clear();
    m_everythingBytes = 0;
    const std::vector<Item> &all = GetCatalog().items;
    const std::string &tid = m_game.titleId;
    if (tid.empty())
        return;
    bool installed = AppInstalledCached(tid);
    int base = -1;
    if (!installed)
    {
        for (size_t i = 0; i < all.size(); i++)
            if (IsBaseKind(all[i].kind) && all[i].titleId == tid && RegionAllowed(all[i].region) &&
                (base < 0 || VersionKey(all[i].version) > VersionKey(all[base].version)))
                base = (int)i;
        if (base < 0)
            return; // nothing to install the updates and DLCs on
        m_everything.push_back(base);
    }
    for (int tab : {TAB_UPDATES, TAB_DLCS})
        for (const Group &g : m_views[tab].allGroups)
        {
            if (g.titleId != tid)
                continue;
            Group copy = g;
            if (tab == TAB_UPDATES)
                EvaluateGroup(copy, false);
            for (size_t k = 0; k < copy.items.size(); k++)
                if (tab == TAB_DLCS ? !DlcInstalledCached(all[copy.items[k]]) : IsInstallable(copy.evals[k].verdict))
                    m_everything.push_back(copy.items[k]);
        }
    std::vector<int> kept;
    for (int idx : m_everything)
        if (!TasksIsQueued(all[idx].url) && std::find(kept.begin(), kept.end(), idx) == kept.end())
        {
            kept.push_back(idx);
            m_everythingBytes += all[idx].size;
        }
    m_everything.swap(kept);
    // Only worth a button when it adds more than the single row the cursor is on.
    if (m_everything.size() < 2 && installed)
        m_everything.clear();
}

void Ui::InstallEverything()
{
    std::vector<int> items = m_everything;
    if (items.empty())
        return;
    EnqueueItems(items, items.size() == 1 ? ShownTitle(GetCatalog().items[items[0]]) : "items for " + m_game.name);
    ComputeEverything();
    if (m_everything.empty() && m_gameCursor < 0)
        m_gameCursor = 0;
}

void Ui::OpenDetails(int itemIndex)
{
    m_detailsItem = itemIndex;
    m_detailsHasEval = false;
    m_detailsAdvanced = false;
    m_descExpanded = false;
    m_descScroll = m_descMaxScroll = 0;
    MetaOpen(GetCatalog().items[itemIndex]);
    m_detailsFocus = 0;
    m_shotFocus = m_shotViewer = -1;
    m_trailerFocus = false;
    UpdateDetailsRelated();
    if (m_screen == SCR_GAME && m_gameKind == KIND_UPDATES && !m_gameOrder.empty() && m_gameCursor >= 0)
    {
        m_detailsEval = m_game.evals[m_gameOrder[m_gameCursor]];
        m_detailsHasEval = true;
    }
    m_detailsReturn = m_screen;
    m_screen = SCR_DETAILS;
    // An installed game: the focus starts on its pending update / DLCs.
    if (!DetailsRelatedButtons().empty() && !DetailsPrimary().enabled)
        m_detailsFocus = 1;
    m_dirty = true;
}

// Free space where downloads go, read at most every 5 s (now = read it anyway); 0 if unknown.
uint64_t Ui::FreeSpaceCached(bool now)
{
    int64_t t = NowMs();
    if (now || !m_freeAt || t - m_freeAt >= 5000)
    {
        DiskInfo disk;
        m_free = GetDiskInfo(g_config.downloadPath, disk) || GetDiskInfo("/user", disk) ? disk.free : 0;
        m_freeAt = t;
    }
    return m_free;
}

void Ui::EnqueueItems(const std::vector<int> &items, const std::string &what, bool tryAnyway)
{
    const std::vector<Item> &all = GetCatalog().items;
    // Free-space rule (install_paths.hpp), checked again by the task before downloading and before
    // installing. Not met: a warning with "Try anyway" (the task then only logs it) or Cancel.
    if (!tryAnyway)
    {
        uint64_t free = FreeSpaceCached(true), needed = 0;
        std::string first;
        for (int idx : items)
        {
            if (TasksIsQueued(all[idx].url) || all[idx].size == 0)
                continue;
            needed += TaskSpaceNeeded(all[idx]);
            if (first.empty())
                first = ShownTitle(all[idx]);
        }
        // free == 0: unknown, let the task decide.
        if (free > 0 && needed > free)
        {
            LogFmt(LOG_WARN, "Queueing %s: needs %.2f GB free, %.2f GB available; asking", what.c_str(), needed / 1e9, free / 1e9);
            ShowConfirm("Not enough free space", {items.size() == 1 ? first : what, TF("Needs {0} free, {1} available", {FormatBytes(needed), FormatBytes(free)})},
                        nullptr);
            m_confirm.options.push_back(T("Try anyway"));
            m_confirm.optionSizes.push_back("");
            m_confirm.optionFns.push_back([this, items, what]() { EnqueueItems(items, what, true); });
            m_confirm.options.push_back(T("Cancel"));
            m_confirm.optionSizes.push_back("");
            m_confirm.optionFns.push_back([]() {});
            return;
        }
    }
    bool wasBusy = TasksBusy();
    int added = 0;
    for (int idx : items)
    {
        if (TasksIsQueued(all[idx].url))
            continue;
        Item item = all[idx];
        item.ignoreSpace = tryAnyway;
        TasksEnqueue(item);
        added++;
    }
    if (added == 0)
    {
        Toast("Already in the download queue");
        return;
    }
    Toast(added == 1 ? TF("Added to downloads: {0}", {what}) : TN(added, "Added {0} item to downloads", "Added {0} items to downloads"));
    if (m_detailsItem >= 0)
        UpdateDetailsRelated();
    if (!wasBusy)
    {
        m_downloadsReturn = m_screen;
        m_screen = SCR_DOWNLOADS;
    }
}

void Ui::RequestInstall(int itemIndex, const UpdateEval *eval)
{
    const Item &item = GetCatalog().items[itemIndex];
    if (TasksIsQueued(item.url))
    {
        Toast("Already in the download queue");
        return;
    }

    std::vector<int> one(1, itemIndex);
    std::string name = ShownTitle(item);

    if (eval)
    {
        if (eval->verdict == UPD_NOT_FOR_FW)
        {
            Toast(TF("Not for your firmware: {0}", {ReasonText(*eval)}), 3500);
            return;
        }
        if (!IsInstallable(eval->verdict))
        {
            ShowConfirm(TF("Update marked \"{0}\"", {T(VerdictLabel(eval->verdict))}),
                        {ReasonText(*eval), "Install it anyway?"}, [this, one, name]() { EnqueueItems(one, name); });
            return;
        }
        EnqueueItems(one, name);
        return;
    }

    double required = ItemRequiredFw(item);
    double fw = GetFWNumber();
    if (fw > 0.0 && required > fw + 0.001)
    {
        char req[16], cur[16];
        snprintf(req, sizeof(req), "%.2f", required);
        snprintf(cur, sizeof(cur), "%.2f", fw);
        ShowConfirm("Firmware too low", {TF("This package needs firmware {0} and the console is on {1}.", {req, cur}), "It will probably not install or run. Continue?"},
                    [this, itemIndex, name]() { QueueGame(itemIndex, name); });
        return;
    }
    if (ItemInstalled(item))
    {
        ShowConfirm("Already installed", {TF("{0} is already on the console.", {item.kind == KIND_DLC ? DisplayName(item) : "[" + item.titleId + "]"}), "Download and install it again?"},
                    [this, itemIndex, name]() { QueueGame(itemIndex, name); });
        return;
    }
    QueueGame(itemIndex, name);
}

RelatedPlan Ui::PlanFor(int gameIndex)
{
    const std::vector<Item> &all = GetCatalog().items;
    const Item &game = all[gameIndex];
    if (!IsBaseKind(game.kind) || game.titleId.empty())
        return RelatedPlan();
    // The update evaluation as in the Updates tab (same base game), over every update of the title.
    Group g;
    g.titleId = game.titleId;
    g.name = game.name;
    auto base = m_baseByTitle.find(game.titleId);
    g.baseIndex = base != m_baseByTitle.end() ? base->second : gameIndex;
    std::vector<RelatedDlc> dlcs;
    for (size_t i = 0; i < all.size(); i++)
    {
        const Item &it = all[i];
        if (it.titleId != game.titleId || !RegionAllowed(it.region))
            continue;
        if (it.kind == KIND_UPDATES)
            g.items.push_back((int)i);
        else if (it.kind == KIND_DLC)
        {
            RelatedDlc d;
            d.index = (int)i;
            d.key = ItemContentId(it);
            if (d.key.empty())
                d.key = it.url;
            d.size = it.size;
            d.requiredFw = ItemRequiredFw(it);
            d.installed = DlcInstalledCached(it);
            d.queued = TasksIsQueued(it.url);
            dlcs.push_back(d);
        }
    }
    std::vector<RelatedUpdate> updates;
    if (!g.items.empty())
        EvaluateGroup(g, false);
    for (size_t k = 0; k < g.items.size(); k++)
    {
        RelatedUpdate u;
        u.index = g.items[k];
        u.version = all[u.index].version;
        u.size = all[u.index].size;
        u.eval = g.evals[k];
        u.queued = TasksIsQueued(all[u.index].url);
        updates.push_back(u);
    }
    return PlanRelated(updates, dlcs, GetFWNumber());
}

// By RelatedOption.
static const char *const kRelatedOptionLabels[] = {"Game + update + all DLC", "Game + update", "Game + all DLC", "Choose...", "Only the game"};
// By DetailsRelatedButtons() kind.
static const char *const kRelatedButtonHints[] = {"Add the update", "Add the DLCs", "Choose..."};
static const char kArrowLeft[] = "\xE2\x86\x90|", kArrowRight[] = "\xE2\x86\x92|"; // ICON_TEXT hint prefixes

static std::string ShortVersion(const std::string &version)
{
    long key = VersionKey(version);
    return key >= 0 ? FormatVersionKey(key) : version;
}

// Queues a game; when the list has its update or DLCs (not installed, not queued, for this FW), asks first.
void Ui::QueueGame(int itemIndex, const std::string &name)
{
    const std::vector<Item> &all = GetCatalog().items;
    RelatedPlan plan = PlanFor(itemIndex);
    std::vector<RelatedOption> options = RelatedOptions(plan);
    if (options.empty())
    {
        EnqueueItems(std::vector<int>(1, itemIndex), name);
        return;
    }
    const Item &game = all[itemIndex];
    std::string question;
    int n = (int)plan.dlcs.size();
    std::string ver = ShortVersion(plan.updateVersion);
    if (plan.update >= 0 && n > 0)
    {
        question = TN(n, "This game has update v{1} and {0} DLC: add them too?", "This game has update v{1} and {0} DLCs: add them too?");
        size_t at = question.find("{1}");
        if (at != std::string::npos)
            question.replace(at, 3, ver);
    }
    else if (plan.update >= 0)
        question = TF("This game has update v{0}: add it too?", {ver});
    else
        question = TN(n, "This game has {0} DLC: add it too?", "This game has {0} DLCs: add them too?");
    ShowConfirm(DisplayName(game), {question}, nullptr);
    for (RelatedOption o : options)
    {
        const char *label = kRelatedOptionLabels[o];
        uint64_t bytes = 0;
        if (o != REL_CHOOSE)
            for (int idx : RelatedQueueFor(o, itemIndex, plan))
                bytes += all[idx].size;
        m_confirm.options.push_back(T(label));
        m_confirm.optionSizes.push_back(o == REL_CHOOSE || bytes == 0 ? "" : FormatBytes(bytes));
        if (o == REL_CHOOSE)
            m_confirm.optionFns.push_back([this, itemIndex, plan, name]() { ShowRelatedChoice(itemIndex, plan, name); });
        else
            m_confirm.optionFns.push_back([this, o, itemIndex, plan, name]() {
                std::vector<int> items = RelatedQueueFor(o, itemIndex, plan);
                EnqueueItems(items, items.size() == 1 ? name : DisplayName(GetCatalog().items[itemIndex]));
            });
    }
}

// Choose...: the update and each DLC, all ticked; game >= 0 is queued first in any case.
void Ui::ShowRelatedChoice(int game, const RelatedPlan &plan, const std::string &name)
{
    const std::vector<Item> &all = GetCatalog().items;
    ShowConfirm(game >= 0 ? "Choose what to add" : "Choose what to download", {name}, nullptr);
    if (plan.update >= 0)
    {
        m_confirm.checks.push_back(TF("Update v{0}", {ShortVersion(plan.updateVersion)}));
        m_confirm.checkBytes.push_back(plan.updateBytes);
    }
    for (size_t i = 0; i < plan.dlcs.size(); i++)
    {
        m_confirm.checks.push_back(DisplayName(all[plan.dlcs[i]]));
        m_confirm.checkBytes.push_back(plan.dlcSizes[i]);
    }
    m_confirm.checked.assign(m_confirm.checks.size(), true);
    m_confirm.baseBytes = game >= 0 ? all[game].size : 0;
    std::string what = game >= 0 ? DisplayName(all[game]) : name;
    m_confirm.onChecked = [this, game, plan, what](const std::vector<bool> &picks) {
        std::vector<int> items = RelatedQueuePicked(game, plan, picks);
        if (items.empty())
        {
            Toast("Nothing selected");
            return;
        }
        EnqueueItems(items, items.size() == 1 ? ShownTitle(GetCatalog().items[items[0]]) : what);
    };
}

void Ui::UpdateDetailsRelated()
{
    m_detailsRelated = m_detailsItem >= 0 ? PlanFor(m_detailsItem) : RelatedPlan();
    int buttons = (int)DetailsRelatedButtons().size();
    if (m_detailsFocus > buttons)
        m_detailsFocus = buttons;
}

std::vector<int> Ui::DetailsRelatedButtons() const
{
    std::vector<int> out;
    const RelatedPlan &p = m_detailsRelated;
    if (p.update >= 0)
        out.push_back(0);
    if (!p.dlcs.empty())
        out.push_back(1);
    if ((p.update >= 0 && !p.dlcs.empty()) || p.dlcs.size() > 1)
        out.push_back(2);
    return out;
}

void Ui::DetailsRelatedAction(int button)
{
    const std::vector<Item> &all = GetCatalog().items;
    const RelatedPlan plan = m_detailsRelated;
    std::string name = DisplayName(all[m_detailsItem]);
    if (button == 0 && plan.update >= 0)
        EnqueueItems(std::vector<int>(1, plan.update), ShownTitle(all[plan.update]));
    else if (button == 1 && !plan.dlcs.empty())
        EnqueueItems(plan.dlcs, plan.dlcs.size() == 1 ? ShownTitle(all[plan.dlcs[0]]) : name);
    else if (button == 2)
        ShowRelatedChoice(-1, plan, name);
}

void Ui::InstallGroupBatch()
{
    const std::vector<Item> &all = GetCatalog().items;
    std::vector<int> picked;
    uint64_t total = 0;

    if (m_gameKind == KIND_UPDATES)
    {
        for (size_t i = 0; i < m_game.items.size(); i++)
            if (IsInstallable(m_game.evals[i].verdict))
            {
                picked.push_back(m_game.items[i]);
                total += all[m_game.items[i]].size;
            }
        if (picked.empty())
        {
            Toast(m_game.blocked > 0 ? "No update for this game fits your FW" : "No needed updates for this game");
            return;
        }
        ShowConfirm("Install needed updates", {m_game.name, TN((long long)picked.size(), "{0} update", "{0} updates") + ", " + FormatBytes(total)},
                    [this, picked]() { EnqueueItems(picked, "updates"); });
    }
    else
    {
        for (size_t k = 0; k < m_gameOrder.size(); k++)
        {
            int idx = m_game.items[m_gameOrder[k]];
            if (DlcInstalledCached(all[idx]))
                continue;
            picked.push_back(idx);
            total += all[idx].size;
        }
        if (picked.empty())
        {
            Toast("Already installed on this console");
            return;
        }
        ShowConfirm("Install all DLCs", {m_game.name, TN((long long)picked.size(), "{0} DLC", "{0} DLCs") + ", " + FormatBytes(total)},
                    [this, picked]() { EnqueueItems(picked, "DLCs"); });
    }
}

void Ui::AskExit()
{
    if (TasksBusy())
    {
        ShowConfirm("Exit FPKGi V2?", {"A download or install is still running.", "Downloads stop; partial files are kept for resuming."},
                    [this]() { m_running = false; });
        return;
    }
    m_running = false;
}

// ----------------------------------------------------------------------------------------
// Input

void Ui::MoveCursor(int &cursor, int &scroll, int count, int delta, int visible)
{
    if (count <= 0)
    {
        cursor = scroll = 0;
        return;
    }
    int next = cursor + delta;
    if (next < 0)
        next = (delta == -1 && cursor == 0) ? count - 1 : 0; // wrap only on single steps
    else if (next >= count)
        next = (delta == 1 && cursor == count - 1) ? 0 : count - 1;
    if (cursor != next)
        m_selChangeMs = NowMs();
    cursor = next;
    if (cursor < scroll)
        scroll = cursor;
    if (cursor >= scroll + visible)
        scroll = cursor - visible + 1;
    if (scroll > count - visible)
        scroll = count - visible > 0 ? count - visible : 0;
    m_dirty = true;
}

void Ui::PressKey(Key key)
{
    m_lastInputMs = NowMs();
    if (key == K_UP || key == K_DOWN || key == K_LEFT || key == K_RIGHT)
    {
        int64_t now = NowMs();
        if (key == m_lastDir && now - m_lastDirMs < 40)
            return; // the same press arriving as button and hat
        m_lastDir = key;
        m_lastDirMs = now;
        m_heldKey = key;
        m_heldSince = NowMs();
        m_lastRepeat = m_heldSince;
    }
    HandleKey(key);
}

// Left stick as a d-pad, polled every frame: centre calibrated from the first reading, engages
// past 50% travel, releases under 30% (hysteresis), only the dominant axis counts, right stick and
// triggers ignored. On the console the release event could be missing, leaving the direction stuck
// and repeating.
void Ui::PollStick()
{
    if (!m_pad)
        return;
    // The pad's own state when available (SDL's axis value could stay stuck after a release).
    int rawX = 0, rawY = 0;
    bool direct = PadDirectLeftStick(&rawX, &rawY);
    if (!direct)
    {
        rawX = SDL_JoystickGetAxis(m_pad, 0);
        rawY = SDL_JoystickGetAxis(m_pad, 1);
    }
    if (!m_stickCalibrated)
    {
        m_stickCenterX = rawX > -16000 && rawX < 16000 ? rawX : 0;
        m_stickCenterY = rawY > -16000 && rawY < 16000 ? rawY : 0;
        m_stickCalibrated = true;
        LogFmt(LOG_INFO, "Left stick: %d axes, centre calibrated at x=%d y=%d", SDL_JoystickNumAxes(m_pad), m_stickCenterX,
               m_stickCenterY);
    }
    int64_t now = NowMs();
    // Logged on change and, for 2 s after each push, every 100 ms (to see a release that never comes).
    bool afterPush = m_stickDir != K_NONE || now - m_stickPushMs < 2000;
    if (m_stickLogs < 200 && now - m_stickLastLogMs > 100 && (afterPush || rawX != m_stickLastRawX || rawY != m_stickLastRawY))
    {
        LogFmt(LOG_DEBUG, "Left stick %s x=%d y=%d (direction %d)", direct ? "pad" : "SDL", rawX, rawY, (int)m_stickDir);
        m_stickLogs++;
        m_stickLastLogMs = now;
    }
    m_stickLastRawX = rawX;
    m_stickLastRawY = rawY;
    m_stickX = rawX - m_stickCenterX;
    m_stickY = rawY - m_stickCenterY;

    int ax = m_stickX < 0 ? -m_stickX : m_stickX, ay = m_stickY < 0 ? -m_stickY : m_stickY;
    const int kEngage = 16384, kRelease = 9830;
    Key dir = m_stickDir;
    if (m_stickDir == K_NONE)
    {
        if (ax >= kEngage || ay >= kEngage)
            dir = ay >= ax ? (m_stickY < 0 ? K_UP : K_DOWN) : (m_stickX < 0 ? K_LEFT : K_RIGHT);
    }
    else
    {
        bool vertical = m_stickDir == K_UP || m_stickDir == K_DOWN;
        int along = vertical ? ay : ax, across = vertical ? ax : ay;
        if (along < kRelease && across < kEngage)
            dir = K_NONE;
        else if (across >= kEngage && across > along * 2)
            dir = vertical ? (m_stickX < 0 ? K_LEFT : K_RIGHT) : (m_stickY < 0 ? K_UP : K_DOWN);
    }
    if (dir != m_stickDir)
    {
        if (m_heldKey == m_stickDir)
            m_heldKey = K_NONE;
        m_stickDir = dir;
        if (dir != K_NONE)
        {
            m_lastDir = K_NONE; // not a duplicate of a d-pad event
            m_stickPushMs = now;
            PressKey(dir);
        }
    }
}

void Ui::PollInput()
{
    SDL_Event ev;
    while (SDL_PollEvent(&ev))
    {
        switch (ev.type)
        {
        case SDL_JOYBUTTONDOWN:
        {
            Key k = K_NONE;
            switch (ev.jbutton.button)
            {
            case PAD_CROSS: k = K_CROSS; break;
            case PAD_CIRCLE: k = K_CIRCLE; break;
            case PAD_SQUARE: k = K_SQUARE; break;
            case PAD_TRIANGLE: k = K_TRIANGLE; break;
            case PAD_L1: k = K_L1; break;
            case PAD_R1: k = K_R1; break;
            case PAD_L2: k = K_L2; break;
            case PAD_R2: k = K_R2; break;
            case PAD_OPTIONS: k = K_OPTIONS; break;
            case PAD_TOUCH: k = K_TOUCH; break;
            case PAD_UP: k = K_UP; m_dpadButtons = true; break;
            case PAD_DOWN: k = K_DOWN; m_dpadButtons = true; break;
            case PAD_LEFT: k = K_LEFT; m_dpadButtons = true; break;
            case PAD_RIGHT: k = K_RIGHT; m_dpadButtons = true; break;
            default: break;
            }
            if (k != K_NONE)
                PressKey(k);
            break;
        }
        case SDL_JOYBUTTONUP:
            if ((ev.jbutton.button == PAD_UP && m_heldKey == K_UP) || (ev.jbutton.button == PAD_DOWN && m_heldKey == K_DOWN) ||
                (ev.jbutton.button == PAD_LEFT && m_heldKey == K_LEFT) || (ev.jbutton.button == PAD_RIGHT && m_heldKey == K_RIGHT))
                m_heldKey = K_NONE;
            break;
        case SDL_JOYHATMOTION:
            if (m_dpadButtons)
                break;
            if (ev.jhat.value & SDL_HAT_UP)
                PressKey(K_UP);
            else if (ev.jhat.value & SDL_HAT_DOWN)
                PressKey(K_DOWN);
            else if (ev.jhat.value & SDL_HAT_LEFT)
                PressKey(K_LEFT);
            else if (ev.jhat.value & SDL_HAT_RIGHT)
                PressKey(K_RIGHT);
            else
                m_heldKey = K_NONE;
            break;
        case SDL_JOYAXISMOTION:
            break; // the stick is polled below (events alone left it stuck on the console)
        case SDL_JOYDEVICEADDED:
            if (!m_pad)
                m_pad = SDL_JoystickOpen(0);
            break;
        case SDL_QUIT:
            m_running = false;
            break;
        default:
            break;
        }
    }

    PollStick();

    // Auto-repeat for held directions.
    if (m_heldKey != K_NONE)
    {
        int64_t now = NowMs();
        if (now - m_heldSince > 380 && now - m_lastRepeat > 65)
        {
            m_lastRepeat = now;
            HandleKey(m_heldKey);
        }
    }
}

// A toast that refuses or reports a failure (UI sound "error"): judged on the English key it was made from, kept by Toast().
bool Ui::ToastIsRefusal(const std::string &) const
{
    const std::string &k = m_toastKey;
    static const char *const kWords[] = {"can't", "Can't", "failed", "Failed", "Not ", "not ", "No ", "Wait", "rejected", "too low", "error",
                                         "Error", "unavailable", "expired", "revoked", "Already"};
    for (const char *w : kWords)
        if (k.find(w) != std::string::npos)
            return true;
    return false;
}

// UI sounds (uisound.hpp), from what a key did: a dialog or a page opening, a step back, a choice, a refusal (a toast that says so), or a
// cursor move. Nothing in the trailer player.
void Ui::HandleKey(Key key)
{
    Screen before = m_screen;
    bool dialogBefore = m_confirm.active;
    std::string toastBefore = m_toast;
    int64_t toastUntilBefore = m_toastUntil;
    HandleKeyInner(key);
    if (before == SCR_PLAYER || m_screen == SCR_PLAYER || m_imeOpen)
        return;
    bool toasted = m_toastUntil != toastUntilBefore || m_toast != toastBefore;
    if (toasted && ToastIsRefusal(m_toast))
        UiSoundPlay(UISND_ERROR);
    else if ((m_confirm.active && !dialogBefore) || (m_screen != before && key != K_CIRCLE && m_screen != SCR_BROWSE))
        UiSoundPlay(UISND_OPEN);
    else if (key == K_CIRCLE)
        UiSoundPlay(UISND_BACK);
    else if (key == K_CROSS)
        UiSoundPlay(UISND_CONFIRM);
    else if (key == K_UP || key == K_DOWN || key == K_LEFT || key == K_RIGHT || key == K_L1 || key == K_R1 || key == K_L2 || key == K_R2)
        UiSoundPlay(UISND_MOVE);
}

void Ui::HandleKeyInner(Key key)
{
    m_dirty = true;
    if (m_imeOpen)
        return; // the system keyboard has the pad
    if (m_screen == SCR_PLAYER && !m_confirm.active)
    {
        HandlePlayer(key); // OPTIONS / TOUCHPAD don't leave the player
        return;
    }

    if (m_confirm.active && (!m_confirm.options.empty() || !m_confirm.checks.empty()))
    {
        // Choices: one per row. Checklist: a row per entry, then the "Add to queue" row.
        bool list = !m_confirm.options.empty();
        int rows = list ? (int)m_confirm.options.size() : (int)m_confirm.checks.size() + 1;
        int &c = m_confirm.cursor;
        if (key == K_UP || key == K_DOWN)
            c = (c + (key == K_UP ? rows - 1 : 1)) % rows;
        else if (key == K_L2 || key == K_LEFT)
            c = std::max(0, c - 8);
        else if (key == K_R2 || key == K_RIGHT)
            c = std::min(rows - 1, c + 8);
        else if (key == K_CIRCLE)
            m_confirm.active = false;
        else if (key == K_CROSS && list)
        {
            m_confirm.active = false;
            std::function<void()> fn = m_confirm.optionFns[c];
            fn();
        }
        else if (key == K_CROSS && c < (int)m_confirm.checked.size())
        {
            size_t ticked = std::count(m_confirm.checked.begin(), m_confirm.checked.end(), true);
            if (m_confirm.checked[c] && ticked <= m_confirm.minChecked)
                Toast(m_confirm.minCheckedHint, 2500); // the last ones stay ticked
            else
                m_confirm.checked[c] = !m_confirm.checked[c];
        }
        else if (key == K_CROSS && (size_t)std::count(m_confirm.checked.begin(), m_confirm.checked.end(), true) < m_confirm.minChecked)
            Toast(m_confirm.minCheckedHint, 2500);
        else if (key == K_CROSS)
        {
            m_confirm.active = false;
            std::function<void(const std::vector<bool> &)> fn = m_confirm.onChecked;
            std::vector<bool> picks = m_confirm.checked;
            if (fn)
                fn(picks);
        }
        return;
    }
    if (m_confirm.active)
    {
        if (m_confirm.info && key == K_CIRCLE)
            key = K_CROSS;
        if (key == K_CROSS)
        {
            m_confirm.active = false;
            std::function<void()> fn = m_confirm.onYes;
            if (fn)
                fn();
        }
        else if (key == K_CIRCLE)
            m_confirm.active = false;
        return;
    }

    // OPTIONS: Settings from anywhere (again: close them). TOUCHPAD: download queue.
    if (key == K_OPTIONS && m_screen != SCR_LOADING)
    {
        if (m_screen == SCR_SETTINGS || m_screen == SCR_DISKS || m_screen == SCR_CREDITS)
            m_screen = m_settingsReturn;
        else
        {
            m_settingsReturn = m_screen;
            m_settingsCursor = 0;
            m_settingsScroll = 0;
            m_screen = SCR_SETTINGS;
        }
        return;
    }
    if (key == K_TOUCH && m_screen != SCR_LOADING)
    {
        if (m_screen == SCR_DOWNLOADS)
            m_screen = m_downloadsReturn == SCR_DOWNLOADS ? SCR_BROWSE : m_downloadsReturn;
        else
        {
            m_downloadsReturn = m_screen;
            m_screen = SCR_DOWNLOADS;
        }
        return;
    }

    switch (m_screen)
    {
    case SCR_LOADING:
        if (key == K_CIRCLE)
            AskExit();
        break;
    case SCR_BROWSE: HandleBrowse(key); break;
    case SCR_GAME: HandleGame(key); break;
    case SCR_DETAILS: HandleDetails(key); break;
    case SCR_DOWNLOADS: HandleDownloads(key); break;
    case SCR_SETTINGS: HandleSettings(key); break;
    case SCR_FILTERS: HandleFilters(key); break;
    case SCR_KEYBOARD: HandleKeyboard(key); break;
    case SCR_PLAYER: HandlePlayer(key); break;
    case SCR_DISKS:
    case SCR_CREDITS:
        if (key == K_CIRCLE || key == K_CROSS)
            m_screen = SCR_SETTINGS;
        break;
    }
}

void Ui::HandleBrowse(Key key)
{
    TabView &v = m_views[m_tab];
    bool grouped = m_tab == TAB_UPDATES || m_tab == TAB_DLCS;
    int count = grouped ? (int)v.groups.size() : (int)v.items.size();

    switch (key)
    {
    case K_UP: MoveCursor(v.cursor, v.scroll, count, -1, m_lay.rows); break;
    case K_DOWN: MoveCursor(v.cursor, v.scroll, count, 1, m_lay.rows); break;
    case K_LEFT:
    case K_L2: MoveCursor(v.cursor, v.scroll, count, -m_lay.rows, m_lay.rows); break;
    case K_RIGHT:
    case K_R2: MoveCursor(v.cursor, v.scroll, count, m_lay.rows, m_lay.rows); break;
    case K_L1:
        m_tab = (m_tab + TAB_COUNT - 1) % TAB_COUNT;
        Covers::TrimQueue();
        break;
    case K_R1:
        m_tab = (m_tab + 1) % TAB_COUNT;
        Covers::TrimQueue();
        break;
    case K_CROSS:
        if (count == 0)
            break;
        if (grouped)
            OpenGame(v.groups[v.cursor], m_tab == TAB_UPDATES ? KIND_UPDATES : KIND_DLC);
        else
            RequestInstall(v.items[v.cursor], nullptr);
        break;
    case K_TRIANGLE:
        OpenFilters();
        break;
    case K_SQUARE:
        if (count == 0)
            break;
        if (grouped)
        {
            const Group &g = v.groups[v.cursor];
            OpenDetails(g.baseIndex >= 0 ? g.baseIndex : g.items[0]);
        }
        else
            OpenDetails(v.items[v.cursor]);
        break;
    case K_CIRCLE:
    {
        if (m_filter.Active())
        {
            ClearFilters(); // Circle first takes the search & filters off, then it is the usual exit
            Toast("Filters cleared", 1500);
            break;
        }
        int64_t now = NowMs();
        if (now - m_exitPressAt < 2000)
            AskExit();
        else
        {
            m_exitPressAt = now;
            Toast("Press Circle again to exit", 2000);
        }
        break;
    }
    default:
        break;
    }
}

void Ui::HandleGame(Key key)
{
    int count = (int)m_gameOrder.size();
    switch (key)
    {
    case K_UP:
        if (m_gameCursor == 0 && !m_everything.empty())
            m_gameCursor = -1;
        else if (m_gameCursor > 0)
            MoveCursor(m_gameCursor, m_gameScroll, count, -1, GameRows());
        break;
    case K_DOWN:
        if (m_gameCursor < 0)
            m_gameCursor = count > 0 ? 0 : -1;
        else
            MoveCursor(m_gameCursor, m_gameScroll, count, 1, GameRows());
        break;
    case K_LEFT:
    case K_L2:
        if (m_gameCursor >= 0)
            MoveCursor(m_gameCursor, m_gameScroll, count, -GameRows(), GameRows());
        break;
    case K_RIGHT:
    case K_R2:
        if (m_gameCursor < 0)
            m_gameCursor = 0;
        MoveCursor(m_gameCursor, m_gameScroll, count, GameRows(), GameRows());
        break;
    case K_CROSS:
        if (m_gameCursor < 0)
            InstallEverything();
        else if (count > 0)
        {
            int k = m_gameOrder[m_gameCursor];
            RequestInstall(m_game.items[k], m_gameKind == KIND_UPDATES ? &m_game.evals[k] : nullptr);
        }
        break;
    case K_SQUARE:
        InstallGroupBatch();
        break;
    case K_TRIANGLE:
        if (count > 0 && m_gameCursor >= 0)
            OpenDetails(m_game.items[m_gameOrder[m_gameCursor]]);
        break;
    case K_CIRCLE:
        m_screen = SCR_BROWSE;
        break;
    default:
        break;
    }
}

void Ui::HandleDetails(Key key)
{
    int shots = 0;
    if (m_detailsItem >= 0)
        shots = (int)ShotIndices(MetaFor(GetCatalog().items[m_detailsItem], nullptr)).size();
    if (m_shotViewer >= 0)
    {
        // Full-screen screenshot: Left/Right through them, Circle / Cross / Triangle back to the page.
        if ((key == K_LEFT || key == K_RIGHT) && shots > 0)
            m_shotViewer = (m_shotViewer + (key == K_LEFT ? shots - 1 : 1)) % shots;
        else if (key == K_CIRCLE || key == K_CROSS || key == K_TRIANGLE)
        {
            if (m_shotFocus >= 0)
                m_shotFocus = std::min(m_shotViewer, shots - 1);
            m_shotViewer = -1;
        }
        return;
    }
    bool trailer = m_detailsItem >= 0 && !MetaFor(GetCatalog().items[m_detailsItem], nullptr).videos.empty();
    if (!trailer)
        m_trailerFocus = false;
    if (m_shotFocus >= shots)
        m_shotFocus = shots - 1;
    if (m_trailerFocus && !m_descExpanded && !m_detailsAdvanced)
    {
        // The Trailer button right of the main button: X plays it, Left back to the button, Right to the screenshots.
        if (key == K_CROSS)
        {
            OpenTrailer();
            return;
        }
        if (key == K_LEFT)
        {
            m_trailerFocus = false;
            return;
        }
        if (key == K_RIGHT)
        {
            if (shots > 0)
            {
                m_trailerFocus = false;
                m_shotFocus = 0;
            }
            return;
        }
    }
    if (m_shotFocus >= 0 && !m_descExpanded && !m_detailsAdvanced)
    {
        // The thumbnails right of the main button: Left/Right between them (Left of the first: the trailer button or
        // the main button), X opens one.
        if (key == K_LEFT)
        {
            m_shotFocus--;
            if (m_shotFocus < 0 && trailer)
                m_trailerFocus = true;
            return;
        }
        if (key == K_RIGHT)
        {
            m_shotFocus = std::min(shots - 1, m_shotFocus + 1);
            return;
        }
        if (key == K_CROSS)
        {
            m_shotViewer = m_shotFocus;
            return;
        }
    }
    if (key == K_RIGHT && !m_descExpanded && !m_detailsAdvanced && m_detailsFocus == 0 && m_shotFocus < 0 && !m_trailerFocus &&
        (trailer || shots > 0))
    {
        if (trailer)
            m_trailerFocus = true;
        else
            m_shotFocus = 0;
        return;
    }
    if (key == K_SQUARE || key == K_TRIANGLE)
    {
        m_shotFocus = -1;
        m_trailerFocus = false;
    }
    if (key == K_CIRCLE && m_descExpanded)
        m_descExpanded = false;
    else if (key == K_CIRCLE)
        m_screen = m_detailsReturn;
    else if (key == K_SQUARE)
    {
        m_detailsAdvanced = !m_detailsAdvanced;
        m_descExpanded = false;
    }
    else if (key == K_TRIANGLE && !m_detailsAdvanced && m_detailsItem >= 0)
    {
        const GameMeta &meta = MetaFor(GetCatalog().items[m_detailsItem], nullptr);
        if (!meta.description.empty() || !meta.features.empty() || !meta.ageDescriptors.empty())
        {
            m_descExpanded = !m_descExpanded;
            m_descScroll = 0;
        }
    }
    else if (key == K_LEFT && !m_descExpanded && m_detailsFocus == 0 && !DetailsRelatedButtons().empty())
        m_detailsFocus = 1; // the related content column is left of the main button
    else if (key == K_RIGHT && !m_descExpanded && m_detailsFocus > 0)
        m_detailsFocus = 0;
    else if ((key == K_UP || key == K_DOWN) && !m_descExpanded && m_detailsFocus > 0)
        m_detailsFocus = std::max(1, std::min((int)DetailsRelatedButtons().size(), m_detailsFocus + (key == K_UP ? -1 : 1)));
    else if ((key == K_UP || key == K_DOWN) && !m_detailsAdvanced)
        m_descScroll = std::max(0, std::min(m_descMaxScroll, m_descScroll + (key == K_UP ? -3 : 3)));
    else if (key == K_CROSS && !m_descExpanded && m_detailsFocus > 0)
    {
        std::vector<int> buttons = DetailsRelatedButtons();
        if (m_detailsFocus <= (int)buttons.size())
            DetailsRelatedAction(buttons[m_detailsFocus - 1]);
    }
    else if (key == K_CROSS && m_detailsItem >= 0)
    {
        DetailsAction act = DetailsPrimary();
        if (!act.enabled)
        {
            Toast(act.why, 2500);
            return;
        }
        m_screen = m_detailsReturn;
        RequestInstall(m_detailsItem, m_detailsHasEval ? &m_detailsEval : nullptr);
    }
}

void Ui::HandleDownloads(Key key)
{
    if (key == K_CIRCLE)
    {
        m_screen = m_downloadsReturn == SCR_DOWNLOADS ? SCR_BROWSE : m_downloadsReturn;
        return;
    }
    TaskStatus st = TasksGetStatus();
    if (key == K_SQUARE && st.active)
    {
        ShowConfirm("Cancel current task?",
                    {st.name, st.phase == PHASE_INSTALLING ? "The console keeps installing; FPKGi stops following it."
                                                           : (g_config.deleteOnCancel ? "The partial file is deleted." : "The partial file is kept for resuming.")},
                    []() { TasksCancelCurrent(); });
    }
    else if (key == K_TRIANGLE && (st.active || st.queued > 0))
    {
        ShowConfirm("Cancel everything?", {TN(st.queued + (st.active ? 1 : 0), "{0} task will be cancelled.", "{0} tasks will be cancelled.")},
                    []() { TasksCancelAll(); });
    }
}

std::vector<SettingRow> Ui::BuildSettings()
{
    std::vector<SettingRow> rows;
    auto onOff = [](bool v) { return std::string(v ? "On" : "Off"); };
    auto header = [&rows](const char *title) { rows.push_back({title, "", "", nullptr, ROW_HEADER}); };
    Ui *self = this;

    header("Downloads");
    rows.push_back({"Downloads", "", "What is downloading and what comes next (also TOUCHPAD).", [self](int) {
                        self->m_downloadsReturn = self->m_settingsReturn;
                        self->m_screen = SCR_DOWNLOADS;
                    }, ROW_OPEN});
    rows.push_back({"Storage", "", "Free space on the console and on USB / extended storage.", [self](int) {
                        self->m_disks = ListDisks();
                        self->m_screen = SCR_DISKS;
                    }, ROW_OPEN});
    rows.push_back({"Delete partial file on cancel", onOff(g_config.deleteOnCancel), "Off keeps what was downloaded so a cancelled download continues next time.",
                    [](int) { g_config.deleteOnCancel = !g_config.deleteOnCancel; SaveConfig(); }});

    header("Installation");
    rows.push_back({"Install after download", onOff(g_config.installAfter), "Install each game as soon as its download finishes.",
                    [](int) { g_config.installAfter = !g_config.installAfter; SaveConfig(); }});
    rows.push_back({"Delete after install", onOff(g_config.deleteAfter), "Free the space of the downloaded file once the game is installed.",
                    [](int) { g_config.deleteAfter = !g_config.deleteAfter; SaveConfig(); }});
    rows.push_back({"Clean up after install", onOff(g_config.cleanupAfter), "Remove the console's leftover install files (download0.dat) once the install is confirmed.",
                    [](int) { g_config.cleanupAfter = !g_config.cleanupAfter; SaveConfig(); }});

    header("Appearance");
    static const char *themeKeys[] = {"classic", "ps4", "ps5"};
    static const char *themeLabels[] = {"Classic", "PS4", "PS5"};
    int themeIdx = m_theme;
    rows.push_back({"UI style", themeLabels[themeIdx], "Classic (FPKGi V2), PS4 (animated waves, game card) or PS5 (clean, rounded cards). Controls are the same in all.",
                    [self, themeIdx](int dir) {
                        g_config.uiStyle = themeKeys[(themeIdx + 3 + (dir < 0 ? -1 : 1)) % 3];
                        SaveConfig();
                        self->ApplyTheme();
                    }});
    {
        // Language: Automatic (the console's) or one of assets/lang.
        const std::vector<LanguageInfo> &langs = Languages();
        std::string value = T("Automatic");
        int idx = 0; // 0 = auto, i + 1 = langs[i]
        for (size_t i = 0; i < langs.size(); i++)
            if (g_config.language == langs[i].code)
            {
                value = langs[i].name;
                idx = (int)i + 1;
            }
        rows.push_back({"Language", value, "Language of the app. Automatic follows the console's system language.",
                        [self, idx](int dir) {
                            const std::vector<LanguageInfo> &l = Languages();
                            int n = (int)l.size() + 1;
                            int next = (idx + n + (dir < 0 ? -1 : 1)) % n;
                            g_config.language = next == 0 ? "auto" : l[next - 1].code;
                            SaveConfig();
                            I18nSelect(g_config.language);
                            self->m_font.SetExtraMemory(I18nCjkFontData());
                            self->m_dirty = true;
                        }});
    }

    rows.push_back({"UI sounds", onOff(g_config.uiSounds), "Short sounds when moving, choosing and going back. Silent while a trailer plays.",
                    [](int) {
                        g_config.uiSounds = !g_config.uiSounds;
                        SaveConfig();
                        UiSoundPlay(UISND_CONFIRM);
                    }});
    if (g_config.uiSounds)
        rows.push_back({"UI sounds volume", std::to_string(g_config.uiSoundsVolume) + "%", "How loud the UI sounds are. Left and right change it.",
                        [](int dir) {
                            int v = g_config.uiSoundsVolume + (dir < 0 ? -10 : 10);
                            g_config.uiSoundsVolume = v < 10 ? 10 : v > 100 ? 100 : v;
                            SaveConfig();
                            UiSoundPlay(UISND_MOVE);
                        }});
    header("Content");
    rows.push_back({"Regions", RegionSummary(), "Shows the titles of the ticked regions. Titles with no region always show.",
                    [self](int) { self->ShowRegionChoice(); }, ROW_OPEN});
    rows.push_back({"Hide installed games", onOff(g_config.hideInstalled), "Hide games already on the console, updates it already has and downloaded packages.",
                    [self](int) { g_config.hideInstalled = !g_config.hideInstalled; SaveConfig(); self->RebuildViews(); }});
    static const char *sortTypes[] = {"name", "size", "region", "titleid"};
    static const char *sortLabels[] = {"Name", "Size", "Region", "Title ID"};
    int sortIdx = 0;
    for (int i = 0; i < 4; i++)
        if (g_config.sortType == sortTypes[i])
            sortIdx = i;
    rows.push_back({"Sort by", sortLabels[sortIdx], "Order of the Games and All lists.", [self, sortIdx](int dir) {
                        g_config.sortType = sortTypes[(sortIdx + 4 + (dir < 0 ? -1 : 1)) % 4];
                        SaveConfig();
                        self->RebuildViews();
                    }});
    rows.push_back({"Sort order", g_config.ascending ? "Ascending" : "Descending", "Ascending (A to Z, smallest first) or descending.", [self](int) {
                        g_config.ascending = !g_config.ascending;
                        SaveConfig();
                        self->RebuildViews();
                    }});
    rows.push_back({"Fetch info from PlayStation Store", onOff(g_config.storeMetadata),
                    "Show the description, genres, publisher and age rating from the PlayStation Store on a game's page.",
                    [](int) { g_config.storeMetadata = !g_config.storeMetadata; SaveConfig(); }});
    rows.push_back({"Reload content", "", "Load the game lists again.", [self](int) {
                        if (TasksBusy())
                        {
                            self->Toast("Wait for the downloads to finish first");
                            return;
                        }
                        LoadConfig();
                        self->m_appExists.clear();
                        self->m_appVersion.clear();
                        StartCatalogLoad();
                        self->m_screen = SCR_LOADING;
                    }, ROW_ACTION});

    rows.push_back({"Advanced", m_showAdvanced ? "Shown" : "Hidden",
                    "Download method, installer, content sources, app updates and the debug log. The defaults work for most people.",
                    [self](int) {
                        self->m_showAdvanced = !self->m_showAdvanced;
                        if (self->m_showAdvanced)
                            self->m_settingsScroll = self->m_settingsCursor; // its rows come into view under the title
                    }, ROW_HEADER_TOGGLE});
    if (m_showAdvanced)
    {
        // Read once at start (Piglet can be set up only once per process): the change applies next time.
        bool gpu = g_config.renderer == "gpu";
        const char *rendererLabel = gpu ? "GPU (experimental)" : "CPU";
        rows.push_back({"Renderer", rendererLabel,
                        "CPU draws the screen in software. GPU uses the console's graphics chip. Applies the next time the app starts; if the GPU can't start, the CPU is used.",
                        [self, gpu](int) {
                            g_config.renderer = gpu ? "cpu" : "gpu";
                            SaveConfig();
                            self->Toast("Restart the app to change the renderer", 3500);
                        }});
        rows.push_back({"Direct Download", onOff(g_config.directDownload),
                        "On: FPKGi downloads the PKG (parallel ranges) and installs it. Off: the console's downloader installs from the URL (BGFT web install).",
                        [](int) { g_config.directDownload = !g_config.directDownload; SaveConfig(); }});
        rows.push_back({"Install method", g_config.installViaAppInst ? "AppInstUtil (experimental)" : "BGFT",
                        "BGFT is FPKGi's method. AppInstUtil calls sceAppInstUtilAppInstallPkg and falls back to BGFT if it fails.",
                        [](int) { g_config.installViaAppInst = !g_config.installViaAppInst; SaveConfig(); }});
        std::string device = PortalDeviceId();
        if (!PortalHost().empty())
            rows.push_back({"Use PKG portal", onOff(g_config.usePortal),
                            TF("Load Games, Updates, DLC and Apps from the portal set in config.json (APPLICATION.portalHost); "
                               "device headers are sent only there. Falls back to the CONTENT_URLS and local lists. Device: {0}. "
                               "Takes effect on Reload content.",
                               {device.empty() ? std::string(T("unknown")) : device.substr(0, 8)}),
                            [](int) { g_config.usePortal = !g_config.usePortal; SaveConfig(); }});
        rows.push_back({"Load lists from the web", onOff(g_config.populateViaWeb),
                        "Download the content JSONs from the URLs in config.json (CONTENT_URLS) at start.",
                        [](int) { g_config.populateViaWeb = !g_config.populateViaWeb; SaveConfig(); }});
        rows.push_back({"App updates (signed)", onOff(g_config.selfUpdate),
                        TF("At start, look for a FPKGi V2 update signed by DontCryAndPlay in its GitHub releases "
                           "(APPLICATION.updateUrl in config.json replaces them). Unsigned or altered updates are never installed. URL: {0}",
                           {SelfUpdateUrl()}),
                        [](int) { g_config.selfUpdate = !g_config.selfUpdate; SaveConfig(); }});
        rows.push_back({"Check for app update now", "", "Asks the GitHub releases (or APPLICATION.updateUrl) now.", [self](int) {
                            self->m_manualUpdateCheck = true;
                            StartSelfUpdateCheck(true);
                            self->Toast("Checking for a FPKGi V2 update...");
                        }, ROW_ACTION});
        rows.push_back({"Debug mode", onOff(g_config.debugLog),
                        "Write a log of what the app does, to report problems. Off: nothing is written to the console.",
                        [](int) {
                            g_config.debugLog = !g_config.debugLog;
                            SaveConfig();
                            LogSetFileEnabled(g_config.debugLog);
                            LogFmt(LOG_INFO, "Debug mode on.");
                        }});
    }

    header("FPKGi V2");
    rows.push_back({"Controls & credits", "", "Button map and credits.", [self](int) { self->m_screen = SCR_CREDITS; }, ROW_OPEN});
    rows.push_back({"Exit FPKGi V2", "", "Close FPKGi V2 and go back to the home screen.", [self](int) { self->AskExit(); }, ROW_ACTION});
    return rows;
}

namespace
{
const int kSettingsRowH = 62, kSettingsHeaderH = 52;

bool SettingsFocusable(const SettingRow &r)
{
    return r.kind != ROW_HEADER;
}

int SettingsRowHeight(const SettingRow &r)
{
    return r.kind == ROW_HEADER || r.kind == ROW_HEADER_TOGGLE ? kSettingsHeaderH : kSettingsRowH;
}
} // namespace

// The cursor never rests on a section title; the scroll keeps it in view together with the title above it.
void Ui::SettingsFixView(const std::vector<SettingRow> &rows)
{
    int count = (int)rows.size();
    if (count == 0)
    {
        m_settingsCursor = m_settingsScroll = 0;
        return;
    }
    if (m_settingsCursor >= count)
        m_settingsCursor = count - 1;
    while (m_settingsCursor < count - 1 && !SettingsFocusable(rows[m_settingsCursor]))
        m_settingsCursor++;
    const int avail = LIST_H - 40;
    if (m_settingsScroll > m_settingsCursor)
        m_settingsScroll = m_settingsCursor;
    if (m_settingsCursor > 0 && !SettingsFocusable(rows[m_settingsCursor - 1]) && m_settingsScroll > m_settingsCursor - 1)
        m_settingsScroll = m_settingsCursor - 1;
    auto height = [&](int from, int to) { // rows from..to inclusive
        int h = 0;
        for (int i = from; i <= to && i < count; i++)
            h += SettingsRowHeight(rows[i]);
        return h;
    };
    while (m_settingsScroll < m_settingsCursor && height(m_settingsScroll, m_settingsCursor) > avail)
        m_settingsScroll++;
    while (m_settingsScroll > 0 && height(m_settingsScroll - 1, count - 1) <= avail)
        m_settingsScroll--; // no empty space under the last row
}

void Ui::HandleSettings(Key key)
{
    std::vector<SettingRow> rows = BuildSettings();
    int count = (int)rows.size();
    SettingsFixView(rows);
    switch (key)
    {
    case K_UP:
    case K_DOWN:
    {
        int dir = key == K_UP ? -1 : 1, next = m_settingsCursor;
        for (int n = 0; n < count; n++)
        {
            next = (next + dir + count) % count;
            if (SettingsFocusable(rows[next]))
                break;
        }
        m_settingsCursor = next;
        m_selChangeMs = NowMs();
        SettingsFixView(rows);
        break;
    }
    case K_CROSS:
        if (m_settingsCursor < count && rows[m_settingsCursor].change)
            rows[m_settingsCursor].change(1);
        break;
    case K_RIGHT:
    case K_LEFT:
        // Values step through their choices; the Advanced title unfolds (Right) and folds (Left); the rest need X.
        if (m_settingsCursor < count && rows[m_settingsCursor].change)
        {
            int kind = rows[m_settingsCursor].kind;
            if (kind == ROW_VALUE || (kind == ROW_HEADER_TOGGLE && m_showAdvanced == (key == K_LEFT)))
                rows[m_settingsCursor].change(key == K_LEFT ? -1 : 1);
        }
        break;
    case K_CIRCLE:
        m_screen = m_settingsReturn;
        break;
    default:
        break;
    }
}

// ---- search & filters ----

namespace
{
const double kRatingSteps[] = {0, 2, 3, 3.5, 4, 4.5};
const int kAgeSteps[] = {0, 3, 7, 12, 16};
const char *const kModeNames[MODE_COUNT] = {"Single player", "Local multiplayer", "Online play", "Co-op", "PlayStation VR"};
// Built-in keyboard: 4 rows of 10 keys, then Space / Delete / Clear / Done (each 2.5 columns wide).
const char *const kKbdRows[4] = {"1234567890", "qwertyuiop", "asdfghjkl'", "zxcvbnm-:&"};
const char *const kKbdSpecial[4] = {"Space", "Delete", "Clear", "Done"};
const int kSearchMax = 40; // characters

std::string RatingText(double r)
{
    char buf[32];
    snprintf(buf, sizeof(buf), r == (int)r ? "\xE2\x98\x85 %.0f+" : "\xE2\x98\x85 %.1f+", r);
    return buf;
}

std::string Utf8DropLast(std::string s)
{
    while (!s.empty() && ((unsigned char)s.back() & 0xC0) == 0x80)
        s.pop_back();
    if (!s.empty())
        s.pop_back();
    return s;
}

size_t Utf8Length(const std::string &s)
{
    size_t n = 0;
    for (unsigned char c : s)
        if ((c & 0xC0) != 0x80)
            n++;
    return n;
}
} // namespace

std::string Ui::FilterSummary()
{
    std::vector<std::string> parts;
    if (!m_filter.text.empty())
        parts.push_back("\xE2\x80\x9C" + m_filter.text + "\xE2\x80\x9D");
    if (!m_filter.genres.empty())
    {
        std::string g;
        for (auto &name : m_filter.genres)
            g += (g.empty() ? "" : ", ") + name;
        parts.push_back(g);
    }
    if (m_filter.minRating > 0)
        parts.push_back(RatingText(m_filter.minRating));
    if (m_filter.maxAge > 0)
        parts.push_back(TF("Age up to {0}", {std::to_string(m_filter.maxAge)}));
    for (int i = 0; i < MODE_COUNT; i++)
        if (m_filter.modes & (1u << i))
            parts.push_back(T(kModeNames[i]));
    std::string out;
    for (auto &p : parts)
        out += (out.empty() ? "" : "  \xE2\x80\xA2  ") + p;
    return out;
}

void Ui::OpenFilters()
{
    FilterDataStart(); // the index (once a day) and the local summary
    ApplyFilters();    // with whatever data arrived since
    m_filterCursor = 0;
    m_screen = SCR_FILTERS;
}

void Ui::OpenKeyboard()
{
    if (ImeDialogOpen(T("Search"), m_filter.text, kSearchMax))
    {
        m_imeOpen = true;
        return;
    }
    m_kbdBefore = m_kbdText = m_filter.text;
    m_kbdRow = 1;
    m_kbdCol = 0;
    m_screen = SCR_KEYBOARD;
}

void Ui::ShowGenreChoice()
{
    // Every genre the data knows for the titles in the lists, most common first.
    struct Count
    {
        std::string name;
        int n;
    };
    std::vector<Count> genres;
    std::map<std::string, size_t> seen; // folded name -> genres index
    std::set<std::string> titles;
    const std::vector<Item> &all = GetCatalog().items;
    auto add = [&](const std::string &name, int n) {
        std::string key = FoldText(name);
        auto it = seen.find(key);
        if (it == seen.end())
        {
            seen[key] = genres.size();
            genres.push_back({name, n});
        }
        else
            genres[it->second].n += n;
    };
    for (int t = 0; t < TAB_COUNT; t++)
    {
        for (int idx : m_views[t].allItems)
            if (titles.insert(all[idx].titleId).second)
            {
                auto base = m_baseByTitle.find(all[idx].titleId);
                for (auto &g : FilterMetaOf(all[idx].titleId, base == m_baseByTitle.end() ? -1 : base->second).genres)
                    add(g, 1);
            }
        for (const Group &g : m_views[t].allGroups)
            if (titles.insert(g.titleId).second)
                for (auto &name : FilterMetaOf(g.titleId, g.baseIndex).genres)
                    add(name, 1);
    }
    for (auto &g : m_filter.genres)
        add(g, 0); // picked before, even if no title has it now
    if (genres.empty())
    {
        Toast(g_config.metadataUrl.empty() ? "No genre data: set metadataUrl or open some details pages" : "No genre data yet", 3500);
        return;
    }
    std::stable_sort(genres.begin(), genres.end(), [](const Count &a, const Count &b) {
        return a.n != b.n ? a.n > b.n : FoldText(a.name) < FoldText(b.name);
    });
    ShowConfirm("Genres", {"Shows the titles with any of the ticked genres."}, nullptr);
    m_confirm.checkButton = "Apply";
    for (auto &g : genres)
    {
        m_confirm.checks.push_back(g.name);
        m_confirm.checkBytes.push_back(0);
        m_confirm.checkNotes.push_back(std::to_string(g.n));
        bool on = false;
        for (auto &have : m_filter.genres)
            on |= FoldText(have) == FoldText(g.name);
        m_confirm.checked.push_back(on);
    }
    std::vector<std::string> names = m_confirm.checks;
    m_confirm.onChecked = [this, names](const std::vector<bool> &picks) {
        m_filter.genres.clear();
        for (size_t i = 0; i < picks.size() && i < names.size(); i++)
            if (picks[i])
                m_filter.genres.push_back(names[i]);
        FiltersChanged();
    };
}

void Ui::ShowModeChoice()
{
    ShowConfirm("Players / modes", {"Shows the titles that have every ticked mode."}, nullptr);
    m_confirm.checkButton = "Apply";
    for (int i = 0; i < MODE_COUNT; i++)
    {
        m_confirm.checks.push_back(T(kModeNames[i]));
        m_confirm.checkBytes.push_back(0);
        m_confirm.checkNotes.push_back("");
        m_confirm.checked.push_back((m_filter.modes & (1u << i)) != 0);
    }
    m_confirm.onChecked = [this](const std::vector<bool> &picks) {
        m_filter.modes = 0;
        for (size_t i = 0; i < picks.size() && i < (size_t)MODE_COUNT; i++)
            if (picks[i])
                m_filter.modes |= 1u << i;
        FiltersChanged();
    };
}

std::vector<SettingRow> Ui::BuildFilterRows()
{
    std::vector<SettingRow> rows;
    Ui *self = this;
    std::string any = T("Any");
    rows.push_back({"Search", m_filter.text.empty() ? any : "\xE2\x80\x9C" + m_filter.text + "\xE2\x80\x9D",
                    "Part of the name or the title ID; every word must match. Accents and capitals don't matter.",
                    [self](int dir) {
                        if (dir > 0)
                            self->OpenKeyboard();
                        else if (!self->m_filter.text.empty())
                        {
                            self->m_filter.text.clear();
                            self->FiltersChanged();
                        }
                    }});
    std::string genres;
    for (auto &g : m_filter.genres)
        genres += (genres.empty() ? "" : ", ") + g;
    rows.push_back({"Genres", genres.empty() ? any : genres, "Shows the titles with any of the ticked genres.", [self](int dir) {
                        if (dir > 0)
                            self->ShowGenreChoice();
                        else if (!self->m_filter.genres.empty())
                        {
                            self->m_filter.genres.clear();
                            self->FiltersChanged();
                        }
                    }});
    rows.push_back({"Minimum rating", m_filter.minRating > 0 ? RatingText(m_filter.minRating) : any,
                    "Users' star rating in the PlayStation Store (average of 5).", [self](int dir) {
                        const int n = sizeof(kRatingSteps) / sizeof(kRatingSteps[0]);
                        int i = 0;
                        while (i < n - 1 && kRatingSteps[i] < self->m_filter.minRating)
                            i++;
                        self->m_filter.minRating = kRatingSteps[(i + n + (dir < 0 ? -1 : 1)) % n];
                        self->FiltersChanged();
                    }});
    rows.push_back({"Age rating", m_filter.maxAge > 0 ? TF("Up to {0}", {std::to_string(m_filter.maxAge)}) : any,
                    "Hides the titles rated for older players. PEGI ages; other systems by the same age (ESRB T = 13, M = 17).",
                    [self](int dir) {
                        const int n = sizeof(kAgeSteps) / sizeof(kAgeSteps[0]);
                        int i = 0;
                        while (i < n - 1 && kAgeSteps[i] < self->m_filter.maxAge)
                            i++;
                        self->m_filter.maxAge = kAgeSteps[(i + n + (dir < 0 ? -1 : 1)) % n];
                        self->FiltersChanged();
                    }});
    std::string modes;
    for (int i = 0; i < MODE_COUNT; i++)
        if (m_filter.modes & (1u << i))
            modes += (modes.empty() ? "" : ", ") + std::string(T(kModeNames[i]));
    rows.push_back({"Players / modes", modes.empty() ? any : modes, "Shows the titles that have every ticked mode.", [self](int dir) {
                        if (dir > 0)
                            self->ShowModeChoice();
                        else if (self->m_filter.modes)
                        {
                            self->m_filter.modes = 0;
                            self->FiltersChanged();
                        }
                    }});
    rows.push_back({"Clear all filters", "", "", [self](int) { self->ClearFilters(); }});
    return rows;
}

void Ui::HandleFilters(Key key)
{
    std::vector<SettingRow> rows = BuildFilterRows();
    int count = (int)rows.size(), scroll = 0;
    switch (key)
    {
    case K_UP: MoveCursor(m_filterCursor, scroll, count, -1, count); break;
    case K_DOWN: MoveCursor(m_filterCursor, scroll, count, 1, count); break;
    case K_CROSS:
    case K_RIGHT:
        if (m_filterCursor < count && rows[m_filterCursor].change)
            rows[m_filterCursor].change(1);
        break;
    case K_LEFT:
        if (m_filterCursor < count && rows[m_filterCursor].change && !rows[m_filterCursor].value.empty())
            rows[m_filterCursor].change(-1);
        break;
    case K_SQUARE:
        ClearFilters();
        break;
    case K_CIRCLE:
    case K_TRIANGLE:
        m_screen = SCR_BROWSE;
        break;
    default:
        break;
    }
}

void Ui::HandleKeyboard(Key key)
{
    auto typed = [this]() {
        m_filter.text = m_kbdText;
        ApplyFilters(); // live: the count under the field follows the typing
    };
    auto done = [this]() {
        m_filter.text = m_kbdText;
        while (!m_filter.text.empty() && m_filter.text.back() == ' ')
            m_filter.text.pop_back();
        FiltersChanged();
        m_screen = SCR_FILTERS;
    };
    switch (key)
    {
    case K_UP: m_kbdRow = (m_kbdRow + 4) % 5; break;
    case K_DOWN: m_kbdRow = (m_kbdRow + 1) % 5; break;
    case K_LEFT:
        if (m_kbdRow == 4)
            m_kbdCol = ((m_kbdCol * 4 / 10 + 3) % 4) * 10 / 4 + 1;
        else
            m_kbdCol = (m_kbdCol + 9) % 10;
        break;
    case K_RIGHT:
        if (m_kbdRow == 4)
            m_kbdCol = ((m_kbdCol * 4 / 10 + 1) % 4) * 10 / 4 + 1;
        else
            m_kbdCol = (m_kbdCol + 1) % 10;
        break;
    case K_CROSS:
        if (m_kbdRow < 4)
        {
            if (Utf8Length(m_kbdText) < (size_t)kSearchMax)
                m_kbdText += kKbdRows[m_kbdRow][m_kbdCol];
            typed();
        }
        else
            switch (m_kbdCol * 4 / 10)
            {
            case 0:
                if (!m_kbdText.empty() && m_kbdText.back() != ' ' && Utf8Length(m_kbdText) < (size_t)kSearchMax)
                    m_kbdText += ' ';
                break;
            case 1: m_kbdText = Utf8DropLast(m_kbdText); typed(); break;
            case 2: m_kbdText.clear(); typed(); break;
            default: done(); break;
            }
        break;
    case K_SQUARE:
        m_kbdText = Utf8DropLast(m_kbdText);
        typed();
        break;
    case K_TRIANGLE:
        if (!m_kbdText.empty() && m_kbdText.back() != ' ' && Utf8Length(m_kbdText) < (size_t)kSearchMax)
            m_kbdText += ' ';
        break;
    case K_R1:
    case K_R2:
        done();
        break;
    case K_CIRCLE:
        m_kbdText = m_kbdBefore;
        m_filter.text = m_kbdBefore;
        ApplyFilters();
        m_screen = SCR_FILTERS;
        break;
    default:
        break;
    }
}

// ----------------------------------------------------------------------------------------
// Drawing helpers

void Ui::DrawIcon(int cx, int cy, IconKind kind, const std::string &text)
{
    const int rad = 17;
    if (kind == ICON_TEXT)
    {
        int w = m_font.Measure(text, 20) + 16;
        if (m_theme == TH_PS5)
        {
            OutlineRoundRect(m_r, cx - w / 2, cy - 15, w, 30, 8, RGBA(200, 204, 214), 2);
            m_font.DrawCentered(m_r, cx, cy - 14, text, 20, C_TEXT);
            return;
        }
        if (m_theme == TH_PS4)
            FillRoundRect(m_r, cx - w / 2, cy - 15, w, 30, 6, RGBA(70, 110, 170, 200));
        else
            FillRect(m_r, cx - w / 2, cy - 15, w, 30, RGBA(60, 64, 78));
        m_font.DrawCentered(m_r, cx, cy - 14, text, 20, C_TEXT);
        return;
    }

    // PlayStation symbols drawn as anti-aliased shapes (the font glyphs and the old pixel drawing
    // had ragged edges): coloured on PS4 and classic (on a dark disc), monochrome on PS5.
    static const Rgba colors[] = {{124, 178, 232, 255}, {255, 102, 102, 255}, {214, 145, 220, 255}, {64, 226, 160, 255}};
    if (kind < ICON_CROSS || kind > ICON_TRIANGLE)
        return;
    if (m_theme == TH_CLASSIC)
    {
        FillCircle(m_r, cx, cy, rad, RGBA(40, 43, 54));
        DrawPadSymbol(m_r, cx, cy, (int)kind, 26, colors[kind]);
        return;
    }
    DrawPadSymbol(m_r, cx, cy + 2, (int)kind, m_theme == TH_PS4 ? 30 : 26, m_theme == TH_PS4 ? colors[kind] : C_TEXT);
}

int Ui::DrawHint(int x, int y, IconKind kind, const std::string &label, int labelSize, int gap)
{
    std::string iconText = label, text = kind == ICON_TEXT ? std::string() : std::string(T(label.c_str()));
    if (labelSize <= 0)
        labelSize = m_theme == TH_PS4 ? 26 : 24;
    if (gap < 0)
        gap = m_theme == TH_PS5 ? 48 : 40;
    Rgba labelColor = m_theme == TH_PS5 ? C_DIM : C_TEXT;
    if (kind == ICON_TEXT)
    {
        // "L1/R1|Tabs" -> icon text "L1/R1", label "Tabs"
        size_t bar = label.find('|');
        iconText = label.substr(0, bar);
        text = bar == std::string::npos ? "" : T(label.substr(bar + 1).c_str());
        int w = m_font.Measure(iconText, 20) + 16;
        DrawIcon(x + w / 2, y + 17, kind, iconText);
        x += w + 10;
    }
    else
    {
        DrawIcon(x + 17, y + 17, kind, "");
        x += m_theme == TH_CLASSIC ? 44 : 40;
    }
    x += m_font.Draw(m_r, x, y + 1, text, labelSize, labelColor);
    return x + gap;
}

// Width DrawHint would take, same arithmetic.
int Ui::MeasureHint(IconKind kind, const std::string &label, int labelSize, int gap)
{
    std::string text;
    int x = 0;
    if (kind == ICON_TEXT)
    {
        size_t bar = label.find('|');
        x += m_font.Measure(label.substr(0, bar), 20) + 16 + 10;
        text = bar == std::string::npos ? "" : T(label.substr(bar + 1).c_str());
    }
    else
    {
        x += m_theme == TH_CLASSIC ? 44 : 40;
        text = T(label.c_str());
    }
    return x + m_font.Measure(text, labelSize) + gap;
}

void Ui::DrawProgressBar(int x, int y, int w, int h, double fraction, Rgba color)
{
    if (fraction < 0)
        fraction = 0;
    if (fraction > 1)
        fraction = 1;
    if (m_theme == TH_PS5)
    {
        FillRoundRect(m_r, x, y, w, h, h / 2, RGBA(255, 255, 255, 40));
        if (fraction > 0)
            FillRoundRect(m_r, x, y, (int)(w * fraction) < h ? h : (int)(w * fraction), h, h / 2, C_TEXT);
        return;
    }
    FillRect(m_r, x, y, w, h, RGBA(45, 50, 64));
    FillRect(m_r, x, y, (int)(w * fraction), h, color);
}

int Ui::DrawBadge(int rightX, int y, const std::string &textIn, Rgba color)
{
    std::string text = T(textIn.c_str());
    int w = m_font.Measure(text, 20) + 18;
    if (m_theme == TH_CLASSIC)
        FillRect(m_r, rightX - w, y, w, 30, color);
    else
        FillRoundRect(m_r, rightX - w, y, w, 30, m_theme == TH_PS5 ? 15 : 6, color);
    m_font.Draw(m_r, rightX - w + 9, y + 1, text, 20, RGBA(12, 14, 20));
    return w;
}

// PEGI 3/7 and ESRB E/E10+ green, PEGI 12/16 and ESRB T orange, PEGI 18 and ESRB M/AO red, the rest grey; white
// text, so the fills are darker than the status badges'. The text is data, not a UI string: no translation.
static std::string AgeBadgeText(const std::string &rating, bool compact)
{
    return compact ? AgeRatingShort(rating) : rating;
}

int Ui::AgeBadgeWidth(const std::string &rating, bool compact)
{
    return m_font.Measure(AgeBadgeText(rating, compact), 20) + 18;
}

int Ui::DrawAgeBadge(int rightX, int y, const std::string &rating, bool compact)
{
    static const Rgba kTone[4] = {{105, 110, 125, 255}, {28, 135, 72, 255}, {190, 95, 10, 255}, {200, 40, 40, 255}};
    std::string text = AgeBadgeText(rating, compact);
    int w = m_font.Measure(text, 20) + 18;
    Rgba color = kTone[AgeRatingTone(rating)];
    if (m_theme == TH_CLASSIC)
        FillRect(m_r, rightX - w, y, w, 30, color);
    else
        FillRoundRect(m_r, rightX - w, y, w, 30, m_theme == TH_PS5 ? 15 : 6, color);
    m_font.Draw(m_r, rightX - w + 9, y + 1, text, 20, RGBA(255, 255, 255));
    return w;
}

// CJK text has no spaces: every ideograph, kana or full-width sign may start a line, except closing
// punctuation (kept with the character before it); opening brackets stay with the one after.
static bool BreakBetweenChars(uint32_t cp)
{
    return (cp >= 0x2E80 && cp <= 0x9FFF) || (cp >= 0xF900 && cp <= 0xFAFF) || (cp >= 0xFF00 && cp <= 0xFFEF);
}

static bool ClosingPunctuation(uint32_t cp)
{
    switch (cp)
    {
    case 0x3001: case 0x3002: case 0x3009: case 0x300B: case 0x300D: case 0x300F: case 0x3011: case 0x30FB: case 0x30FC:
    case 0xFF01: case 0xFF09: case 0xFF0C: case 0xFF0E: case 0xFF1A: case 0xFF1B: case 0xFF1F: case 0xFF3D:
        return true;
    }
    return false;
}

static bool OpeningPunctuation(uint32_t cp)
{
    return cp == 0x3008 || cp == 0x300A || cp == 0x300C || cp == 0x300E || cp == 0x3010 || cp == 0xFF08 || cp == 0xFF3B;
}

// Splits text into lines of at most maxWidth (at spaces, or between CJK characters). With maxLines, the
// last line takes all that is left (the caller's Draw cuts it with an ellipsis).
static std::vector<std::string> WrapText(Font &font, const std::string &text, int size, int maxWidth, int maxLines)
{
    struct Tok
    {
        std::string t;
        bool space; // a blank goes before it
    };
    std::vector<Tok> toks;
    std::string word;
    bool wordSpace = false, pendingSpace = false, openPrev = false;
    auto flush = [&]() {
        if (!word.empty())
            toks.push_back({word, wordSpace});
        word.clear();
    };
    size_t i = 0;
    while (i < text.size())
    {
        size_t start = i;
        uint32_t cp = NextCodepoint(text, i);
        std::string ch = text.substr(start, i - start);
        if (cp == ' ')
        {
            flush();
            pendingSpace = true;
            continue;
        }
        if (BreakBetweenChars(cp))
        {
            flush();
            if (ClosingPunctuation(cp) && !toks.empty() && !pendingSpace)
                toks.back().t += ch;
            else if (openPrev && !toks.empty() && !pendingSpace)
                toks.back().t += ch;
            else
                toks.push_back({ch, pendingSpace});
            openPrev = OpeningPunctuation(cp);
            pendingSpace = false;
            continue;
        }
        if (word.empty())
        {
            wordSpace = pendingSpace;
            // A Latin word glued to a CJK sign before it stays glued (no break inside "V2へ").
        }
        word += ch;
        pendingSpace = false;
        openPrev = false;
    }
    flush();

    std::vector<std::string> out;
    std::string line;
    size_t n = 0;
    while (n < toks.size() && (int)out.size() < maxLines)
    {
        std::string candidate = line.empty() ? toks[n].t : line + (toks[n].space ? " " : "") + toks[n].t;
        if (font.Measure(candidate, size) <= maxWidth || line.empty())
        {
            line = candidate;
            n++;
            continue;
        }
        if ((int)out.size() == maxLines - 1)
        {
            for (; n < toks.size(); n++)
                line += (toks[n].space ? " " : "") + toks[n].t;
        }
        out.push_back(line);
        line.clear();
    }
    if (!line.empty() && (int)out.size() < maxLines)
        out.push_back(line);
    return out;
}

int Ui::DrawWrapped(int x, int y, const std::string &text, int size, Rgba color, int maxWidth, int maxLines)
{
    int lineH = m_font.LineHeight(size);
    std::vector<std::string> lines = WrapText(m_font, text, size, maxWidth, maxLines);
    for (size_t i = 0; i < lines.size(); i++)
        m_font.Draw(m_r, x, y + (int)i * lineH, lines[i], size, color, maxWidth);
    return (int)lines.size() * lineH;
}

// Genre chips in one row (as many as fit); returns the height used.
int Ui::DrawChips(int x, int y, const std::vector<std::string> &chips, int maxW)
{
    const int size = 20, h = 32;
    int cx = x;
    for (auto &chip : chips)
    {
        int w = std::min(m_font.Measure(chip, size) + 28, 320);
        if (cx + w > x + maxW)
            break;
        if (m_theme == TH_CLASSIC)
        {
            FillRect(m_r, cx, y, w, h, RGBA(255, 255, 255, 22));
            OutlineRect(m_r, cx, y, w, h, RGBA(110, 116, 132), 1);
        }
        else
        {
            FillRoundRect(m_r, cx, y, w, h, m_theme == TH_PS5 ? h / 2 : 8, RGBA(255, 255, 255, m_theme == TH_PS5 ? 34 : 28));
            OutlineRoundRect(m_r, cx, y, w, h, m_theme == TH_PS5 ? h / 2 : 8, RGBA(255, 255, 255, 60), 1);
        }
        m_font.Draw(m_r, cx + 14, y + (h - m_font.LineHeight(size)) / 2, chip, size, C_TEXT, w - 28);
        cx += w + 10;
    }
    return h;
}

// Description block: paragraphs wrapped once per text/width/language, Up/Down scroll it (m_descScroll),
// a thin bar on the right shows where it is when it doesn't fit.
void Ui::DrawDescription(const std::string &lead, const std::string &text, bool loading, int x, int y, int w, int h, int size)
{
    int lineH = m_font.LineHeight(size) + 4;
    if (text.empty() && lead.empty())
    {
        if (loading && h >= lineH)
        {
            DrawSpinner(m_r, x + 14, y + lineH / 2, 12, C_DIM);
            m_spinner = true;
            m_font.Draw(m_r, x + 40, y, T("Loading game info..."), size, C_DIM, w - 40);
        }
        m_descMaxScroll = 0;
        return;
    }
    if (h < lineH)
        return;
    char tail[48];
    snprintf(tail, sizeof(tail), "|%d|%d|", w - 24, size);
    std::string key = lead + "\x01" + text + tail + I18nCurrent();
    if (key != m_descKey)
    {
        m_descKey = key;
        m_descLines.clear();
        auto wrap = [&](const std::string &body) {
            size_t start = 0;
            while (start <= body.size())
            {
                size_t nl = body.find('\n', start);
                std::string para = body.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
                if (para.empty())
                    m_descLines.push_back("");
                else
                    for (auto &line : WrapText(m_font, para, size, w - 24, 1000))
                        m_descLines.push_back(line);
                if (nl == std::string::npos)
                    break;
                start = nl + 1;
            }
        };
        if (!text.empty())
            wrap(text);
        if (!lead.empty() && !text.empty())
            m_descLines.push_back("");
        m_descLeadLines = m_descLines.size();
        if (!lead.empty())
            wrap(lead);
    }
    // An empty line is a half-height gap; rows are counted in full lines for scrolling.
    int visible = h / lineH;
    int total = (int)m_descLines.size();
    m_descMaxScroll = std::max(0, total - visible);
    m_descScroll = std::min(m_descScroll, m_descMaxScroll);
    int ly = y;
    for (int i = m_descScroll; i < total; i++)
    {
        int step = m_descLines[i].empty() ? lineH / 2 : lineH;
        if (ly + step > y + h)
            break;
        if (!m_descLines[i].empty())
            m_font.Draw(m_r, x, ly, m_descLines[i], size, (size_t)i >= m_descLeadLines ? C_DIM : RGBA(214, 218, 228), w - 24);
        ly += step;
    }
    if (m_descMaxScroll > 0)
    {
        int barH = std::max(24, h * visible / std::max(1, total));
        int barY = y + (h - barH) * m_descScroll / m_descMaxScroll;
        FillRect(m_r, x + w - 6, y, 4, h, RGBA(255, 255, 255, 30));
        FillRect(m_r, x + w - 6, barY, 4, barH, RGBA(255, 255, 255, 140));
    }
}

// A bigger copy of a store screenshot: its image server takes ?w=<width> (catalog / store URLs come with w=480).
static std::string ShotUrl(const std::string &url, int width)
{
    size_t at = url.find("w=480");
    if (at == std::string::npos || at == 0 || (url[at - 1] != '?' && url[at - 1] != '&'))
        return url;
    return url.substr(0, at) + "w=" + std::to_string(width) + url.substr(at + 5);
}

std::vector<int> Ui::ShotIndices(const GameMeta &meta) const
{
    std::vector<int> out;
    for (size_t i = 0; i < meta.screenshots.size() && out.size() < 4; i++)
        if (!m_shotFailed.count(meta.screenshots[i]))
            out.push_back((int)i);
    return out;
}

bool Ui::DrawShot(const std::string &url, int x, int y, int w, int h, int box)
{
    if (m_shotFailed.count(url))
        return false;
    SDL_Texture *tex = Covers::Get(url, box);
    if (m_shotLog.size() > 400)
        m_shotLog.clear();
    int &state = m_shotLog[std::to_string(box) + "|" + url];
    if (state == 0)
    {
        LogFmt(LOG_INFO, "Screenshot: fetching %s (%d px)", url.c_str(), box);
        state = 1;
    }
    int tw = 0, th = 0;
    if (tex)
        RQueryTexture(tex, nullptr, nullptr, &tw, &th);
    if (tex && tw > 0 && th > 0)
    {
        if (state == 1)
        {
            LogFmt(LOG_INFO, "Screenshot: ready %s (%dx%d)", url.c_str(), tw, th);
            state = 2;
        }
        // Fit (up or down), keeping its shape.
        int dw = w, dh = th * w / tw;
        if (dh > h)
        {
            dh = h;
            dw = tw * h / th;
        }
        SDL_Rect dst = {x + (w - dw) / 2, y + (h - dh) / 2, dw, dh};
        RRenderCopy(m_r, tex, nullptr, &dst);
        return true;
    }
    if (Covers::Failed(url, box))
    {
        // Hidden from now on (the row closes up on the next frame) and not asked again this session.
        LogFmt(LOG_WARN, "Screenshot: failed %s: hidden for this session", url.c_str());
        m_shotFailed.insert(url);
        m_dirty = true;
        return false;
    }
    FillRoundRect(m_r, x, y, w, h, m_theme == TH_CLASSIC ? 0 : 10, RGBA(255, 255, 255, 18));
    DrawSpinner(m_r, x + w / 2, y + h / 2, std::min(18, h / 4), C_DIM);
    m_spinner = true;
    return false;
}

void Ui::DrawShotViewer(const GameMeta &meta)
{
    FillRect(m_r, 0, 0, W, H, RGBA(0, 0, 0, 255));
    std::vector<int> shown = ShotIndices(meta);
    int n = (int)shown.size();
    if (m_shotViewer >= n)
        m_shotViewer = n - 1;
    if (m_shotViewer < 0)
        return;
    int idx = shown[m_shotViewer];
    // The big copy: "screenshots_large" of the catalog, else the store's own w=1280; if it fails, the thumbnail's image.
    const std::string &small = meta.screenshots[idx];
    std::string large = idx < (int)meta.screenshotsLarge.size() && !meta.screenshotsLarge[idx].empty() ? meta.screenshotsLarge[idx]
                                                                                                          : ShotUrl(small, 1280);
    if (large == small || !DrawShot(large, 0, 56, W, H - 170, 1280))
        if (large == small || m_shotFailed.count(large))
            DrawShot(small, 0, 56, W, H - 170, 480);
    char pos[32];
    snprintf(pos, sizeof(pos), "%d / %d", m_shotViewer + 1, n);
    m_font.DrawRight(m_r, W - 70, 14, pos, 26, C_DIM);
    std::vector<std::pair<IconKind, std::string>> hints;
    if (n > 1)
        hints.push_back(std::make_pair(ICON_TEXT, std::string("\xE2\x86\x90/\xE2\x86\x92|") + "Previous / next"));
    hints.push_back(std::make_pair(ICON_CIRCLE, std::string("Close")));
    DrawFooter(hints);
}

int Ui::DrawDescriptionCredit(const GameMeta &meta, int x, int y, int w)
{
    if (meta.description.empty() || (meta.descriptionSource.empty() && meta.descriptionLicense.empty()))
        return 0;
    std::string credit = meta.descriptionLicense.empty() ? TF("Source: {0}", {meta.descriptionSource})
                         : meta.descriptionSource.empty() ? TF("Source: {0}", {meta.descriptionLicense})
                                                          : TF("Source: {0}, {1}", {meta.descriptionSource, meta.descriptionLicense});
    m_font.Draw(m_r, x, y, credit, 20, C_NEUTRAL, w);
    return 30;
}

void Ui::DrawCover(const std::string &url, int x, int y, int box, int requestBox)
{
    bool exact = true;
    int want = requestBox > 0 ? requestBox : box;
    // While the d-pad is moving, big covers aren't queued (each would be a decode + scale on a worker):
    // whatever size is already loaded is stretched in, and the right one is asked for once the
    // selection has rested.
    bool moving = box > 200 && NowMs() - m_selChangeMs < kSelectionRestMs;
    if (moving)
        m_restPending = true;
    SDL_Texture *tex = Covers::GetOrOther(url, want, &exact, !moving);
    if (tex && want != box)
        exact = false; // drawn at another size than it was loaded
    if (tex)
    {
        int w = 0, h = 0;
        RQueryTexture(tex, nullptr, nullptr, &w, &h);
        if (!exact && w > 0 && h > 0)
        {
            // Another size of this cover, stretched to fit until the right one is ready.
            int sw = w >= h ? box : box * w / h, sh = w >= h ? box * h / w : box;
            w = sw;
            h = sh;
        }
        SDL_Rect dst = {x + (box - w) / 2, y + (box - h) / 2, w, h};
        RRenderCopy(m_r, tex, nullptr, &dst);
        return;
    }
    if (m_theme == TH_CLASSIC)
    {
        FillRect(m_r, x, y, box, box, RGBA(38, 42, 56));
        OutlineRect(m_r, x, y, box, box, RGBA(70, 76, 94), 2);
    }
    else
        FillRoundRect(m_r, x, y, box, box, box > 200 ? 18 : 10, m_theme == TH_PS4 ? RGBA(30, 60, 120, 160) : RGBA(255, 255, 255, 24));
    int size = box > 200 ? 36 : 18;
    if (Covers::Failed(url, want)) // the size that was actually asked for
        m_font.DrawCentered(m_r, x + box / 2, y + box / 2 - size * 2 / 3, T("No cover"), size, C_NEUTRAL);
    else
    {
        DrawSpinner(m_r, x + box / 2, y + box / 2, box > 200 ? box / 4 : box / 2, C_DIM);
        m_spinner = true;
    }
}

// ---- theme helpers ----

void Ui::DrawPanel(int x, int y, int w, int h)
{
    switch (m_theme)
    {
    case TH_CLASSIC:
        FillRect(m_r, x, y, w, h, RGBA(8, 10, 18, 170));
        break;
    case TH_PS4:
        FillRect(m_r, x, y, w, h, RGBA(4, 14, 40, 150));
        FillRect(m_r, x, y, w, 2, RGBA(140, 190, 255, 90));
        break;
    case TH_PS5:
        FillRoundRect(m_r, x, y, w, h, 24, RGBA(255, 255, 255, 14));
        break;
    }
}

void Ui::DrawFocus(int x, int y, int w, int h)
{
    if (m_theme == TH_PS4)
    {
        // Glowing frame, slightly larger than the row ("scaled" focus).
        const int s = 6;
        FillRect(m_r, x - s, y - s, w + 2 * s, h + 2 * s, RGBA(30, 110, 255, 80));
        OutlineRect(m_r, x - s - 3, y - s - 3, w + 2 * s + 6, h + 2 * s + 6, RGBA(80, 160, 255, 90), 3);
        OutlineRect(m_r, x - s, y - s, w + 2 * s, h + 2 * s, RGBA(190, 225, 255), 3);
    }
    else if (m_theme == TH_PS5)
    {
        const int s = 4;
        FillRoundRect(m_r, x - s, y - s, w + 2 * s, h + 2 * s, 18, RGBA(255, 255, 255, 34));
        OutlineRoundRect(m_r, x - s, y - s, w + 2 * s, h + 2 * s, 18, C_TEXT, 3);
    }
    else
    {
        FillRect(m_r, x, y, w, h, RGBA(0, 120, 230, 70));
        OutlineRect(m_r, x, y, w, h, C_ACCENT, 3);
    }
}

// Selection frame position: eased towards the cursor row on PS4/PS5, fixed on Classic.
// Focus frame position: a time-based ease (80 ms) from where it was to the new row, so it lands
// on time whatever the frame rate (at ~15-30 fps a per-frame ease took several frames to arrive).
int Ui::FocusY(int targetY, int context)
{
    int64_t now = NowMs();
    if (m_theme == TH_CLASSIC || m_focusY < 0 || context != m_focusContext)
    {
        m_focusContext = context;
        m_focusY = (float)targetY;
        m_focusTo = targetY;
        m_focusStartMs = 0;
        return targetY;
    }
    if (targetY != m_focusTo)
    {
        bool repeating = m_heldKey != K_NONE && now - m_heldSince > 380;
        m_focusFrom = m_focusY;
        m_focusTo = targetY;
        m_focusStartMs = repeating ? 0 : now; // held d-pad: jump straight to the row
    }
    const int64_t kEaseMs = 80;
    if (m_focusStartMs && now - m_focusStartMs < kEaseMs)
    {
        float t = (float)(now - m_focusStartMs) / kEaseMs;
        float e = 1.0f - (1.0f - t) * (1.0f - t); // ease out
        m_focusY = m_focusFrom + (m_focusTo - m_focusFrom) * e;
        m_animating = true;
    }
    else
        m_focusY = (float)m_focusTo;
    return (int)(m_focusY + 0.5f);
}

void Ui::DrawRowFrame(int x, int y, int w, int h, bool selected)
{
    if (m_theme == TH_CLASSIC)
    {
        if (selected)
            DrawFocus(x, y + 2, w, h - 4);
        else
            FillRect(m_r, x + 12, y + h - 1, w - 24, 1, RGBA(255, 255, 255, 22));
        return;
    }
    if (selected || m_rowsBaked)
        return; // the eased focus frame is drawn separately / the frames are in the static layer
    if (m_theme == TH_PS4)
        FillRect(m_r, x, y + 3, w, h - 6, RGBA(10, 30, 80, 110));
    else
        FillRoundRect(m_r, x, y + m_lay.rowGap / 2, w, h - m_lay.rowGap, 16, RGBA(255, 255, 255, 16));
}

void Ui::DrawScrollbar(int count, int scroll, int visible, int listX, int listY, int listW, int listH)
{
    if (count <= visible)
        return;
    int trackX = listX + listW - 10, trackY = listY + 12, trackH = listH - 24;
    if (m_theme == TH_PS5)
        trackX = listX + listW + 14;
    FillRect(m_r, trackX, trackY, 4, trackH, RGBA(255, 255, 255, 30));
    int thumbH = trackH * visible / count;
    if (thumbH < 30)
        thumbH = 30;
    int thumbY = trackY + (int)((int64_t)(trackH - thumbH) * scroll / (count - visible));
    FillRect(m_r, trackX, thumbY, 4, thumbH, m_theme == TH_PS5 ? C_TEXT : C_ACCENT);
}

void Ui::DrawTabIcon(int tab, int x, int cy, Rgba c)
{
    switch (tab)
    {
    case TAB_GAMES: // controller-ish: rounded body with two dots
        FillRoundRect(m_r, x, cy - 8, 28, 16, 8, c);
        FillRect(m_r, x + 6, cy - 2, 4, 4, RGBA(8, 20, 50));
        FillRect(m_r, x + 18, cy - 2, 4, 4, RGBA(8, 20, 50));
        break;
    case TAB_UPDATES: // up arrow
        for (int i = 0; i < 9; i++)
            FillRect(m_r, x + 14 - i, cy - 11 + i, 1 + 2 * i, 1, c);
        FillRect(m_r, x + 10, cy - 2, 8, 13, c);
        break;
    case TAB_DLCS: // plus
        FillRect(m_r, x + 4, cy - 2, 20, 5, c);
        FillRect(m_r, x + 12, cy - 10, 5, 20, c);
        break;
    default: // list
        for (int i = 0; i < 3; i++)
            FillRect(m_r, x + 2, cy - 9 + i * 8, 24, 4, c);
        break;
    }
}

void Ui::DrawTabs()
{
    if (m_theme == TH_CLASSIC)
    {
        int tx = 70;
        DrawIcon(tx + 22, 120, ICON_TEXT, "L1");
        tx += 62;
        for (int t = 0; t < TAB_COUNT; t++)
        {
            int w = m_font.Measure(T(kTabNames[t]), 30);
            bool active = t == m_tab;
            m_font.Draw(m_r, tx, 98, T(kTabNames[t]), 30, active ? C_TEXT : C_DIM);
            if (active)
                FillRect(m_r, tx, 140, w, 4, C_ACCENT);
            tx += w + 48;
        }
        DrawIcon(tx + 4, 120, ICON_TEXT, "R1");
        return;
    }

    if (m_theme == TH_PS4)
    {
        int tx = 70;
        DrawIcon(tx + 22, 118, ICON_TEXT, "L1");
        tx += 64;
        for (int t = 0; t < TAB_COUNT; t++)
        {
            bool active = t == m_tab;
            int w = 36 + m_font.Measure(T(kTabNames[t]), 32);
            if (active)
            {
                FillRoundRect(m_r, tx - 14, 92, w + 28, 52, 10, RGBA(40, 120, 255, 110));
                OutlineRoundRect(m_r, tx - 14, 92, w + 28, 52, 10, RGBA(170, 210, 255, 200), 2);
            }
            DrawTabIcon(t, tx, 118, active ? C_TEXT : C_DIM);
            m_font.Draw(m_r, tx + 36, 96, T(kTabNames[t]), 32, active ? C_TEXT : C_DIM);
            tx += w + 52;
        }
        DrawIcon(tx + 4, 118, ICON_TEXT, "R1");
        return;
    }

    // PS5: centred pills in the top bar.
    int total = 0;
    for (int t = 0; t < TAB_COUNT; t++)
        total += m_font.Measure(T(kTabNames[t]), 26) + 48;
    int tx = (W - total) / 2;
    DrawIcon(tx - 40, 52, ICON_TEXT, "L1");
    for (int t = 0; t < TAB_COUNT; t++)
    {
        int w = m_font.Measure(T(kTabNames[t]), 26) + 48;
        bool active = t == m_tab;
        if (active)
            FillRoundRect(m_r, tx, 32, w, 42, 21, C_TEXT);
        m_font.DrawCentered(m_r, tx + w / 2, 36, T(kTabNames[t]), 26, active ? RGBA(16, 18, 24) : C_DIM);
        tx += w;
    }
    DrawIcon(tx + 40, 52, ICON_TEXT, "R1");
}

void Ui::DrawItemRow(int itemIndex, int x, int y, int w, int h, bool selected, const UpdateEval *eval)
{
    const Item &it = GetCatalog().items[itemIndex];
    UI_TRACE("row: frame");
    DrawRowFrame(x, y, w, h, selected);
    UI_TRACE("row: cover");
    int box = m_lay.thumb + (selected && m_theme != TH_CLASSIC ? 10 : 0);
    // The enlarged selected thumbnail reuses the normal one (no extra scale per selection).
    DrawCover(it.coverUrl, x + 14 - (box - m_lay.thumb) / 2, y + (h - box) / 2, box, m_lay.thumb);

    int textX = x + 14 + m_lay.thumb + 22;
    int rightX = x + w - 26;
    int textW = rightX - textX - 300;
    int nameSize = m_theme == TH_PS4 ? (selected ? 34 : 32) : 30;
    int top = y + (h - 82) / 2;

    // In a game's view the game name is already in the header: show what the package is.
    std::string name = DisplayName(it);
    if (m_screen == SCR_GAME && it.kind == KIND_UPDATES)
        name = TF("Update v{0}", {VersionKey(it.version) >= 0 ? FormatVersionKey(VersionKey(it.version)) : it.version}) +
               (eval && eval->backport ? std::string("  ") + T("(backport)") : std::string());
    UI_TRACE("row: name");
    m_font.Draw(m_r, textX, top + 2, name, nameSize, C_TEXT, textW);
    UI_TRACE("row: meta");

    std::string meta = it.titleId;
    if (!it.region.empty())
        meta += "  \xE2\x80\xA2  " + it.region;
    if (!it.version.empty())
        meta += "  \xE2\x80\xA2  v" + it.version;
    if (m_tab == TAB_ALL || m_screen == SCR_GAME)
        meta += "  \xE2\x80\xA2  " + std::string(T(KindLabel(it.kind)));
    if (eval)
        meta += "  \xE2\x80\xA2  " + ReasonText(*eval);
    else if (!it.minFw.empty() && ParseFwNumber(it.minFw) > 0)
        meta += "  \xE2\x80\xA2  " + std::string(T("FW")) + " " + it.minFw + "+";
    m_font.Draw(m_r, textX, top + 46, meta, 22, C_DIM, textW + 60);

    UI_TRACE("row: size");
    std::string sizeText = it.size ? FormatBytes(it.size) : "";
    m_font.DrawRight(m_r, rightX, top + 2, sizeText, 26, C_TEXT);
    if (m_screen != SCR_GAME) // inside a game's view every row has the same rating
    {
        // Age rating badge left of the size, only where the 300 px kept free for it (name width) allow.
        std::string age = MetaAgeRating(it);
        if (!age.empty())
        {
            int sizeW = sizeText.empty() ? 0 : m_font.Measure(sizeText, 26) + 14;
            int bw = AgeBadgeWidth(age, true);
            if (sizeW + bw <= 290)
                DrawAgeBadge(rightX - sizeW, top + 3, age, true);
        }
    }
    UI_TRACE("row: badges");

    int badgeRight = rightX;
    if (eval)
    {
        Rgba c = eval->verdict == UPD_NEEDED ? C_GOOD : eval->verdict == UPD_RECOMMENDED ? C_ACCENT
                 : eval->verdict == UPD_NOT_FOR_FW ? C_BAD : eval->verdict == UPD_INSTALLED ? C_GOOD : C_NEUTRAL;
        badgeRight -= DrawBadge(badgeRight, top + 44, T(VerdictLabel(eval->verdict)), c) + 8;
    }
    UI_TRACE("row: queued?");
    const TaskStatus &st = m_frameStatus;
    if (st.active && st.url == it.url && (st.phase == PHASE_DOWNLOADING || st.phase == PHASE_INSTALLING))
    {
        bool dl = st.phase == PHASE_DOWNLOADING;
        double frac = dl ? (st.total > 0 ? (double)st.downloaded / st.total : 0.0) : (st.installPercent >= 0 ? st.installPercent / 100.0 : 0.0);
        std::string label = TF(dl ? "Downloading {0}%" : "Installing {0}%", {std::to_string((int)(frac * 100))});
        int bw = DrawBadge(badgeRight, top + 44, label, dl ? C_ACCENT : C_GOOD);
        DrawProgressBar(badgeRight - bw, top + 80, bw, 6, frac, dl ? C_ACCENT : C_GOOD);
        badgeRight -= bw + 8;
    }
    else if (TasksIsQueued(it.url))
        badgeRight -= DrawBadge(badgeRight, top + 44, "In queue", C_WARN) + 8;
    else if (TaskPackageDownloaded(it))
        badgeRight -= DrawBadge(badgeRight, top + 44, "Downloaded", C_ACCENT) + 8;
    UI_TRACE("row: installed?");
    if (!eval && ItemInstalled(it))
    {
        badgeRight -= DrawBadge(badgeRight, top + 44, "Installed", C_GOOD) + 8;
        if (IsBaseKind(it.kind) && m_updateTitles.count(it.titleId))
            badgeRight -= DrawBadge(badgeRight, top + 44, "Update available", C_ACCENT) + 8;
    }
    UI_TRACE("row: done");
}

void Ui::DrawGroupRow(const Group &g, int kind, int x, int y, int w, int h, bool selected)
{
    DrawRowFrame(x, y, w, h, selected);
    int box = m_lay.thumb + (selected && m_theme != TH_CLASSIC ? 10 : 0);
    DrawCover(g.cover, x + 14 - (box - m_lay.thumb) / 2, y + (h - box) / 2, box, m_lay.thumb);

    int textX = x + 14 + m_lay.thumb + 22;
    int rightX = x + w - 26;
    int textW = rightX - textX - 320;
    int nameSize = m_theme == TH_PS4 ? (selected ? 34 : 32) : 30;
    int top = y + (h - 82) / 2;
    m_font.Draw(m_r, textX, top + 2, g.name, nameSize, C_TEXT, textW);

    std::string meta = g.titleId + "  \xE2\x80\xA2  " +
                       (kind == KIND_UPDATES ? TN((long long)g.items.size(), "{0} update", "{0} updates")
                                             : TN((long long)g.items.size(), "{0} DLC", "{0} DLCs"));
    bool installed = AppInstalledCached(g.titleId);
    meta += installed ? std::string("  \xE2\x80\xA2  ") + T("Game installed")
                      : (g.baseIndex >= 0 ? std::string() : std::string("  \xE2\x80\xA2  ") + T("Game not in list"));
    m_font.Draw(m_r, textX, top + 46, meta, 22, C_DIM, textW + 80);
    m_font.DrawRight(m_r, rightX, top + 2, FormatBytes(g.size), 26, C_TEXT);

    if (kind == KIND_UPDATES)
    {
        if (g.installable > 0)
            DrawBadge(rightX, top + 44, TN(g.installable, "{0} needed", "{0} needed"), C_GOOD);
        else if (g.blocked == (int)g.items.size())
            DrawBadge(rightX, top + 44, "Not for your FW", C_BAD);
        else
            DrawBadge(rightX, top + 44, "Up to date", C_NEUTRAL);
    }
    else if (installed)
        DrawBadge(rightX, top + 44, "Game installed", C_GOOD);
}

// PS4 theme: big game card on the left with the focused entry.
void Ui::DrawCard(const std::string &cover, const std::string &title, const std::vector<std::pair<std::string, std::string>> &lines,
                  const std::vector<std::pair<std::string, Rgba>> &badges)
{
    int x = m_lay.cardX, y = m_lay.cardY, w = m_lay.cardW, h = m_lay.cardH;
    if (!m_cardBaked)
        DrawPanel(x, y, w, h);
    const int box = BIG_COVER;
    DrawCover(cover, x + (w - box) / 2, y + 26, box);
    int ty = y + 26 + box + 18;
    ty += DrawWrapped(x + 30, ty, title, 34, C_TEXT, w - 60, 2) + 8;
    for (size_t i = 0; i < lines.size() && i < 4; i++)
    {
        m_font.Draw(m_r, x + 30, ty, T(lines[i].first.c_str()), 22, C_DIM);
        m_font.Draw(m_r, x + 170, ty, lines[i].second.empty() ? "-" : lines[i].second, 24, C_TEXT, w - 200);
        ty += 34;
    }
    int bx = x + w - 30;
    for (auto &b : badges)
        bx -= DrawBadge(bx, y + h - 46, b.first, b.second) + 8;
}

void Ui::DrawHeader(const std::string &subtitleIn)
{
    std::string subtitle = T(subtitleIn.c_str());
    UI_TRACE("header: fw");
    char fw[48];
    snprintf(fw, sizeof(fw), "%s %.2f", T("FW"), GetFWNumber());
    UI_TRACE("header: portal status");
    std::string portal = PortalStatus();
    UI_TRACE("header: text");

    if (m_theme == TH_PS5)
    {
        int x = m_font.Draw(m_r, 80, 36, "FPKGi", 30, C_TEXT);
        m_font.Draw(m_r, 80 + x + 8, 36, "V2", 30, C_DIM);
        m_font.DrawRight(m_r, W - 80, 30, fw, 22, C_DIM);
        if (!subtitle.empty())
            m_font.DrawRight(m_r, W - 80, 60, subtitle, 20, C_NEUTRAL);
        if (!portal.empty())
            m_font.Draw(m_r, 80, 80, portal, 20, C_WARN);
        return;
    }

    int titleSize = m_theme == TH_PS4 ? 50 : 48;
    int x = m_font.Draw(m_r, 70, 22, "FPKGi V2", titleSize, C_TEXT);
    m_font.Draw(m_r, 70 + x + 14, 42, "v" APP_VERSION, 24, C_DIM);
    m_font.DrawRight(m_r, W - 70, 30, fw, 26, C_DIM);
    if (!subtitle.empty())
        m_font.DrawRight(m_r, W - 70, 66, subtitle, 24, C_DIM);
    if (!portal.empty())
        m_font.DrawRight(m_r, W - 70, 104, portal, 24, C_WARN);
}

void Ui::DrawFooter(const std::vector<std::pair<IconKind, std::string>> &hintsIn)
{
    std::vector<std::pair<IconKind, std::string>> hints = hintsIn;
    int x0 = m_theme == TH_PS5 ? 80 : 70;
    // The download status sits at the right (x 1290..1850); long translations must not run into it:
    // tighten the gaps first, then the text size.
    const TaskStatus &st = m_frameStatus;
    int limit = (st.active || st.queued > 0) ? W - 70 - 560 - 30 : W - 70;
    int baseSize = m_theme == TH_PS4 ? 26 : 24, baseGap = m_theme == TH_PS5 ? 48 : 40;
    const int sizes[] = {baseSize, baseSize, baseSize - 2, baseSize - 4};
    const int gaps[] = {baseGap, 24, 20, 16};
    int pick = -1;
    while (pick < 0)
    {
        for (int i = 0; i < 4 && pick < 0; i++)
        {
            int total = x0;
            for (auto &h : hints)
                total += MeasureHint(h.first, h.second, sizes[i], gaps[i]);
            if (total - gaps[i] <= limit)
                pick = i;
        }
        if (pick >= 0)
            break;
        // Still too long at the smallest size (long translations, downloads shown): drop the last
        // OPTIONS / TOUCHPAD style hint, the screen's own buttons stay.
        auto last = hints.end();
        for (auto it = hints.begin(); it != hints.end(); ++it)
            if (it->first == ICON_TEXT)
                last = it;
        if (last == hints.end())
        {
            pick = 3;
            break;
        }
        hints.erase(last);
    }
    int x = x0;
    for (auto &h : hints)
        x = DrawHint(x, 1004, h.first, h.second, sizes[pick], gaps[pick]);
}

// One line for people, shared by the mini status and the downloads screen:
// "Downloading 45%  ·  85.2 MB/s  ·  2 min left", "Installing 30%", "Waiting to start".
// "N min left" that doesn't flicker: a shown ETA only grows after 3 s or when the speed dropped
// by more than 30%, and the minute shown only changes once the ETA is 10 s past the rounding
// boundary ("less than a minute" <-> "1 min" at 60 s).
static std::string StableTimeLeft(int64_t eta, int64_t speed)
{
    static int64_t shown = -1, shownAtMs = 0, speedAtChange = 0;
    static int64_t minutes = -1; // shown bucket: 0 = less than a minute
    int64_t now = NowMs();
    if (eta < 0)
    {
        shown = minutes = -1;
        return "";
    }
    if (shown < 0 || eta < shown || now - shownAtMs >= 3000 || (speedAtChange > 0 && speed < speedAtChange * 7 / 10))
    {
        if (shown < 0 || eta != shown)
        {
            shown = eta;
            shownAtMs = now;
            speedAtChange = speed;
        }
    }
    int64_t want = shown < 60 ? 0 : (shown + 30) / 60;
    if (minutes < 0)
        minutes = want;
    else if (want > minutes)
    {
        int64_t up = minutes == 0 ? 60 : minutes * 60 + 30;
        if (shown >= up + 10)
            minutes = want;
    }
    else if (want < minutes)
    {
        int64_t down = minutes == 1 ? 60 : minutes * 60 - 30;
        if (shown <= down - 10)
            minutes = want;
    }
    if (minutes == 0)
        return T("less than a minute left");
    if (minutes < 60)
        return TF("{0} min left", {std::to_string(minutes)});
    return TF("{0} h {1} min left", {std::to_string(minutes / 60), std::to_string(minutes % 60)});
}

static std::string FriendlyProgress(const TaskStatus &st, double *fraction)
{
    const char *dot = "  \xE2\x80\xA2  ";
    double frac = 0;
    std::string text;
    if (st.phase == PHASE_DOWNLOADING && st.total > 0)
    {
        frac = (double)st.downloaded / st.total;
        if (frac > 1)
            frac = 1;
        text = TF("Downloading {0}%", {std::to_string((int)(frac * 100))});
        if (st.speedBps > 0)
        {
            text += dot + FormatSpeedBytes((double)st.speedBps);
            std::string left = StableTimeLeft((st.total - st.downloaded) / st.speedBps, st.speedBps);
            if (!left.empty())
                text += dot + left;
        }
    }
    else if (st.phase == PHASE_DOWNLOADING)
        text = T("Starting download...");
    else if (st.phase == PHASE_INSTALLING)
    {
        frac = st.installPercent >= 0 ? st.installPercent / 100.0 : 0;
        text = st.installPercent >= 0 ? TF("Installing {0}%", {std::to_string(st.installPercent)}) : std::string(T("Installing..."));
    }
    else
        text = st.message.empty() ? std::string(T("Waiting to start")) : st.message;
    if (fraction)
        *fraction = frac;
    return text;
}

void Ui::DrawMiniStatus()
{
    const TaskStatus &st = m_frameStatus;
    if (!st.active && st.queued == 0)
        return;
    double frac = 0;
    std::string text = FriendlyProgress(st, &frac);
    if (st.queued > 0)
        text += "  " + TN(st.queued, "+{0} in queue", "+{0} in queue");
    int w = 560, x = W - 70 - w, y = 992;
    m_font.Draw(m_r, x, y, st.name, 22, C_TEXT, w - 10);
    DrawProgressBar(x, y + 34, w, 10, frac, st.phase == PHASE_INSTALLING ? C_GOOD : C_ACCENT);
    m_font.DrawRight(m_r, x + w, y + 46, text, 20, C_DIM);
}

void Ui::DrawLoading()
{
    UI_TRACE("loading: header");
    DrawHeader("");

    UI_TRACE("loading: status");
    std::string status = CatalogStatus();
    UI_TRACE("loading: text");
    DrawSpinner(m_r, W / 2, 400, 72, C_TEXT);
    m_spinner = true;
    m_font.DrawCentered(m_r, W / 2, 470, T("Loading content"), 44, C_TEXT);
    m_font.DrawCentered(m_r, W / 2, 540, status, 28, C_DIM);
    m_font.DrawCentered(m_r, W / 2, 600, TF("Lists: {0}", {"/user/data/FPKGi/ContentJSONs/"}), 24, C_NEUTRAL);
    UI_TRACE("loading: done");
}

void Ui::DrawBrowse()
{
    const Catalog &cat = GetCatalog();
    TabView &v = m_views[m_tab];
    bool grouped = m_tab == TAB_UPDATES || m_tab == TAB_DLCS;
    int count = grouped ? (int)v.groups.size() : (int)v.items.size();
    const Layout &L = m_lay;

    DrawHeader((grouped ? TN(count, "{0} game", "{0} games") : TN(count, "{0} item", "{0} items")) +
               (g_config.hideInstalled ? std::string("  ") + T("(installed hidden)") : std::string()));
    UI_TRACE("browse: tabs");
    DrawTabs();
    DrawFilterLine();
    UI_TRACE("browse: rows");

    if (count == 0)
    {
        // Centred on the list area, not the screen: the PS4 theme keeps its card panel on the left.
        bool anyContent = !cat.items.empty();
        bool filtered = anyContent && m_filter.Active();
        int cx = L.listX + L.listW / 2, maxW = L.listW - 40;
        m_font.DrawCentered(m_r, cx, 480,
                            m_font.Ellipsize(T(filtered ? "Nothing matches the search and filters"
                                               : anyContent ? "Nothing to show here" : "No content lists found"), 36, maxW),
                            36, C_TEXT);
        m_font.DrawCentered(m_r, cx, 540,
                            m_font.Ellipsize(T(filtered ? "Circle clears them; Triangle changes them."
                                               : anyContent ? "Check the region filter and Hide Installed in Settings."
                                                            : "Put FPKGi JSON files in /user/data/FPKGi/ContentJSONs/ or set CONTENT_URLS."),
                                             26, maxW),
                            26, C_DIM);
    }
    else
    {
        if (L.card)
        {
            // Card with the focused entry.
            if (grouped)
            {
                const Group &g = v.groups[v.cursor];
                std::vector<std::pair<std::string, std::string>> lines;
                lines.push_back(std::make_pair(std::string("Title ID"), g.titleId));
                lines.push_back(std::make_pair(std::string(m_tab == TAB_UPDATES ? "Updates" : "DLCs"), std::to_string(g.items.size())));
                lines.push_back(std::make_pair(std::string("Total size"), FormatBytes(g.size)));
                std::string iv = InstalledVersionCached(g.titleId);
                lines.push_back(std::make_pair(std::string("Console"), AppInstalledCached(g.titleId) ? (iv.empty() ? std::string(T("Installed")) : TF("Installed v{0}", {iv})) : std::string(T("Not installed"))));
                std::vector<std::pair<std::string, Rgba>> badges;
                if (m_tab == TAB_UPDATES && g.installable > 0)
                    badges.push_back(std::make_pair(TN(g.installable, "{0} needed", "{0} needed"), C_GOOD));
                DrawCard(g.cover, g.name, lines, badges);
            }
            else
            {
                const Item &it = cat.items[v.items[v.cursor]];
                std::vector<std::pair<std::string, std::string>> lines;
                lines.push_back(std::make_pair(std::string("Title ID"), it.titleId + (it.region.empty() ? "" : "  \xE2\x80\xA2  " + it.region)));
                lines.push_back(std::make_pair(std::string("Version"), it.version));
                lines.push_back(std::make_pair(std::string("Size"), it.size ? FormatBytes(it.size) : ""));
                lines.push_back(std::make_pair(std::string("Min FW"), it.minFw));
                std::vector<std::pair<std::string, Rgba>> badges;
                if (ItemInstalled(it))
                    badges.push_back(std::make_pair(std::string("Installed"), C_GOOD));
                DrawCard(it.coverUrl, DisplayName(it), lines, badges);
            }
        }

        int rowW = L.listW - 30;
        UI_TRACE("browse: focus");
        int fy = FocusY(L.listY + 11 + (v.cursor - v.scroll) * L.rowH, 100 + m_tab);
        if (m_theme != TH_CLASSIC)
            DrawFocus(L.listX + 10, fy + L.rowGap / 2, rowW, L.rowH - L.rowGap);

        // No SDL_RenderSetClipRect here: on the console the main thread was seen stopping right
        // after this point, and the rows already stay inside the list.
        UI_TRACE("browse: row loop");
        for (int row = 0; row < L.rows && v.scroll + row < count; row++)
        {
            int idx = v.scroll + row;
            int y = L.listY + 11 + row * L.rowH;
            if (grouped)
                DrawGroupRow(v.groups[idx], m_tab == TAB_UPDATES ? KIND_UPDATES : KIND_DLC, L.listX + 10, y, rowW, L.rowH, idx == v.cursor);
            else
                DrawItemRow(v.items[idx], L.listX + 10, y, rowW, L.rowH, idx == v.cursor, nullptr);
        }
        UI_TRACE("browse: scrollbar");
        DrawScrollbar(count, v.scroll, L.rows, L.listX, L.listY, L.listW, L.listH);
    }

    std::vector<std::pair<IconKind, std::string>> hints;
    hints.push_back(std::make_pair(ICON_CROSS, grouped ? std::string("Open") : std::string("Install")));
    hints.push_back(std::make_pair(ICON_SQUARE, std::string("Details")));
    hints.push_back(std::make_pair(ICON_TRIANGLE, std::string("Search & filters")));
    hints.push_back(std::make_pair(ICON_TEXT, std::string("OPTIONS|Settings")));
    // (L1/R1 for the tabs is shown on the tab bar itself.)
    hints.push_back(std::make_pair(ICON_TEXT, std::string("TOUCHPAD|Downloads")));
    hints.push_back(std::make_pair(ICON_CIRCLE, std::string(m_filter.Active() ? "Clear filters" : "Exit")));
    UI_TRACE("browse: footer");
    DrawFooter(hints);
}

void Ui::DrawGame()
{
    const std::vector<Item> &all = GetCatalog().items;
    bool updates = m_gameKind == KIND_UPDATES;
    const Layout &L = m_lay;
    DrawHeader(TF(updates ? "Updates of {0}" : "DLCs of {0}", {m_game.titleId}));

    std::string iv = InstalledVersionCached(m_game.titleId);
    std::string consoleState = iv.empty() ? std::string(T(AppInstalledCached(m_game.titleId) ? "Installed" : "Not installed"))
                                          : TF("Installed v{0}", {iv});
    int count = (int)m_gameOrder.size();
    int visible = GameRows();
    int listY = L.listY;

    if (L.card)
    {
        std::vector<std::pair<std::string, std::string>> lines;
        lines.push_back(std::make_pair(std::string("Title ID"), m_game.titleId));
        lines.push_back(std::make_pair(std::string(updates ? "Updates" : "DLCs"), std::to_string(m_game.items.size()) + "  (" + FormatBytes(m_game.size) + ")"));
        lines.push_back(std::make_pair(std::string("Console"), consoleState));
        if (count > 0 && updates && m_gameCursor >= 0)
        {
            const UpdateEval &e = m_game.evals[m_gameOrder[m_gameCursor]];
            lines.push_back(std::make_pair(std::string(VerdictLabel(e.verdict)), ReasonText(e)));
        }
        std::vector<std::pair<std::string, Rgba>> badges;
        if (updates && m_game.installable > 0)
            badges.push_back(std::make_pair(TN(m_game.installable, "{0} needed", "{0} needed"), C_GOOD));
        DrawCard(m_game.cover, m_game.name, lines, badges);
    }
    else
    {
        // Game header strip in the first row slot.
        int hx = L.listX + 24, hy = L.listY + 12;
        DrawCover(m_game.cover, hx, hy, L.thumb);
        m_font.Draw(m_r, hx + L.thumb + 22, hy + 2, m_game.name, 34, C_TEXT, 1100);
        std::string info = m_game.titleId + "  \xE2\x80\xA2  " +
                           (updates ? TN((long long)m_game.items.size(), "{0} update", "{0} updates")
                                    : TN((long long)m_game.items.size(), "{0} DLC", "{0} DLCs")) +
                           "  \xE2\x80\xA2  " + FormatBytes(m_game.size);
        if (updates)
            info += "  \xE2\x80\xA2  " + consoleState;
        m_font.Draw(m_r, hx + L.thumb + 22, hy + 48, info, 22, C_DIM, 1300);
        listY = L.listY + L.rowH + 8;
    }

    int rowW = L.listW - 30;
    if (!m_everything.empty())
    {
        // Main action: one big button above the list.
        bool focused = m_gameCursor < 0;
        int bx = L.listX + 10, by = listY + L.rowGap / 2 + 4, bh = L.rowH - L.rowGap - 8;
        Rgba fill = focused ? RGBA(0, 112, 220, 235) : RGBA(0, 80, 160, 150);
        if (m_theme == TH_CLASSIC)
            FillRect(m_r, bx, by, rowW, bh, fill);
        else
            FillRoundRect(m_r, bx, by, rowW, bh, m_theme == TH_PS5 ? bh / 2 : 12, fill);
        if (focused)
            OutlineRect(m_r, bx, by, rowW, bh, RGBA(255, 255, 255, 220), 3);
        DrawIcon(bx + 44, by + bh / 2, ICON_CROSS, "");
        int n = (int)m_everything.size();
        m_font.Draw(m_r, bx + 80, by + bh / 2 - 34, T("Install everything needed"), 32, C_TEXT, rowW - 120);
        m_font.Draw(m_r, bx + 80, by + bh / 2 + 6,
                    TN(n, "{0} item", "{0} items") + "  \xE2\x80\xA2  " + FormatBytes(m_everythingBytes) +
                        (AppInstalledCached(m_game.titleId) ? std::string() : std::string("  \xE2\x80\xA2  ") + T("game included")),
                    22, RGBA(220, 230, 250), rowW - 120);
        listY += L.rowH;
    }
    if (count > 0 && m_gameCursor >= 0)
    {
        int fy = FocusY(listY + (m_gameCursor - m_gameScroll) * L.rowH, 200 + m_gameKind);
        if (m_theme != TH_CLASSIC)
            DrawFocus(L.listX + 10, fy + L.rowGap / 2, rowW, L.rowH - L.rowGap);
    }
    for (int row = 0; row < visible && m_gameScroll + row < count; row++)
    {
        int k = m_gameOrder[m_gameScroll + row];
        DrawItemRow(m_game.items[k], L.listX + 10, listY + row * L.rowH, rowW, L.rowH, m_gameScroll + row == m_gameCursor,
                    updates ? &m_game.evals[k] : nullptr);
    }
    DrawScrollbar(count, m_gameScroll, visible, L.listX, listY, L.listW, L.listY + L.listH - listY);
    (void)all;

    std::vector<std::pair<IconKind, std::string>> hints;
    hints.push_back(std::make_pair(ICON_CROSS, std::string(m_gameCursor < 0 ? "Install everything" : "Install")));
    hints.push_back(std::make_pair(ICON_SQUARE, std::string(updates ? "Needed updates only" : "All DLCs")));
    if (m_gameCursor >= 0)
        hints.push_back(std::make_pair(ICON_TRIANGLE, std::string("Details")));
    hints.push_back(std::make_pair(ICON_CIRCLE, std::string("Back")));
    DrawFooter(hints);
}

static std::string FriendlyProgress(const TaskStatus &st, double *fraction);

// A task result line ("OK: <title> - <message>" etc., messages already translated by the task).
static std::string HistoryText(const std::string &h)
{
    if (StartsWith(h, "OK: "))
        return h.substr(4);
    if (StartsWith(h, "Failed: "))
        return TF("Failed: {0}", {h.substr(8)});
    if (StartsWith(h, "Cancelled: "))
        return TF("Cancelled: {0}", {h.substr(11)});
    return h;
}

static std::string RegionName(const std::string &code)
{
    if (code == "EUR" || code == "EU")
        return T("Europe");
    if (code == "USA" || code == "US")
        return T("USA");
    if (code == "JPN" || code == "JP")
        return T("Japan");
    if (code == "ASIA" || code == "AS")
        return T("Asia");
    return code;
}

// The details screen's one main action, in words for players.
Ui::DetailsAction Ui::DetailsPrimary()
{
    DetailsAction a;
    const Item &it = GetCatalog().items[m_detailsItem];
    const TaskStatus &st = m_frameStatus;
    if (st.active && st.url == it.url && st.phase == PHASE_DOWNLOADING)
    {
        double f = st.total > 0 ? (double)st.downloaded / st.total : 0;
        a.label = TF("Downloading {0}%", {std::to_string((int)(f * 100))});
        a.enabled = false;
        a.why = T("Already downloading: see Downloads (TOUCHPAD)");
        return a;
    }
    if (st.active && st.url == it.url && st.phase == PHASE_INSTALLING)
    {
        a.label = T("Installing...");
        a.enabled = false;
        a.why = T("Installing now");
        return a;
    }
    if (TasksIsQueued(it.url))
    {
        a.label = T("In download queue");
        a.enabled = false;
        a.why = T("Already in the download queue");
        return a;
    }
    if (m_detailsHasEval)
    {
        switch (m_detailsEval.verdict)
        {
        case UPD_INSTALLED:
            a.label = T("Installed");
            a.enabled = false;
            a.why = T("This update is already installed");
            return a;
        case UPD_NEEDED:
        case UPD_RECOMMENDED:
            a.label = T("Update");
            return a;
        default:
            a.label = T("Install anyway");
            a.warn = true;
            return a;
        }
    }
    if (ItemInstalled(it))
    {
        a.label = T("Installed");
        a.enabled = false;
        a.why = T("Already installed on this console");
        return a;
    }
    a.label = T(TaskPackageDownloaded(it) ? "Install (already downloaded)" : "Download & install");
    return a;
}

void Ui::DrawDetails()
{
    const Item &it = GetCatalog().items[m_detailsItem];
    bool metaLoading = false;
    const GameMeta &meta = MetaFor(it, &metaLoading);
    if (m_shotViewer >= 0 && m_shotViewer < (int)ShotIndices(meta).size())
    {
        DrawShotViewer(meta);
        return;
    }
    m_shotViewer = -1;
    DrawHeader(m_detailsAdvanced ? "Advanced info" : "");
    // Notes after the description (dim): what the age rating is for, then the players/online/features lines.
    std::string lead;
    if (!meta.ageDescriptors.empty())
    {
        lead = meta.ageRating.empty() ? "" : meta.ageRating + ": ";
        for (size_t i = 0; i < meta.ageDescriptors.size(); i++)
            lead += (i ? ", " : "") + meta.ageDescriptors[i];
    }
    if (!meta.features.empty())
    {
        lead += lead.empty() ? "" : "\n";
        for (size_t i = 0; i < meta.features.size(); i++)
            lead += (i ? "  \xE2\x80\xA2  " : "") + meta.features[i];
    }
    bool hasDesc = !meta.description.empty() || !lead.empty();
    if (m_descExpanded && hasDesc && !m_detailsAdvanced)
    {
        // The description over the whole page, under the title.
        int dx = LIST_X + 60, dy = LIST_Y + 40, dw = LIST_W - 120;
        int badgeW = meta.ageRating.empty() ? 0 : AgeBadgeWidth(meta.ageRating, false);
        m_font.Draw(m_r, dx, dy, DisplayName(it), 40, C_TEXT, dw - (badgeW ? badgeW + 24 : 0));
        if (badgeW)
            DrawAgeBadge(dx + dw, dy + 8, meta.ageRating, false);
        dy += 64;
        if (!meta.genres.empty())
            dy += DrawChips(dx, dy, meta.genres, dw) + 14;
        std::vector<int> shown = ShotIndices(meta);
        if (!shown.empty())
        {
            // Up to 4 screenshots in a row, through the cover cache (failed ones left out).
            const int gap = 20, sw = (dw - 3 * gap) / 4, sh = sw * 9 / 16;
            for (size_t i = 0; i < shown.size(); i++)
                DrawShot(meta.screenshots[shown[i]], dx + (int)i * (sw + gap), dy, sw, sh, sw);
            dy += sh + 20;
        }
        int bottom = LIST_Y + LIST_H - 30;
        bottom -= DrawDescriptionCredit(meta, dx, bottom - 26, dw);
        DrawDescription(lead, meta.description, false, dx, dy, dw, bottom - dy, 28);
        std::vector<std::pair<IconKind, std::string>> hints;
        hints.push_back(std::make_pair(ICON_TRIANGLE, std::string("Hide description")));
        hints.push_back(std::make_pair(ICON_CIRCLE, std::string("Back")));
        DrawFooter(hints);
        return;
    }

    // Big cover on the left, title, a few facts and one main button on the right (store style).
    int cx = LIST_X + 60, cy = LIST_Y + 50;
    DrawCover(it.coverUrl, cx, cy, DETAILS_COVER);
    int x = cx + DETAILS_COVER + 56, y = cy;
    int maxW = LIST_X + LIST_W - 60 - x;
    bool rounded = m_theme != TH_CLASSIC;

    y += DrawWrapped(x, y, DisplayName(it), 46, C_TEXT, maxW, 2) + 10;
    std::string kind = T(it.kind == KIND_UPDATES ? "Update" : it.kind == KIND_DLC ? "Add-on (DLC)" : KindLabel(it.kind));
    std::string sub = kind;
    if (!it.region.empty())
        sub += "  \xE2\x80\xA2  " + RegionName(it.region);
    int subW = m_font.Draw(m_r, x, y, sub, 26, C_DIM, maxW);
    // Status badges on the same line, after the kind and region.
    int bx = x + subW + 24, subY = y;
    auto badge = [&](const std::string &textIn, Rgba c) {
        std::string text = T(textIn.c_str());
        int w = m_font.Measure(text, 20) + 24;
        bx += DrawBadge(bx + w, subY, text, c) + 10;
    };
    bool installed = ItemInstalled(it);
    if (installed)
        badge("Installed", C_GOOD);
    if (IsBaseKind(it.kind) && installed && m_updateTitles.count(it.titleId))
        badge("Update available", C_ACCENT);
    if (m_detailsHasEval)
    {
        UpdateVerdict v = m_detailsEval.verdict;
        badge(T(VerdictLabel(v)), v == UPD_NEEDED ? C_GOOD : v == UPD_NOT_FOR_FW ? C_BAD : v == UPD_INSTALLED ? C_GOOD : C_ACCENT);
    }
    if (TasksIsQueued(it.url))
        badge("In queue", C_WARN);
    else if (TaskPackageDownloaded(it))
        badge("Downloaded", C_ACCENT);
    y += 46;
    if (!m_detailsAdvanced && !meta.genres.empty())
        y += DrawChips(x, y, meta.genres, maxW) + 12;

    // Main action button right under the title and badges; facts follow below it.
    DetailsAction act = DetailsPrimary();
    std::vector<int> relButtons = DetailsRelatedButtons();
    bool mainFocus = m_detailsFocus == 0 || relButtons.empty();
    int bw = std::min(maxW, 560), bh = 78, by = y + 6;
    Rgba fill = !act.enabled ? RGBA(70, 76, 94, 220) : act.warn ? RGBA(200, 130, 30, 235) : RGBA(0, 112, 220, 240);
    if (!mainFocus && act.enabled)
        fill.a = 110; // the focus is on a related content button
    if (rounded)
        FillRoundRect(m_r, x, by, bw, bh, m_theme == TH_PS5 ? bh / 2 : 14, fill);
    else
        FillRect(m_r, x, by, bw, bh, fill);
    if (act.enabled && mainFocus)
        DrawIcon(x + 46, by + bh / 2, ICON_CROSS, "");
    m_font.Draw(m_r, x + (act.enabled && mainFocus ? 84 : 34), by + bh / 2 - 22, act.label, 32, act.enabled ? C_TEXT : C_DIM, bw - 100);
    int rowH = bh;
    std::vector<int> shown = m_detailsAdvanced ? std::vector<int>() : ShotIndices(meta);
    int shots = (int)shown.size();
    int mediaX = x + bw + 24;
    bool trailer = !m_detailsAdvanced && !meta.videos.empty();
    if (trailer)
    {
        // "Trailer" button right of the main one (Right moves the focus onto it, X plays it full screen).
        std::string label = std::string("\xE2\x96\xB6  ") + T("Trailer");
        int tw = m_font.Measure(label, 28) + 60;
        Rgba tf = m_trailerFocus ? RGBA(0, 112, 220, 240) : RGBA(255, 255, 255, 30);
        if (rounded)
            FillRoundRect(m_r, mediaX, by, tw, bh, m_theme == TH_PS5 ? bh / 2 : 14, tf);
        else
            FillRect(m_r, mediaX, by, tw, bh, tf);
        m_font.Draw(m_r, mediaX + 30, by + bh / 2 - m_font.LineHeight(28) / 2, label, 28, C_TEXT);
        mediaX += tw + 24;
    }
    if (shots > 0)
    {
        // Screenshot thumbnails right of the button (Right moves the focus onto them, X shows one full screen).
        const int gap = 12;
        int sx0 = mediaX, room = x + maxW - sx0;
        int sw = std::min(200, (room - 3 * gap) / 4), sh = sw * 9 / 16;
        rowH = std::max(bh, sh);
        for (int i = 0; i < shots; i++)
        {
            int sx = sx0 + i * (sw + gap);
            DrawShot(meta.screenshots[shown[i]], sx, by, sw, sh, sw);
            if (m_shotFocus == i)
            {
                if (rounded)
                    OutlineRoundRect(m_r, sx - 4, by - 4, sw + 8, sh + 8, 10, C_TEXT, 3);
                else
                    OutlineRect(m_r, sx - 4, by - 4, sw + 8, sh + 8, C_TEXT, 3);
            }
        }
    }

    y = by + rowH + 24;

    // Live progress when this entry is the one downloading / installing.
    const TaskStatus &st = m_frameStatus;
    if (st.active && st.url == it.url && (st.phase == PHASE_DOWNLOADING || st.phase == PHASE_INSTALLING))
    {
        double frac = 0;
        std::string line = FriendlyProgress(st, &frac);
        DrawProgressBar(x, y, bw, 12, frac, st.phase == PHASE_INSTALLING ? C_GOOD : C_ACCENT);
        m_font.Draw(m_r, x, y + 22, line, 24, C_TEXT, maxW);
        y += 70;
    }
    else
        y += 16;

    if (!m_detailsAdvanced)
    {
        std::vector<std::pair<std::string, std::string>> facts;
        auto fact = [&](const char *label, const std::string &value) {
            if (!value.empty())
                facts.push_back(std::make_pair(std::string(T(label)), value));
        };
        fact("Size", it.size ? FormatBytes(it.size) : "");
        fact("Version", it.version);
        std::string iv = InstalledVersionCached(it.titleId);
        if (!iv.empty() && (it.kind == KIND_UPDATES || installed))
            fact("On your console", "v" + iv);
        fact("Released", meta.releaseDate.empty() ? it.release : meta.releaseDate);
        fact("Publisher", meta.publisher);
        if (meta.developer != meta.publisher)
            fact("Developer", meta.developer);
        int ageFact = -1; // drawn as a coloured badge instead of text
        if (!meta.ageRating.empty())
        {
            ageFact = (int)facts.size();
            fact("Age rating", meta.ageRating);
        }
        fact("Players", meta.players);
        if (!meta.starRating.empty())
            fact("User rating", meta.starRating + " \xE2\x98\x85" + (meta.ratingCount.empty() ? "" : "  (" + meta.ratingCount + ")"));
        // With a description the facts go in columns (three when wide enough), so it gets the room below them.
        int cols = hasDesc || metaLoading ? (maxW >= 1150 ? 3 : 2) : 1;
        int colW = cols > 1 ? (maxW - 40 * (cols - 1)) / cols : maxW;
        int labelW = 0;
        for (auto &f : facts)
            labelW = std::max(labelW, m_font.Measure(f.first, cols > 2 ? 20 : cols > 1 ? 22 : 26));
        labelW = std::min(labelW + 24, cols > 1 ? std::min(230, colW / 2) : 260);
        if (cols == 1)
            labelW = 260;
        int factH = cols > 2 ? 34 : cols > 1 ? 40 : 52, labelSize = cols > 2 ? 20 : cols > 1 ? 22 : 26;
        for (size_t i = 0; i < facts.size(); i++)
        {
            int fx = x + (int)(i % cols) * (colW + 40), fy = y + (int)(i / cols) * factH;
            m_font.Draw(m_r, fx, fy + (cols > 1 ? 4 : 0), facts[i].first, labelSize, C_DIM, labelW - 12);
            if ((int)i == ageFact)
                DrawAgeBadge(fx + labelW + AgeBadgeWidth(facts[i].second, false), fy + (cols > 1 ? 1 : 6), facts[i].second, false);
            else
                m_font.Draw(m_r, fx + labelW, fy, facts[i].second, cols > 2 ? 24 : cols > 1 ? 26 : 30, C_TEXT, colW - labelW);
        }
        y += (int)((facts.size() + cols - 1) / cols) * factH;

        if (hasDesc || metaLoading)
        {
            // All the room left: under the facts, and the whole width once below the cover (if the related
            // content block isn't there). Up/Down scroll it, Triangle shows it over the page.
            int top = y + 14, bottom = LIST_Y + LIST_H - 24;
            int dx = top < cy + DETAILS_COVER + 16 || m_detailsRelated.Shown() ? x : cx;
            int dw = LIST_X + LIST_W - 60 - dx;
            bottom -= DrawDescriptionCredit(meta, dx, bottom - 24, dw);
            DrawDescription(lead, meta.description, metaLoading, dx, top, dw, bottom - top, 24);
        }
    }
    else
    {
        // Everything technical, smaller.
        auto row = [&](const std::string &label, const std::string &value) {
            m_font.Draw(m_r, x, y, T(label.c_str()), 22, C_DIM);
            y += DrawWrapped(x + 220, y, value.empty() ? "-" : value, 22, C_TEXT, maxW - 220, 2) + 8;
        };
        row("Title ID", it.titleId);
        row("Type", T(KindLabel(it.kind)));
        row("Region", it.region);
        row("Version", it.version);
        double req = ItemRequiredFw(it);
        std::string fwText = it.minFw;
        if (req > ParseFwNumber(it.minFw) + 0.001)
        {
            char tag[16];
            snprintf(tag, sizeof(tag), "%.2f", req);
            fwText = TF("{0} (package tagged [{1}])", {it.minFw.empty() ? "-" : it.minFw, tag});
        }
        row("Min FW", fwText);
        row("Release", it.release);
        if (m_detailsHasEval)
            row("Update check", ReasonText(m_detailsEval));
        std::string file = it.url;
        size_t slash = file.rfind('/');
        row("File", slash != std::string::npos ? UrlDecode(file.substr(slash + 1)) : file);
        row("URL", it.url);
    }

    // Related content under the cover: update status, DLCs available / installed, buttons to queue them.
    if (m_detailsRelated.Shown())
    {
        const RelatedPlan &rp = m_detailsRelated;
        int rx = cx, ry = cy + DETAILS_COVER + 14, rw = DETAILS_COVER;
        // One line, smaller type before wrapping to two.
        auto line = [&](const std::string &text, Rgba color) {
            for (int size = 22; size >= 18; size -= 2)
                if (m_font.Measure(text, size) <= rw)
                {
                    m_font.Draw(m_r, rx, ry, text, size, color, rw);
                    ry += 28;
                    return;
                }
            ry += DrawWrapped(rx, ry, text, 18, color, rw, 2) + 4;
        };
        m_font.Draw(m_r, rx, ry, T("Related content"), 20, C_DIM, rw);
        ry += 28;
        std::string iv = InstalledVersionCached(it.titleId);
        if (rp.update >= 0 && !iv.empty())
            line(TF("Update v{0} available (you have v{1})", {ShortVersion(rp.updateVersion), ShortVersion(iv)}), C_TEXT);
        else if (rp.update >= 0)
            line(TF("Update v{0} available", {ShortVersion(rp.updateVersion)}), C_TEXT);
        else if (rp.updateQueued)
            line(TF("Update v{0} in the download queue", {ShortVersion(rp.updateVersion)}), C_WARN);
        else if (rp.upToDate)
            line(iv.empty() ? std::string(T("Up to date")) : TF("Up to date (v{0})", {ShortVersion(iv)}), C_GOOD);
        else if (!rp.blockedVersion.empty())
        {
            char fw[16];
            snprintf(fw, sizeof(fw), "%.2f", rp.blockedFw);
            line(TF("Update v{0} needs firmware {1}", {ShortVersion(rp.blockedVersion), fw}), C_WARN);
        }
        else if (rp.updates > 0)
            line(T("No update needed"), C_DIM);
        else
            line(T("No updates in the list"), C_DIM);
        if (rp.dlcTotal > 0)
        {
            std::string dlc = TN(rp.dlcTotal, "{0} DLC available", "{0} DLCs available") + ", " +
                              TN(rp.dlcInstalled, "{0} installed", "{0} installed");
            if (rp.dlcQueued > 0)
                dlc += ", " + TN(rp.dlcQueued, "{0} in queue", "{0} in queue");
            if (rp.dlcBlocked > 0)
                dlc += ", " + TN(rp.dlcBlocked, "{0} not for your FW", "{0} not for your FW");
            line(dlc, rp.dlcInstalled == rp.dlcTotal ? C_GOOD : C_TEXT);
        }
        else
            line(T("No DLC in the list"), C_DIM);
        ry += 6;
        const int rbh = 42;
        for (size_t b = 0; b < relButtons.size(); b++)
        {
            bool focus = m_detailsFocus == (int)b + 1;
            std::string label, size;
            if (relButtons[b] == 0)
            {
                label = TF("Add update v{0}", {ShortVersion(rp.updateVersion)});
                size = FormatBytes(rp.updateBytes);
            }
            else if (relButtons[b] == 1)
            {
                label = TN((long long)rp.dlcs.size(), "Add {0} DLC", "Add {0} DLCs");
                size = FormatBytes(rp.dlcBytes);
            }
            else
                label = T("Choose...");
            Rgba bf = focus ? RGBA(0, 112, 220, 240) : RGBA(255, 255, 255, 26);
            if (rounded)
                FillRoundRect(m_r, rx, ry, rw, rbh, m_theme == TH_PS5 ? rbh / 2 : 10, bf);
            else
                FillRect(m_r, rx, ry, rw, rbh, bf);
            int lx = rx + (focus ? 52 : 20);
            if (focus)
                DrawIcon(rx + 28, ry + rbh / 2, ICON_CROSS, "");
            int sizeW = size.empty() ? 0 : m_font.Measure(size, 20);
            int room = rw - (lx - rx) - 16 - (sizeW ? sizeW + 14 : 0);
            int ls = 22;
            while (ls > 16 && m_font.Measure(label, ls) > room)
                ls -= 2;
            m_font.Draw(m_r, lx, ry + (rbh - m_font.LineHeight(ls)) / 2, label, ls, C_TEXT, room);
            if (sizeW)
                m_font.Draw(m_r, rx + rw - 16 - sizeW, ry + (rbh - m_font.LineHeight(20)) / 2, size, 20, focus ? C_TEXT : C_DIM);
            ry += rbh + 6;
        }
    }

    std::vector<std::pair<IconKind, std::string>> hints;
    if (m_trailerFocus && trailer)
        hints.push_back(std::make_pair(ICON_CROSS, std::string("Play trailer")));
    else if (m_shotFocus >= 0 && shots > 0)
        hints.push_back(std::make_pair(ICON_CROSS, std::string("View screenshot")));
    else if (!mainFocus)
    {
        int b = relButtons[m_detailsFocus - 1];
        hints.push_back(std::make_pair(ICON_CROSS, std::string(kRelatedButtonHints[b])));
        if (act.enabled)
            hints.push_back(std::make_pair(ICON_TEXT, kArrowRight + act.label));
    }
    else if (act.enabled)
        hints.push_back(std::make_pair(ICON_CROSS, act.label));
    if (mainFocus && m_shotFocus < 0 && !m_trailerFocus && trailer)
        hints.push_back(std::make_pair(ICON_TEXT, std::string(kArrowRight) + "Trailer"));
    else if (mainFocus && m_shotFocus < 0 && !m_trailerFocus && shots > 0)
        hints.push_back(std::make_pair(ICON_TEXT, std::string(kArrowRight) + "Screenshots"));
    if (mainFocus && !relButtons.empty())
        hints.push_back(std::make_pair(ICON_TEXT, std::string(kArrowLeft) + "Related content"));
    if (hasDesc && !m_detailsAdvanced)
        hints.push_back(std::make_pair(ICON_TRIANGLE, std::string("Full description")));
    hints.push_back(std::make_pair(ICON_SQUARE, std::string(m_detailsAdvanced ? "Hide advanced info" : "Advanced info")));
    hints.push_back(std::make_pair(ICON_CIRCLE, std::string("Back")));
    DrawFooter(hints);
}

void Ui::DrawDownloads()
{
    const TaskStatus &st = m_frameStatus;
    uint64_t free = FreeSpaceCached();
    DrawHeader(free ? std::string(T("Downloads")) + "  \xE2\x80\xA2  " + TF("{0} free", {FormatBytes(free)}) : std::string("Downloads"));

    int x = LIST_X + 50, y = LIST_Y + 40;
    if (!st.active)
    {
        m_font.Draw(m_r, x, y, T(st.queued > 0 ? "Starting..." : "Nothing downloading right now"), 40, C_TEXT);
        m_font.Draw(m_r, x, y + 56, T("Pick a game and press X to download and install it."), 26, C_DIM);
        y += 120;
    }
    else
    {
        // Now playing-style card: cover, title, big bar, one line of progress.
        DrawCover(st.coverUrl, x, y, 240);
        int tx = x + 280, maxW = LIST_X + LIST_W - 60 - tx;
        m_font.Draw(m_r, tx, y + 4, st.name, 40, C_TEXT, maxW);
        double frac = 0;
        std::string line = FriendlyProgress(st, &frac);
        bool installing = st.phase == PHASE_INSTALLING;
        int by = y + 84;
        DrawProgressBar(tx, by, maxW, 30, frac, installing ? C_GOOD : C_ACCENT);
        m_font.Draw(m_r, tx, by + 46, line, 30, C_TEXT, maxW);
        if (st.phase == PHASE_DOWNLOADING && st.total > 0)
            m_font.Draw(m_r, tx, by + 96, TF("{0} of {1}", {FormatBytes((uint64_t)st.downloaded), FormatBytes((uint64_t)st.total)}), 24, C_DIM);
        else if (installing)
            m_font.Draw(m_r, tx, by + 96, T("You can keep browsing; it continues in the background."), 24, C_DIM, maxW);
        y += 300;
    }

    // Queue and results
    m_font.Draw(m_r, x, y, st.queued > 0 ? TF("Up next ({0})", {std::to_string(st.queued)}) : std::string(T("Up next: nothing")), 28, C_TEXT);
    int qy = y + 44;
    for (auto &name : st.upcoming)
    {
        m_font.Draw(m_r, x + 20, qy, name, 24, C_DIM, 760);
        qy += 36;
    }
    if (st.queued > (int)st.upcoming.size())
        m_font.Draw(m_r, x + 20, qy, TN(st.queued - (int)st.upcoming.size(), "+{0} more", "+{0} more"), 24, C_DIM);

    int hx = x + 860;
    std::string summary = TF("Finished: {0} done, {1} failed, {2} cancelled",
                             {std::to_string(st.done), std::to_string(st.failed), std::to_string(st.cancelled)});
    m_font.Draw(m_r, hx, y, summary, 28, C_TEXT, 860);
    int hy = y + 44;
    for (auto &h : st.history)
    {
        // Long results (translations, error details) take a second line.
        Rgba c = StartsWith(h, "OK") ? C_GOOD : StartsWith(h, "Cancelled") ? C_WARN : C_BAD;
        hy += std::max(34, DrawWrapped(hx + 20, hy, HistoryText(h), 22, c, 820, 2) + 6);
    }

    std::vector<std::pair<IconKind, std::string>> hints;
    if (st.active)
        hints.push_back(std::make_pair(ICON_SQUARE, std::string("Cancel this one")));
    if (st.active || st.queued > 0)
        hints.push_back(std::make_pair(ICON_TRIANGLE, std::string("Cancel all")));
    hints.push_back(std::make_pair(ICON_CIRCLE, std::string("Back (keeps downloading)")));
    DrawFooter(hints);
}

void Ui::DrawFilterLine()
{
    if (!m_filter.Active())
        return;
    const TabView &v = m_views[m_tab];
    bool ps5 = m_theme == TH_PS5;
    int size = ps5 ? 20 : 22, right = W - (ps5 ? 80 : 70), y = ps5 ? 88 : 136, maxW = ps5 ? 1300 : 1080;
    std::string label = std::string(T("Filters:")) + " ";
    std::string extra = m_filter.MetaActive() && v.noData > 0 ? "  \xE2\x80\xA2  " + TN(v.noData, "{0} without data", "{0} without data") : "";
    int lw = m_font.Measure(label, size), ew = m_font.Measure(extra, size);
    std::string summary = m_font.Ellipsize(FilterSummary(), size, std::max(80, maxW - lw - ew));
    int x = right - lw - m_font.Measure(summary, size) - ew;
    x += m_font.Draw(m_r, x, y, label, size, C_DIM);
    x += m_font.Draw(m_r, x, y, summary, size, C_ACCENT);
    if (!extra.empty())
        m_font.Draw(m_r, x, y, extra, size, C_WARN);
}

void Ui::DrawFilters()
{
    DrawHeader("Search & filters");
    std::vector<SettingRow> rows = BuildFilterRows();
    std::string any = T("Any");
    const int rowH = 62;
    int x = LIST_X + 30, y = LIST_Y + 20, w = 1100;
    for (int i = 0; i < (int)rows.size(); i++)
    {
        int ry = y + i * rowH + (i == (int)rows.size() - 1 ? 24 : 0); // "Clear all filters" a little apart
        if (i == m_filterCursor)
            DrawFocus(x, ry, w, rowH - 6);
        int lw = m_font.Draw(m_r, x + 20, ry + 10, T(rows[i].label.c_str()), 28, C_TEXT);
        if (!rows[i].value.empty())
            m_font.DrawRight(m_r, x + w - 20, ry + 10, m_font.Ellipsize(rows[i].value, 28, w - 80 - lw), 28,
                             rows[i].value == any ? C_DIM : C_ACCENT);
    }

    int hx = x + w + 50, hw = LIST_X + LIST_W - 40 - hx;
    if (m_filterCursor < (int)rows.size() && !rows[m_filterCursor].help.empty())
    {
        m_font.Draw(m_r, hx, y + 10, T(rows[m_filterCursor].label.c_str()), 32, C_TEXT, hw);
        DrawWrapped(hx, y + 64, T(rows[m_filterCursor].help.c_str()), 24, C_DIM, hw, 5);
    }
    // What the filters leave in the current tab.
    const TabView &v = m_views[m_tab];
    bool grouped = m_tab == TAB_UPDATES || m_tab == TAB_DLCS;
    size_t shown = grouped ? v.groups.size() : v.items.size(), total = grouped ? v.allGroups.size() : v.allItems.size();
    int sy = y + 300;
    m_font.Draw(m_r, hx, sy, TF("{0}: {1} of {2}", {std::string(T(kTabNames[m_tab])), std::to_string(shown), std::to_string(total)}), 28,
                C_TEXT, hw);
    if (m_filter.MetaActive())
        m_font.Draw(m_r, hx, sy + 44, TN(v.noData, "{0} without data", "{0} without data"), 24, v.noData ? C_WARN : C_DIM, hw);
    DrawWrapped(hx, LIST_Y + LIST_H - 190,
                T(g_config.metadataUrl.empty()
                      ? "Genres, rating, age and modes come from the catalog and from the details pages already opened. "
                        "A metadata index (APPLICATION.metadataUrl) gives them for every title."
                      : "Genres, rating, age and modes come from the catalog, the metadata index (updated once a day) and the "
                        "details pages already opened."),
                20, C_NEUTRAL, hw, 5);

    std::vector<std::pair<IconKind, std::string>> hints;
    hints.push_back(std::make_pair(ICON_CROSS, std::string("Change / Open")));
    hints.push_back(std::make_pair(ICON_SQUARE, std::string("Clear all")));
    hints.push_back(std::make_pair(ICON_CIRCLE, std::string("Back")));
    DrawFooter(hints);
}

void Ui::DrawKeyboard()
{
    DrawHeader("Search & filters");
    const int kw = 100, kh = 78, gap = 12, gridW = 10 * kw + 9 * gap;
    int x0 = (W - gridW) / 2, y0 = LIST_Y + 50;
    bool rounded = m_theme != TH_CLASSIC;
    auto box = [&](int bx, int by, int bw, int bh, Rgba fill) {
        if (rounded)
            FillRoundRect(m_r, bx, by, bw, bh, m_theme == TH_PS5 ? bh / 2 : 10, fill);
        else
            FillRect(m_r, bx, by, bw, bh, fill);
    };
    m_font.Draw(m_r, x0, y0, T("Search"), 32, C_TEXT);
    // The field, with a caret after the text.
    int fy = y0 + 54;
    box(x0, fy, gridW, 76, RGBA(0, 0, 0, 120));
    if (rounded)
        OutlineRoundRect(m_r, x0, fy, gridW, 76, m_theme == TH_PS5 ? 38 : 10, C_ACCENT, 2);
    else
        OutlineRect(m_r, x0, fy, gridW, 76, C_ACCENT, 2);
    int tx = x0 + (m_theme == TH_PS5 ? 36 : 24), ty = fy + 38 - m_font.LineHeight(34) / 2;
    if (m_kbdText.empty())
        m_font.Draw(m_r, tx, ty, T("Part of the name or the title ID"), 34, C_NEUTRAL, gridW - 60);
    else
    {
        std::string shown = m_kbdText;
        while (m_font.Measure(shown, 34) > gridW - 80)
            shown = shown.substr(1);
        tx += m_font.Draw(m_r, tx, ty, shown, 34, C_TEXT);
    }
    FillRect(m_r, tx + 3, fy + 18, 3, 40, C_TEXT);
    // Live count in the current tab.
    const TabView &v = m_views[m_tab];
    bool grouped = m_tab == TAB_UPDATES || m_tab == TAB_DLCS;
    size_t shown = grouped ? v.groups.size() : v.items.size();
    m_font.Draw(m_r, x0, fy + 92, TF("{0}: {1}", {std::string(T(kTabNames[m_tab])), TN((long long)shown, "{0} match", "{0} matches")}), 24,
                C_DIM, gridW);

    int ky = fy + 150;
    for (int r = 0; r < 5; r++)
    {
        int count = r < 4 ? 10 : 4;
        int bw = r < 4 ? kw : (gridW - 3 * gap) / 4;
        for (int c = 0; c < count; c++)
        {
            bool focus = m_kbdRow == r && (r < 4 ? m_kbdCol == c : m_kbdCol * 4 / 10 == c);
            int bx = x0 + c * (bw + gap), by = ky + r * (kh + gap);
            box(bx, by, bw, kh, focus ? RGBA(0, 112, 220, 240) : RGBA(255, 255, 255, 24));
            std::string label;
            if (r < 4)
            {
                char ch = kKbdRows[r][c];
                label = std::string(1, ch >= 'a' && ch <= 'z' ? (char)(ch - 'a' + 'A') : ch);
            }
            else
                label = T(kKbdSpecial[c]);
            int size = r < 4 ? 34 : 26;
            m_font.DrawCentered(m_r, bx + bw / 2, by + kh / 2 - m_font.LineHeight(size) / 2,
                                m_font.Ellipsize(label, size, bw - 16), size, focus || r < 4 ? C_TEXT : C_DIM);
        }
    }

    std::vector<std::pair<IconKind, std::string>> hints;
    hints.push_back(std::make_pair(ICON_CROSS, std::string("Add letter")));
    hints.push_back(std::make_pair(ICON_SQUARE, std::string("Delete")));
    hints.push_back(std::make_pair(ICON_TRIANGLE, std::string("Space")));
    hints.push_back(std::make_pair(ICON_TEXT, std::string("R2|Done")));
    hints.push_back(std::make_pair(ICON_CIRCLE, std::string("Cancel")));
    DrawFooter(hints);
}

// ---- trailer player ----

void Ui::OpenTrailer()
{
    if (m_detailsItem < 0)
        return;
    const Item &it = GetCatalog().items[m_detailsItem];
    const GameMeta &meta = MetaFor(it, nullptr);
    if (meta.videos.empty())
        return;
    // The GPU converter's render targets need ~22 MB at 1080p and Piglet's pool is shared with every UI texture: the cover and
    // screenshot textures and the theme's background textures (up to 25 MB) are freed while the player is open (they come back
    // when the details page draws the covers again and when the player closes).
    RenderTextureReport("trailer opening");
    Covers::ReleaseTextures();
    FreeThemeBackground();
    RenderTextureReport("covers and theme background freed");
    m_playerVideo = meta.videos[0];
    m_playerTitle = DisplayName(it);
    m_playerW = m_playerVideo.width;
    m_playerH = m_playerVideo.height;
    m_playerInputMs = NowMs();
    m_playerStatsMs = 0;
    m_playerDecoded = m_playerLate = m_playerConverted = m_playerDraws = 0;
    m_playerConvertMs = 0;
    m_playerZeroCopy = false;
    LogFmt(LOG_INFO, "Trailer: %s, %dx%d, %.1f s, %llu bytes", m_playerTitle.c_str(), m_playerVideo.width, m_playerVideo.height,
           m_playerVideo.duration, (unsigned long long)m_playerVideo.size);
    if (RenderVideoMarkerCleanup())
        VideoZeroCopyDisable();
    VideoZeroCopyProbe(m_r);
    Covers::SetPaused(true); // covers and screenshots wait: the decoder wants the CPU
    if (!VideoOpen(m_playerVideo.url, m_playerVideo.size, m_playerVideo.duration, m_playerVideo.width, m_playerVideo.height))
    {
        Covers::SetPaused(false);
        Toast("The trailer can't be played", 3000);
        if (m_theme != TH_CLASSIC)
            BuildThemeBackground();
        return;
    }
    m_playerVblanks = GpuVblankCount();
    m_screen = SCR_PLAYER;
    UiSoundSetMuted(true);
}

// A zero-copy frame stays the decoder's until the GPU has read it (the fence behind the plane copies, render.hpp): polled when a frame starts
// and, through the present's wait hook, while it waits for the vblank, so the decoder gets the frame back as early as the GPU allows.
static bool s_playerFrameHeld = false;

static bool PlayerFrameStep()
{
    if (!s_playerFrameHeld)
        return false;
    if (RenderVideoFrameBusy())
        return true;
    s_playerFrameHeld = false;
    VideoFrameDone();
    return false;
}

// Before the decoder's memory goes away: the GPU is done with the held frame (waits for it, 200 ms at most), which then goes back.
static void PlayerFrameRelease()
{
    GpuSetWaitHook(nullptr);
    if (!s_playerFrameHeld)
        return;
    RenderVideoFrameWait(200);
    s_playerFrameHeld = false;
    VideoFrameDone();
}

void Ui::ClosePlayer()
{
    PlayerFrameRelease();
    VideoClose();
    Covers::SetPaused(false);
    UiSoundSetMuted(false);
    RenderVideoRelease();
    LogFmt(LOG_INFO, "Trailer: closed (frames drawn by %s)", RenderVideoPath().c_str());
    if (m_theme != TH_CLASSIC && !m_themeBg)
        BuildThemeBackground();
    RenderTextureReport("trailer closed");
    m_screen = SCR_DETAILS;
}

// The GPU held the decoder's frame too long (or its fence failed): start the trailer again with the CPU-readable frame memory.
void Ui::ReopenTrailerWithoutZeroCopy()
{
    LogFmt(LOG_WARN, "Trailer: zero-copy was too slow: playing again without it");
    PlayerFrameRelease();
    VideoClose();
    RenderVideoRelease();
    VideoZeroCopyDisable();
    m_playerZeroCopy = false;
    if (!VideoOpen(m_playerVideo.url, m_playerVideo.size, m_playerVideo.duration, m_playerVideo.width, m_playerVideo.height))
    {
        Toast("The trailer can't be played", 3000);
        ClosePlayer();
        return;
    }
    m_playerStatsMs = 0;
    m_playerDecoded = m_playerLate = m_playerConverted = m_playerDraws = 0;
    m_playerConvertMs = 0;
}

void Ui::HandlePlayer(Key key)
{
    m_playerInputMs = NowMs();
    VideoState st = VideoGetState();
    switch (key)
    {
    case K_CIRCLE:
        ClosePlayer();
        break;
    case K_CROSS:
        if (st == VIDEO_ENDED)
            VideoOpen(m_playerVideo.url, m_playerVideo.size, m_playerVideo.duration, m_playerVideo.width, m_playerVideo.height); // play again
        else
            VideoTogglePause();
        break;
    case K_LEFT:
    case K_L1:
        VideoSeek(-10000);
        break;
    case K_RIGHT:
    case K_R1:
        VideoSeek(10000);
        break;
    default:
        break;
    }
}

static std::string ClockText(int64_t ms)
{
    if (ms < 0)
        ms = 0;
    char b[32];
    int s = (int)(ms / 1000);
    snprintf(b, sizeof(b), "%d:%02d", s / 60, s % 60);
    return b;
}

void Ui::DrawPlayer()
{
    FillRect(m_r, 0, 0, W, H, RGBA(0, 0, 0, 255));
    VideoFrame f;
    // The frame is chosen for the time it will appear on the display: the vblank the swap of this frame lands on (the last one waited for
    // plus a refresh) when the player's present follows the vblank, else a few ms ahead of now.
    int64_t displayMs = GpuVblankActive() ? GpuVblankLastMs() + 17 : NowMs() + 8;
    PlayerFrameStep(); // the previous frame's zero-copy decoder frame, if the GPU is done with it
    if (m_playerZeroCopy && RenderZeroCopyTripped())
    {
        ReopenTrailerWithoutZeroCopy();
        return;
    }
    if (VideoFrameAt(displayMs, f) == VF_NEW)
    {
        int64_t t0 = NowMs();
        if (RenderVideoFrame(m_r, f.y, f.uv, f.pitch, f.alignedH, f.w, f.h, f.bt709, f.fullRange, f.zeroCopy))
        {
            m_playerW = f.w;
            m_playerH = f.h;
            m_playerConverted++;
        }
        else if (f.zeroCopy && RenderZeroCopyTripped())
        {
            s_playerFrameHeld = true; // goes back with the reopen
            ReopenTrailerWithoutZeroCopy();
            return;
        }
        m_playerConvertMs += NowMs() - t0;
        if (f.zeroCopy)
        {
            // The frame goes back when the GPU has read it: a fence now, polled again at the vblank wait.
            m_playerZeroCopy = true;
            s_playerFrameHeld = true;
            if (PlayerFrameStep())
                GpuSetWaitHook(PlayerFrameStep);
        }
        else
            VideoFrameDone();
    }
    m_playerDraws++;
    if (NowMs() - m_playerStatsMs >= 1000)
    {
        // Once a second: what the decoder gave, what was converted, what reached the screen.
        int decoded = 0, late = 0;
        VideoCounters(&decoded, &late);
        int shown = 0, repeats = 0, drops = 0;
        VideoPacingStats(&shown, &repeats, &drops);
        uint64_t vblanks = GpuVblankCount();
        if (m_playerStatsMs > 0 && VideoGetState() == VIDEO_PLAYING)
            LogFmt(LOG_INFO, "Trailer: %d decoded/s (%d late skipped), %d converted (%.1f ms each), %d screen frames/s; pacing: %llu vblanks, %d new frames shown, %d repeats, %d dropped%s",
                   decoded - m_playerDecoded, late - m_playerLate, m_playerConverted,
                   m_playerConverted ? (double)m_playerConvertMs / m_playerConverted : 0.0, m_playerDraws, (unsigned long long)(vblanks - m_playerVblanks),
                   shown, repeats, drops, GpuVblankActive() ? "" : " (no vblank sync)");
        m_playerVblanks = vblanks;
        m_playerStatsMs = NowMs();
        m_playerDecoded = decoded;
        m_playerLate = late;
        m_playerConverted = m_playerDraws = 0;
        m_playerConvertMs = 0;
    }
    VideoState st = VideoGetState();
    if (m_playerW > 0 && m_playerH > 0 && st != VIDEO_LOADING && st != VIDEO_ERROR)
    {
        // Fit the screen, keeping the shape.
        int dw = W, dh = W * m_playerH / m_playerW;
        if (dh > H)
        {
            dh = H;
            dw = H * m_playerW / m_playerH;
        }
        SDL_Rect dst = {(W - dw) / 2, (H - dh) / 2, dw, dh};
        RenderVideoDraw(m_r, dst);
    }
    m_animating = true; // new frames: redraw continuously
    int bufferedPct = 0;
    if (st == VIDEO_LOADING)
    {
        DrawSpinner(m_r, W / 2, H / 2 - 30, 30, C_TEXT);
        m_spinner = true;
        int pct = VideoLoadPercent();
        m_font.DrawCentered(m_r, W / 2, H / 2 + 30, std::string(T("Loading trailer...")) + (pct >= 0 ? "  " + std::to_string(pct) + "%" : ""), 28, C_DIM);
    }
    else if (st == VIDEO_PLAYING && VideoBuffering(&bufferedPct))
    {
        // Stream mode: the picture waits for data; the last frame stays under the spinner.
        DrawSpinner(m_r, W / 2, H / 2 - 30, 30, C_TEXT);
        m_spinner = true;
        m_font.DrawCentered(m_r, W / 2, H / 2 + 30, std::string(T("Buffering...")) + "  " + std::to_string(bufferedPct) + "%", 28, C_TEXT);
    }
    else if (st == VIDEO_ERROR)
    {
        m_font.DrawCentered(m_r, W / 2, H / 2 - 40, T("The trailer can't be played"), 34, C_TEXT);
        m_font.DrawCentered(m_r, W / 2, H / 2 + 10, m_font.Ellipsize(VideoError(), 24, W - 200), 24, C_DIM);
    }
    // Controls: shown while paused, ended or loading, and for 3 s after a button.
    bool controls = st != VIDEO_PLAYING || NowMs() - m_playerInputMs < 3000;
    if (!controls)
        return;
    FillRect(m_r, 0, 0, W, 110, RGBA(0, 0, 0, 150));
    FillRect(m_r, 0, H - 190, W, 190, RGBA(0, 0, 0, 170));
    m_font.Draw(m_r, 70, 36, m_font.Ellipsize(m_playerTitle, 34, W - 400), 34, C_TEXT);
    static const char *const kStateLabels[] = {"Trailer", "Paused", "Ended"};
    int stateLabel = st == VIDEO_PAUSED ? 1 : st == VIDEO_ENDED ? 2 : 0;
    m_font.DrawRight(m_r, W - 70, 42, T(kStateLabels[stateLabel]), 26, C_DIM);
    int64_t pos = VideoPositionMs(), dur = VideoDurationMs();
    if (dur <= 0 && m_playerVideo.duration > 0)
        dur = (int64_t)(m_playerVideo.duration * 1000);
    std::string times = ClockText(pos) + " / " + (dur > 0 ? ClockText(dur) : std::string("--:--"));
    int tw = m_font.Measure(times, 24);
    DrawProgressBar(70, H - 150, W - 140 - tw - 30, 10, dur > 0 ? (double)pos / dur : 0, C_ACCENT);
    m_font.DrawRight(m_r, W - 70, H - 162, times, 24, C_TEXT);
    std::vector<std::pair<IconKind, std::string>> hints;
    static const char *const kPlayLabels[] = {"Pause", "Play", "Play again"};
    int playLabel = st == VIDEO_ENDED ? 2 : st == VIDEO_PAUSED ? 1 : 0;
    hints.push_back(std::make_pair(ICON_CROSS, std::string(kPlayLabels[playLabel])));
    hints.push_back(std::make_pair(ICON_TEXT, std::string("L1/R1|") + "-10 s / +10 s"));
    hints.push_back(std::make_pair(ICON_CIRCLE, std::string("Close")));
    DrawFooter(hints);
}

void Ui::DrawSettings()
{
    DrawHeader("Settings");
    std::vector<SettingRow> rows = BuildSettings();
    SettingsFixView(rows);
    int x = LIST_X + 30, y = LIST_Y + 20, w = 1100;
    const int bottom = LIST_Y + LIST_H - 20;
    int ry = y, shown = 0;
    for (int idx = m_settingsScroll; idx < (int)rows.size(); idx++)
    {
        const SettingRow &row = rows[idx];
        int rh = SettingsRowHeight(row);
        if (ry + rh > bottom)
            break;
        if (row.kind == ROW_HEADER && idx + 1 < (int)rows.size() && ry + rh + SettingsRowHeight(rows[idx + 1]) > bottom)
            break; // a section title isn't left alone at the bottom
        shown++;
        bool sel = idx == m_settingsCursor;
        if (row.kind == ROW_HEADER || row.kind == ROW_HEADER_TOGGLE)
        {
            // Section title: a rule runs from the text to the right edge (the Advanced one is a button with an arrow).
            if (sel)
                DrawFocus(x, ry + 4, w, rh - 12);
            std::string title = m_font.Ellipsize(T(row.label.c_str()), 24, 500);
            int cy = ry + rh / 2 + (row.kind == ROW_HEADER_TOGGLE ? -2 : 4), tw = m_font.Measure(title, 24);
            m_font.Draw(m_r, x + 20, cy - m_font.LineHeight(24) / 2, title, 24, C_ACCENT);
            int lineX = x + 20 + tw + 20, lineEnd = x + w - 20;
            if (row.kind == ROW_HEADER_TOGGLE)
            {
                std::string state = m_font.Ellipsize(T(row.value.c_str()), 24, 300);
                lineEnd -= m_font.Measure(state, 24) + 50;
                m_font.DrawRight(m_r, x + w - 50, cy - m_font.LineHeight(24) / 2, state, 24, C_DIM);
                int ax = x + w - 36; // arrow: right when folded, down when unfolded
                for (int i = 0; i < 6; i++)
                    if (m_showAdvanced)
                        FillRect(m_r, ax - 6 + i, cy - 3 + i, 13 - 2 * i, 1, C_DIM);
                    else
                        FillRect(m_r, ax - 3 + i, cy - 6 + i, 1, 13 - 2 * i, C_DIM);
            }
            if (lineEnd > lineX)
                FillRect(m_r, lineX, cy, lineEnd - lineX, 2, RGBA(255, 255, 255, 40));
            ry += rh;
            continue;
        }
        if (sel)
            DrawFocus(x, ry, w, rh - 6);
        // Value on the right (never more than 45% of the row), label gets the rest.
        std::string value = row.value.empty() ? "" : m_font.Ellipsize(T(row.value.c_str()), 28, (w - 40) * 45 / 100);
        Rgba vc = row.value == "On" ? C_GOOD : row.value == "Off" ? C_DIM : C_ACCENT;
        int vx = x + w - 20;
        if (row.kind == ROW_OPEN)
        {
            m_font.DrawRight(m_r, vx, ry + 8, "\xE2\x80\xBA", 34, sel ? C_TEXT : C_DIM); // opens: ›
            vx -= 30;
        }
        if (!value.empty())
            m_font.DrawRight(m_r, vx, ry + 10, value, 28, vc);
        int labelW = vx - (value.empty() ? 0 : m_font.Measure(value, 28) + 30) - (x + 20);
        m_font.Draw(m_r, x + 20, ry + 10, T(row.label.c_str()), 28, C_TEXT, labelW);
        ry += rh;
    }
    DrawScrollbar((int)rows.size(), m_settingsScroll, shown, x, y, w, bottom - y);

    int hx = x + w + 50, hw = LIST_X + LIST_W - 40 - hx;
    if (m_settingsCursor < (int)rows.size())
    {
        m_font.Draw(m_r, hx, y + 10, T(rows[m_settingsCursor].label.c_str()), 32, C_TEXT, hw);
        DrawWrapped(hx, y + 64, T(rows[m_settingsCursor].help.c_str()), 24, C_DIM, hw, 8);
    }
    m_font.Draw(m_r, hx, LIST_Y + LIST_H - 140, TF("Config: {0}", {"/user/data/FPKGi/config.json"}), 20, C_NEUTRAL, hw);
    if (LogFileEnabled())
        m_font.Draw(m_r, hx, LIST_Y + LIST_H - 108, TF("Log: {0}", {LOG_FILE}), 20, C_NEUTRAL, hw);
    m_font.Draw(m_r, hx, LIST_Y + LIST_H - 76, TF("Downloads: {0}", {g_config.downloadPath}), 20, C_NEUTRAL, hw);

    std::vector<std::pair<IconKind, std::string>> hints;
    hints.push_back(std::make_pair(ICON_CROSS, std::string("Change / Open")));
    hints.push_back(std::make_pair(ICON_CIRCLE, std::string("Back")));
    DrawFooter(hints);
}

void Ui::DrawDisks()
{
    DrawHeader("Storage");
    int x = LIST_X + 50, y = LIST_Y + 40, w = 1100;
    if (m_disks.empty())
        m_font.Draw(m_r, x, y, T("No storage information available."), 32, C_TEXT);
    for (auto &d : m_disks)
    {
        double used = d.total > 0 ? 1.0 - (double)d.free / d.total : 0;
        bool low = d.total > 0 && (double)d.free / d.total < 0.10;
        std::string name = d.mount == "/user" ? std::string(T("Internal storage (/user)")) : d.mount;
        m_font.Draw(m_r, x, y, name, 30, C_TEXT);
        m_font.DrawRight(m_r, x + w, y, d.fsType, 24, C_DIM);
        DrawProgressBar(x, y + 48, w, 22, used, low ? C_BAD : C_ACCENT);
        m_font.Draw(m_r, x, y + 80, TF("{0} free of {1}", {FormatBytes(d.free), FormatBytes(d.total)}), 24, low ? C_WARN : C_DIM);
        if (low)
            m_font.DrawRight(m_r, x + w, y + 80, T("Low space"), 24, C_WARN);
        y += 140;
        if (y > LIST_Y + LIST_H - 140)
            break;
    }
    DrawWrapped(LIST_X + 1220, LIST_Y + 40,
                T("Space only: the PS4 doesn't give apps access to drive health (SMART) data. Defragmenting isn't offered: the "
                  "console's filesystem has no safe way to do it from an app."),
                24, C_DIM, 520, 10);

    std::vector<std::pair<IconKind, std::string>> hints;
    hints.push_back(std::make_pair(ICON_CIRCLE, std::string("Back")));
    DrawFooter(hints);
}

void Ui::DrawCredits()
{
    DrawHeader("Controls & credits");

    // Left: controls
    int x = LIST_X + 50, y = LIST_Y + 40;
    m_font.Draw(m_r, x, y, T("Controls"), 34, C_TEXT);
    y += 60;
    struct Ctl
    {
        IconKind icon;
        const char *iconText;
        const char *text;
    };
    const Ctl controls[] = {
        {ICON_CROSS, "", "Install (list) / open game (Updates, DLCs)"},
        {ICON_SQUARE, "", "Details  -  in a game: install needed updates / all DLCs"},
        {ICON_TRIANGLE, "", "Search & filters (lists) / details (game view)"},
        {ICON_CIRCLE, "", "Back  -  in the list: clear the filters, then twice: exit"},
        {ICON_TEXT, "OPTIONS", "Settings (press again to close)"},
        {ICON_TEXT, "TOUCHPAD", "Download queue"},
        {ICON_TEXT, "L1/R1", "Change tab"},
        {ICON_TEXT, "L2/R2", "Page up / down (also left / right)"},
    };
    // The credits are centred on the right; the control texts may take the room up to their widest line
    // (translations are longer): they shrink a little before they get cut.
    int cx = LIST_X + 1320;
    const char *lines[] = {"FPKGi V2", "Native C++ / SDL2 rewrite of FPKGi 1.10", "", "V2 by DontCryAndPlay", "",
                           "FPKGi and UnityOrbisBridge by ItsJokerZz", "Thanks to Bucanero, nobodo,", "RetroGamer74, Lapy055",
                           "and the OOSDK (OpenOrbis) Discord", "", "OpenOrbis toolchain, SDL2, stb_truetype,", "libcurl, polarssl,",
                           "Noto Sans, Noto Sans CJK (text)", "DejaVu Sans (button glyphs)"};
    int creditW = 0;
    for (size_t i = 1; i < sizeof(lines) / sizeof(lines[0]); i++)
        creditW = std::max(creditW, m_font.Measure(T(lines[i]), 26));
    int ctlW = std::max(700, cx - creditW / 2 - 30 - (x + 150));
    for (auto &c : controls)
    {
        int iconW = c.icon == ICON_TEXT ? m_font.Measure(c.iconText, 20) + 16 : 34;
        DrawIcon(x + iconW / 2, y + 17, c.icon, c.iconText);
        std::string text = T(c.text);
        int size = 24;
        while (size > 19 && m_font.Measure(text, size) > ctlW)
            size--;
        m_font.Draw(m_r, x + 150, y + (24 - size) / 2 + 1, text, size, C_DIM, ctlW);
        y += 52;
    }

    // Right: credits
    y = LIST_Y + 40;
    for (size_t i = 0; i < sizeof(lines) / sizeof(lines[0]); i++)
    {
        int size = i == 0 ? 46 : 26;
        m_font.DrawCentered(m_r, cx, y, T(lines[i]), size, i == 0 ? C_TEXT : (i == 3 ? C_ACCENT : C_DIM));
        y += i == 0 ? 66 : 40;
    }
    std::vector<std::pair<IconKind, std::string>> hints;
    hints.push_back(std::make_pair(ICON_CIRCLE, std::string("Back")));
    DrawFooter(hints);
}

void Ui::DrawConfirm(int parts)
{
    if (!m_confirm.options.empty() || !m_confirm.checks.empty())
    {
        DrawChoices(parts);
        return;
    }
    if (!(parts & CONFIRM_STATIC))
        return; // nothing in a Yes/No dialog changes while it is open
    FillRect(m_r, 0, 0, W, H, RGBA(0, 0, 0, 150));
    // Each paragraph may take up to 3 lines (CJK and long translations).
    std::vector<std::vector<std::string>> paras;
    int visual = 0;
    for (auto &line : m_confirm.lines)
    {
        paras.push_back(WrapText(m_font, line, 26, 1100 - 80, 3));
        visual += (int)paras.back().size();
    }
    int w = 1100, h = 140 + visual * 34 + (int)paras.size() * 10 + 90;
    int x = (W - w) / 2, y = (H - h) / 2;
    if (m_theme == TH_PS5)
    {
        FillRoundRect(m_r, x, y, w, h, 28, RGBA(36, 38, 46, 250));
        OutlineRoundRect(m_r, x, y, w, h, 28, RGBA(255, 255, 255, 70), 2);
    }
    else
    {
        FillRect(m_r, x, y, w, h, C_PANEL);
        OutlineRect(m_r, x, y, w, h, m_theme == TH_PS4 ? RGBA(190, 225, 255) : C_ACCENT, 3);
    }
    m_font.Draw(m_r, x + 40, y + 30, m_confirm.title, 36, C_TEXT, w - 80);
    int ly = y + 100;
    for (auto &para : paras)
    {
        for (auto &line : para)
        {
            m_font.Draw(m_r, x + 40, ly, line, 26, C_DIM, w - 80);
            ly += 34;
        }
        ly += 10;
    }
    int hx = x + 40;
    if (m_confirm.info)
        DrawHint(hx, y + h - 70, ICON_CROSS, "Got it");
    else
    {
        hx = DrawHint(hx, y + h - 70, ICON_CROSS, "Yes");
        DrawHint(hx, y + h - 70, ICON_CIRCLE, "No");
    }
}

// The confirm dialog with a list of choices, or a checklist with a total and an "Add to queue" row.
void Ui::DrawChoices(int parts)
{
    Confirm &c = m_confirm;
    bool list = !c.options.empty();
    const int w = 1100, rowH = list ? 64 : 52, maxRows = list ? 6 : 9;
    int rows = list ? (int)c.options.size() : (int)c.checks.size(); // the "Add to queue" row is drawn apart
    int shown = std::min(rows, maxRows);
    // Keep the cursor in view (the checklist's last row is the button, always visible).
    if (c.cursor < rows)
    {
        if (c.cursor < c.scroll)
            c.scroll = c.cursor;
        if (c.cursor >= c.scroll + shown)
            c.scroll = c.cursor - shown + 1;
    }
    std::vector<std::vector<std::string>> paras;
    int visual = 0;
    for (auto &line : c.lines)
    {
        paras.push_back(WrapText(m_font, line, 26, w - 80, 3));
        visual += (int)paras.back().size();
    }
    int h = 100 + visual * 34 + (int)paras.size() * 10 + 10 + shown * rowH + (list ? 0 : 50 + rowH + 10) + 80;
    int x = (W - w) / 2, y = (H - h) / 2;
    int ly = y + 100;
    for (auto &para : paras)
        ly += (int)para.size() * 34 + 10;
    ly += 10;
    if (parts & CONFIRM_STATIC)
    {
        FillRect(m_r, 0, 0, W, H, RGBA(0, 0, 0, 150));
        if (m_theme == TH_PS5)
        {
            FillRoundRect(m_r, x, y, w, h, 28, RGBA(36, 38, 46, 250));
            OutlineRoundRect(m_r, x, y, w, h, 28, RGBA(255, 255, 255, 70), 2);
        }
        else
        {
            FillRect(m_r, x, y, w, h, C_PANEL);
            OutlineRect(m_r, x, y, w, h, m_theme == TH_PS4 ? RGBA(190, 225, 255) : C_ACCENT, 3);
        }
        m_font.Draw(m_r, x + 40, y + 30, c.title, 36, C_TEXT, w - 80);
        int py = y + 100;
        for (auto &para : paras)
        {
            for (auto &line : para)
            {
                m_font.Draw(m_r, x + 40, py, line, 26, C_DIM, w - 80);
                py += 34;
            }
            py += 10;
        }
    }
    if (!(parts & CONFIRM_LIVE))
        return;
    bool rounded = m_theme != TH_CLASSIC;
    auto rowBox = [&](int ry, int rh, bool focus) {
        Rgba fill = focus ? RGBA(0, 112, 220, 240) : RGBA(255, 255, 255, 18);
        if (rounded)
            FillRoundRect(m_r, x + 30, ry, w - 60, rh - 8, m_theme == TH_PS5 ? (rh - 8) / 2 : 10, fill);
        else
            FillRect(m_r, x + 30, ry, w - 60, rh - 8, fill);
    };
    int listTop = ly;
    for (int i = c.scroll; i < c.scroll + shown && i < rows; i++)
    {
        bool focus = c.cursor == i;
        rowBox(ly, rowH, focus);
        int tx = x + 60, cy = ly + (rowH - 8) / 2;
        std::string size = list ? c.optionSizes[i] : !c.checkNotes.empty() ? c.checkNotes[i] : FormatBytes(c.checkBytes[i]);
        int sizeW = size.empty() ? 0 : m_font.Measure(size, 24);
        if (!list)
        {
            // Tick box.
            OutlineRect(m_r, tx, cy - 13, 26, 26, focus ? C_TEXT : C_DIM, 2);
            if (c.checked[i])
                m_font.DrawCentered(m_r, tx + 13, cy - 16, "\xE2\x9C\x93", 26, C_TEXT);
            tx += 44;
        }
        int ts = list ? 28 : 24;
        m_font.Draw(m_r, tx, cy - m_font.LineHeight(ts) / 2, list ? c.options[i] : c.checks[i], ts,
                    !list && !c.checked[i] && !focus ? C_DIM : C_TEXT, x + w - 60 - tx - (sizeW ? sizeW + 30 : 10));
        if (sizeW)
            m_font.Draw(m_r, x + w - 60 - sizeW, cy - m_font.LineHeight(24) / 2, size, 24, focus ? C_TEXT : C_DIM);
        ly += rowH;
    }
    if (rows > shown)
        DrawScrollbar(rows, c.scroll, shown, x + 30, listTop, m_theme == TH_PS5 ? w - 66 : w - 42, shown * rowH);
    if (!list)
    {
        uint64_t total = c.baseBytes;
        int picked = 0;
        for (size_t i = 0; i < c.checks.size(); i++)
            if (c.checked[i])
            {
                total += c.checkBytes[i];
                picked++;
            }
        std::string sum = TN(picked, "{0} selected", "{0} selected");
        if (c.checkNotes.empty())
            sum += "  \xE2\x80\xA2  " + TF("Total: {0}", {FormatBytes(total)});
        m_font.Draw(m_r, x + 60, ly + 10, sum, 26, C_TEXT, w - 120);
        ly += 50;
        bool focus = c.cursor == rows;
        rowBox(ly, rowH + 10, focus);
        int cy = ly + (rowH + 2) / 2;
        if (focus)
            DrawIcon(x + 80, cy, ICON_CROSS, "");
        m_font.Draw(m_r, x + 120, cy - m_font.LineHeight(28) / 2, T(c.checkButton.empty() ? "Add to queue" : c.checkButton.c_str()), 28,
                    C_TEXT, w - 200);
    }
    int hx = x + 40;
    bool onButton = list || c.cursor >= rows;
    hx = DrawHint(hx, y + h - 70, ICON_CROSS, onButton ? "Select" : "Tick / untick");
    DrawHint(hx, y + h - 70, ICON_CIRCLE, !list && !c.checkButton.empty() ? "Cancel" : "Back");
}

void Ui::DrawToast()
{
    if (m_toast.empty() || NowMs() > m_toastUntil)
        return;
    int w = m_font.Measure(m_toast, 28) + 60;
    if (w > 1500)
        w = 1500;
    int x = (W - w) / 2, y = 890;
    if (m_theme == TH_PS5)
        FillRoundRect(m_r, x, y, w, 60, 30, RGBA(235, 237, 242, 245));
    else
    {
        FillRect(m_r, x, y, w, 60, RGBA(30, 34, 48, 240));
        OutlineRect(m_r, x, y, w, 60, m_theme == TH_PS4 ? RGBA(190, 225, 255) : C_ACCENT, 2);
    }
    m_font.Draw(m_r, x + 30, y + 12, m_toast, 28, m_theme == TH_PS5 ? RGBA(16, 18, 24) : C_TEXT, w - 60);
}

// Background (static layer or drawn), the current screen and the mini status: everything under
// the toast and the dialogs. t1/t2 split the time into layer / copy / content for the Render line.
void Ui::DrawScene(uint64_t &t1, uint64_t &t2)
{
    if (m_screen == SCR_PLAYER)
    {
        // Black screen and the picture: no background layer or waves to compose first.
        t1 = t2 = SDL_GetPerformanceCounter();
        UI_TRACE("render: screen 10 (player)");
        DrawPlayer();
        return;
    }
    bool panel = m_theme != TH_CLASSIC && (m_screen == SCR_DETAILS || m_screen == SCR_DOWNLOADS || m_screen == SCR_SETTINGS ||
                                           m_screen == SCR_DISKS || m_screen == SCR_CREDITS || m_screen == SCR_FILTERS ||
                                           m_screen == SCR_KEYBOARD);
    bool ps4Direct = m_theme == TH_PS4 && m_wave[0] && m_wave[1] && m_wave[2];
    if (!ps4Direct)
    {
        // Everything static for this screen goes in the layer; rebuilt only when its key changes.
        int visibleRows = 0;
        if (m_screen == SCR_BROWSE && m_theme != TH_CLASSIC)
        {
            const TabView &v = m_views[m_tab];
            bool grouped = m_tab == TAB_UPDATES || m_tab == TAB_DLCS;
            int count = grouped ? (int)v.groups.size() : (int)v.items.size();
            visibleRows = std::max(0, std::min(m_lay.rows, count - v.scroll));
        }
        bool card = m_lay.card && (m_screen == SCR_BROWSE || m_screen == SCR_GAME);
        char key[96];
        snprintf(key, sizeof(key), "%d|%d|%d|%d|%d|%d|%p|%p", (int)m_theme, (int)m_screen, panel, card, visibleRows,
                 m_theme == TH_PS4 ? m_waveOff % W : 0, (void *)m_base, (void *)m_themeBg);
        if (key != m_layerKey || !m_layer)
        {
            ComposeLayer(key, panel);
            m_tRecompose++;
        }
    }
    t1 = SDL_GetPerformanceCounter();
    if (ps4Direct)
        DrawPs4Background(panel);
    else if (m_layer)
        RRenderCopy(m_r, m_layer, nullptr, nullptr);
    else
    {
        m_cardBaked = m_rowsBaked = false;
        DrawBackground();
        if (panel)
            DrawPanel(LIST_X, LIST_Y, LIST_W, LIST_H);
    }
    t2 = SDL_GetPerformanceCounter();

    {
        static const char *kNames[] = {"loading", "browse", "game", "details", "downloads", "settings", "disks", "credits", "filters", "keyboard", "player"};
        char what[48];
        snprintf(what, sizeof(what), "render: screen %d (%s)", (int)m_screen,
                 (int)m_screen >= 0 && (int)m_screen < 11 ? kNames[(int)m_screen] : "?");
        UI_TRACE(what);
    }
    switch (m_screen)
    {
    case SCR_LOADING: DrawLoading(); break;
    case SCR_BROWSE: DrawBrowse(); break;
    case SCR_GAME: DrawGame(); break;
    case SCR_DETAILS: DrawDetails(); break;
    case SCR_DOWNLOADS: DrawDownloads(); break;
    case SCR_SETTINGS: DrawSettings(); break;
    case SCR_DISKS: DrawDisks(); break;
    case SCR_CREDITS: DrawCredits(); break;
    case SCR_FILTERS: DrawFilters(); break;
    case SCR_KEYBOARD: DrawKeyboard(); break;
    case SCR_PLAYER: DrawPlayer(); break;
    }
    UI_TRACE("render: mini status");
    if (m_screen != SCR_DOWNLOADS && m_screen != SCR_LOADING && m_screen != SCR_PLAYER)
        DrawMiniStatus();
}

void Ui::Render()
{
    GpuFrameBegin();
    m_animating = false;
    m_spinner = false;
    m_frameStatus = TasksGetStatus();
    uint64_t t0 = SDL_GetPerformanceCounter();
    UI_TRACE("render: background");
    uint64_t t1 = t0, t2 = t0;
    // CPU renderer with a dialog open: the scene behind it is frozen in m_backdrop (see there).
    bool useBackdrop = m_confirm.active && !RenderGpuActive();
    char bdKey[64];
    snprintf(bdKey, sizeof(bdKey), "%d|%d|%d", m_confirmGen, (int)m_screen, (int)m_theme);
    if (!useBackdrop || bdKey != m_backdropKey)
    {
        if (m_backdrop)
            RDestroyTexture(m_backdrop);
        m_backdrop = nullptr;
        m_backdropKey.clear();
    }
    if (m_backdrop)
    {
        UI_TRACE("render: dialog backdrop");
        RRenderCopy(m_r, m_backdrop, nullptr, nullptr);
        t1 = t2 = SDL_GetPerformanceCounter();
    }
    else
    {
        DrawScene(t1, t2);
        if (useBackdrop)
        {
            UI_TRACE("render: dialog backdrop (compose)");
            DrawConfirm(CONFIRM_STATIC);
            SDL_Surface *fs = FrameSurface(m_window);
            m_backdrop = fs ? RCreateTextureFromSurface(m_r, fs) : nullptr;
            if (m_backdrop)
            {
                RSetTextureBlendMode(m_backdrop, SDL_BLENDMODE_NONE);
                m_backdropKey = bdKey;
            }
        }
    }
    UI_TRACE("render: toast/confirm");
    uint64_t td = SDL_GetPerformanceCounter();
    if (m_confirm.active)
        DrawConfirm(m_backdrop ? CONFIRM_LIVE : CONFIRM_STATIC | CONFIRM_LIVE);
    DrawToast();
    m_tDialog += SDL_GetPerformanceCounter() - td;

    // Short fade-in on screen changes (skipped while downloading: a full-screen blend per frame).
    int64_t now = NowMs();
    if ((int)m_screen != m_lastDrawnScreen)
    {
        if (m_lastDrawnScreen >= 0 && !m_frameStatus.active)
            m_fadeStart = now;
        m_lastDrawnScreen = (int)m_screen;
    }
    const int64_t kFadeMs = 160;
    if (m_fadeStart && now - m_fadeStart < kFadeMs)
    {
        int alpha = (int)(170 * (kFadeMs - (now - m_fadeStart)) / kFadeMs);
        FillRect(m_r, 0, 0, W, H, RGBA(0, 0, 0, (uint8_t)alpha));
        m_animating = true;
    }

    uint64_t t3 = SDL_GetPerformanceCounter();
    UI_TRACE("render: SDL_UpdateWindowSurface");
    GpuFrameAnimating(m_animating);
    PresentFrame(m_window);
    UI_TRACE("render: done");
    uint64_t t4 = SDL_GetPerformanceCounter();
    m_tLayer += t1 - t0;
    m_tCopy += t2 - t1;
    m_tContent += t3 - t2;
    m_tPresent += t4 - t3;
    m_tFrames++;
    if (m_animating)
        m_tAnimFrames++;
    if (m_spinner)
        m_tSpinFrames++;
    if (!m_tSince)
        m_tSince = now;
    if (now - m_tSince >= 10000)
    {
        double f = 1000.0 / (double)SDL_GetPerformanceFrequency() / m_tFrames;
        LogFmt(LOG_INFO, "Render: %d frames in %.1f s (%d layer rebuilds, %d animating, %d with a spinner); per frame: layer %.1f ms, "
                         "copy %.1f ms, content %.1f ms (dialog/toast %.1f), present %.1f ms (theme %d, screen %d%s)",
               m_tFrames, (now - m_tSince) / 1000.0, m_tRecompose, m_tAnimFrames, m_tSpinFrames, m_tLayer * f, m_tCopy * f, m_tContent * f,
               m_tDialog * f, m_tPresent * f, (int)m_theme, (int)m_screen, m_confirm.active ? " with a dialog" : "");
        m_tLayer = m_tCopy = m_tContent = m_tPresent = m_tDialog = 0;
        m_tFrames = m_tRecompose = m_tAnimFrames = m_tSpinFrames = 0;
        m_tSince = now;
    }
}

void Ui::ComposeLayer(const std::string &key, bool panel)
{
    m_layerKey = key;
    m_cardBaked = m_rowsBaked = false;
    if (!m_layer && !m_layerFailed)
    {
        // Same pixel format as the window surface, so the per-frame copy is a plain row memcpy
        // (SDL_BlitCopy) instead of a per-pixel conversion.
        SDL_Surface *ws = FrameSurface(m_window);
        Uint32 fmt = ws && ws->format ? ws->format->format : SDL_PIXELFORMAT_ARGB8888;
        LogFmt(LOG_INFO, "Window surface: %dx%d %s (pitch %d); static layer in the same format", ws ? ws->w : 0, ws ? ws->h : 0,
               SDL_GetPixelFormatName(fmt), ws ? ws->pitch : 0);
        m_layer = RCreateTexture(m_r, fmt, SDL_TEXTUREACCESS_TARGET, W, H);
        if (m_layer)
            RSetTextureBlendMode(m_layer, SDL_BLENDMODE_NONE);
        else
        {
            m_layerFailed = true;
            LogFmt(LOG_WARN, "Static layer unavailable (%s): drawing everything every frame.", SDL_GetError());
        }
    }
    if (!m_layer || RSetRenderTarget(m_r, m_layer) != 0)
    {
        if (m_layer)
        {
            LogFmt(LOG_WARN, "SDL_SetRenderTarget failed (%s): drawing everything every frame.", SDL_GetError());
            RDestroyTexture(m_layer);
            m_layer = nullptr;
            m_layerFailed = true;
        }
        return;
    }
    DrawBackground();
    if (panel)
        DrawPanel(LIST_X, LIST_Y, LIST_W, LIST_H);
    DrawStaticFrames();
    RSetRenderTarget(m_r, nullptr);
}

// Panels and row frames that don't move: the game card panel and the browse list's row frames.
void Ui::DrawStaticFrames()
{
    if (m_lay.card && (m_screen == SCR_BROWSE || m_screen == SCR_GAME))
    {
        DrawPanel(m_lay.cardX, m_lay.cardY, m_lay.cardW, m_lay.cardH);
        m_cardBaked = true;
    }
    if (m_screen == SCR_BROWSE && m_theme != TH_CLASSIC)
    {
        const TabView &v = m_views[m_tab];
        bool grouped = m_tab == TAB_UPDATES || m_tab == TAB_DLCS;
        int count = grouped ? (int)v.groups.size() : (int)v.items.size();
        int rowW = m_lay.listW - 30;
        for (int row = 0; row < m_lay.rows && v.scroll + row < count; row++)
            DrawRowFrame(m_lay.listX + 10, m_lay.listY + 11 + row * m_lay.rowH, rowW, m_lay.rowH, false);
        m_rowsBaked = true;
    }
}

void Ui::PollSelfUpdate()
{
    UpdateManifest m;
    std::string message;
    if (!SelfUpdateTake(m, message))
        return;
    bool manual = m_manualUpdateCheck;
    m_manualUpdateCheck = false;
    if (m.version.empty())
    {
        // The check's own messages (selfupdate.cpp stays free of the UI strings): English with a detail at the end.
        if (StartsWith(message, "Update check failed (HTTP "))
            message = TF("Update check failed (HTTP {0})", {message.substr(26, message.size() - 27)});
        else if (StartsWith(message, "Update manifest rejected: "))
            message = TF("Update manifest rejected: {0}", {message.substr(26)});
        else if (StartsWith(message, "FPKGi V2 is up to date ("))
            message = TF("FPKGi V2 is up to date ({0})", {SELF_VERSION});
        if (manual)
            Toast(message, 4000);
        return;
    }
    Item item;
    item.url = m.url;
    item.titleId = "PKGI13337";
    item.name = "FPKGi V2 " + m.version;
    item.version = m.version;
    item.size = m.size;
    item.kind = KIND_HOMEBREW;
    item.selfUpdate = true;
    item.expectSha256 = m.sha256Hex;
    std::vector<std::string> lines;
    lines.push_back(TF("Signed update {0} -> {1} ({2})", {SELF_VERSION, m.version, FormatBytes(m.size)}));
    if (!m.notes.empty())
        lines.push_back(m.notes);
    lines.push_back("Signature checked; the package is verified (sha256) before installing.");
    ShowConfirm("FPKGi V2 update available", lines, [this, item]() {
        TasksEnqueue(item);
        m_downloadsReturn = m_screen;
        m_screen = SCR_DOWNLOADS;
    });
}

void Ui::PrefetchNextPage()
{
    // Covers::Get serves the newest request first, so queueing the next page before the first
    // frame (which asks for the visible rows) loads the visible ones first and this page right after.
    const TabView &v = m_views[m_tab];
    bool grouped = m_tab == TAB_UPDATES || m_tab == TAB_DLCS;
    int count = grouped ? (int)v.groups.size() : (int)v.items.size();
    int from = v.scroll + m_lay.rows, to = std::min(count, v.scroll + 2 * m_lay.rows);
    for (int i = to - 1; i >= from; i--)
        Covers::Get(grouped ? v.groups[i].cover : GetCatalog().items[v.items[i]].coverUrl, m_lay.thumb);
}

void Ui::EnterBrowse()
{
    JoinCatalogLoad();
    m_itemContentId.clear();
    m_dlcInstalled.clear();
    FilterDataStart(); // the filters' index (metadataUrl) on a background thread, once a day
    RebuildViews();
    PrefetchNextPage();
    m_screen = SCR_BROWSE;
    m_dirty = true;
    static bool s_startSound = false;
    if (!s_startSound)
    {
        s_startSound = true;
        UiSoundPlay(UISND_START);
    }
    std::string portal = PortalStatus();
    if (!portal.empty())
        Toast(portal, 6000);
    if (!m_gpuToastShown && GpuFailedLastTime())
    {
        m_gpuToastShown = true;
        Toast("GPU renderer failed last time; using CPU", 5000);
    }
    else if (!m_gpuToastShown && !GpuFallbackReason().empty())
    {
        m_gpuToastShown = true;
        Toast("The GPU renderer couldn't start: using the CPU", 5000);
    }
    if (!g_config.welcomeShown && !m_confirm.active)
        ShowWelcome();
    if (!m_updateCheckStarted)
    {
        m_updateCheckStarted = true;
        StartSelfUpdateCheck(false);
    }
}

void Ui::Run()
{
    LogStep("UI: fonts");
    m_font.SetRenderer(m_r);
    if (!m_font.LoadMemory(AssetData(ASSET_FONT)))
        LogFmt(LOG_CRIT, "Font failed to load: text will be missing.");
    m_font.LoadFallbackMemory(AssetData(ASSET_GLYPH_FONT));
    m_font.SetExtraMemory(I18nCjkFontData());
    LogStep("UI: background");
    LoadBase();
    LogStep("UI: theme");
    ApplyTheme();
    LogStep("UI: covers");
    Covers::Start(m_r);

    LogStep("UI: controller");
    if (SDL_NumJoysticks() > 0)
        m_pad = SDL_JoystickOpen(0);
    LogFmt(m_pad ? LOG_INFO : LOG_WARN, "Controller: %s", m_pad ? "open" : "none yet");
    // Normally the catalog was loaded during the splash: start on the lists directly.
    if (CatalogLoaded())
        EnterBrowse();
    LogStep("UI: main loop");
    StartUiWatchdog();

    while (m_running)
    {
        g_uiLoopCount.fetch_add(1);
        int64_t now = NowMs();
        if (!m_pad && now - m_lastPadCheck > 1000)
        {
            m_lastPadCheck = now;
            if (SDL_NumJoysticks() > 0)
                m_pad = SDL_JoystickOpen(0);
        }

        UI_TRACE("loop: input");
        PollInput();

        UI_TRACE("loop: catalog state");
        if (m_screen == SCR_LOADING)
        {
            if (CatalogLoaded())
                EnterBrowse();
            else if (now - m_lastStatusDraw > 400)
            {
                m_lastStatusDraw = now;
                m_dirty = true;
            }
        }

        UI_TRACE("loop: covers");
        if (Covers::Pump())
            m_dirty = true;
        UI_TRACE("loop: self-update");
        PollSelfUpdate();

        UI_TRACE("loop: search & filters");
        if (m_imeOpen)
        {
            std::string text;
            int r = ImeDialogPoll(text);
            if (r != 0)
            {
                m_imeOpen = false;
                m_dirty = true;
                if (r > 0)
                {
                    while (Utf8Length(text) > (size_t)kSearchMax)
                        text = Utf8DropLast(text);
                    size_t a = text.find_first_not_of(' '), b = text.find_last_not_of(' ');
                    m_filter.text = a == std::string::npos ? "" : text.substr(a, b - a + 1);
                    FiltersChanged();
                }
            }
        }
        if (m_filter.MetaActive() && FilterDataGeneration() != m_filterMetaGen && m_screen != SCR_LOADING)
            ApplyFilters(); // the index or a details page brought data

        UI_TRACE("loop: tasks");
        bool busy = TasksBusy();
        if (busy && now - m_lastStatusDraw > 250)
        {
            m_lastStatusDraw = now;
            m_dirty = true;
        }
        if (busy != m_wasBusy)
        {
            m_wasBusy = busy;
            m_dirty = true;
        }
        TaskStatus st = TasksGetStatus();
        if (st.done != m_lastDone || st.failed != m_lastFailed)
        {
            // Something got installed or failed: refresh the installed state.
            if (st.done != m_lastDone)
            {
                RefreshInstalledState();
                m_installRefreshes = 2; // again after 8 s and 30 s: appmeta may change after the package is in place
                m_nextInstallRefresh = now + 8000;
            }
            if (!st.history.empty())
                Toast(HistoryText(st.history.front()), 3500);
            m_lastDone = st.done;
            m_lastFailed = st.failed;
        }
        if (m_installRefreshes > 0 && now >= m_nextInstallRefresh && !m_confirm.active)
        {
            m_installRefreshes--;
            m_nextInstallRefresh = now + 22000;
            RefreshInstalledState();
        }

        if (!m_toast.empty() && now > m_toastUntil)
        {
            m_toast.clear();
            m_dirty = true;
        }

        // PS4 waves drift and PS4/PS5 focus easing need frames even without input.
        if (m_spinner && now - m_lastSpinFrame >= 33)
        {
            m_lastSpinFrame = now;
            m_dirty = true;
        }
        // PS4 waves: the offset follows a monotonic clock (~24 px/s), so it never jumps or depends on
        // tabs or input; a frame is forced at 15 fps (10 while downloading) to keep them moving.
        bool waves = m_theme == TH_PS4;
        if (waves)
            m_waveOff = (int)((NowMs() / 42) % W); // NowMs: SDL_GetTicks barely advances on the PS4 port
        // Animations (focus ease, fades) at most ~60 fps; waves at 15 (10 while downloading). With the vblank wait in the present the next frame
        // starts at once (the 16 ms rule plus the 16 ms idle sleep below gave a 19.6 ms period, 52 frames a second, in the console log).
        if ((m_animating && (GpuVblankActive() || now - m_lastFrameMs >= 16)) || (waves && now - m_lastAnimFrame >= (busy ? 100 : 66)))
        {
            m_lastAnimFrame = now;
            m_dirty = true;
        }

        if (m_restPending && now - m_selChangeMs >= kSelectionRestMs)
        {
            m_restPending = false;
            m_dirty = true;
        }
        UI_TRACE("loop: render?");
        // download_options.txt ui_idle=1: while downloading and untouched, ~1 frame/s (diagnostics).
        if (m_dirty && DownloadUiIdle() && now - m_lastInputMs > 3000 && now - m_lastFrameMs < 1000 && !m_confirm.active &&
            m_screen != SCR_DETAILS && m_screen != SCR_DOWNLOADS) // progress is being watched there
            m_dirty = false;
        if (m_dirty)
        {
            m_dirty = false;
            m_lastFrameMs = now;
            Render();
            static bool firstFrame = true;
            if (firstFrame)
            {
                firstFrame = false;
                LogFmt(LOG_INFO, "First UI frame drawn");
            }
        }
        else
            SDL_Delay(16);
#ifdef HOST_SMOKE
        if (!HostSmokeTick(m_window))
            m_running = false;
#endif
    }
}
} // namespace

void RunUi(SDL_Window *window, SDL_Renderer *renderer)
{
    Ui ui(window, renderer);
    ui.Run();
}
