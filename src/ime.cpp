// System on-screen keyboard (sceImeDialog) for the search field; see ime.hpp.
#include "ime.hpp"
#include "log.hpp"

#include <orbis/Sysmodule.h>
#include <orbis/UserService.h>
#include <orbis/libkernel.h>
#include <stdint.h>
#include <string.h>

namespace
{
// SceImeDialogParam with 16-bit characters: the toolchain's header uses wchar_t, which is 32-bit here.
struct ImeParam
{
    int32_t userId;
    int32_t type;          // 0 default
    uint64_t supportedLanguages; // 0 = all
    int32_t enterLabel;    // 2 = "Search"
    int32_t inputMethod;   // 0
    void *filter;
    uint32_t option;
    uint32_t maxTextLength;
    uint16_t *inputTextBuffer;
    float posx, posy;
    int32_t horizontalAlignment, verticalAlignment; // 1 = centre
    const uint16_t *placeholder;
    const uint16_t *title;
    int8_t reserved[16];
};
static_assert(sizeof(ImeParam) == 96, "SceImeDialogParam layout");

struct ImeResult
{
    int32_t endStatus; // 0 ok, 1 cancel, 2 aborted
    int8_t reserved[12];
};

typedef int (*FnCommonInit)();
typedef int (*FnInit)(const ImeParam *, const void *);
typedef int (*FnStatus)();
typedef int (*FnResult)(ImeResult *);
typedef int (*FnTerm)();

FnInit s_init;
FnStatus s_status;
FnResult s_result;
FnTerm s_term;
bool s_resolved = false, s_ok = false, s_open = false;
uint16_t s_buffer[128 + 1];
uint16_t s_title[64];

bool Resolve()
{
    if (s_resolved)
        return s_ok;
    s_resolved = true;
    int ret = sceSysmoduleLoadModule(ORBIS_SYSMODULE_IME_DIALOG);
    int common = (int)sceKernelLoadStartModule("/system/common/lib/libSceCommonDialog.sprx", 0, 0, 0, 0, 0);
    int ime = (int)sceKernelLoadStartModule("/system/common/lib/libSceImeDialog.sprx", 0, 0, 0, 0, 0);
    void *commonInit = nullptr;
    if (common >= 0)
        sceKernelDlsym(common, "sceCommonDialogInitialize", &commonInit);
    void *a = nullptr, *b = nullptr, *c = nullptr, *d = nullptr;
    if (ime >= 0)
    {
        sceKernelDlsym(ime, "sceImeDialogInit", &a);
        sceKernelDlsym(ime, "sceImeDialogGetStatus", &b);
        sceKernelDlsym(ime, "sceImeDialogGetResult", &c);
        sceKernelDlsym(ime, "sceImeDialogTerm", &d);
    }
    s_init = (FnInit)a;
    s_status = (FnStatus)b;
    s_result = (FnResult)c;
    s_term = (FnTerm)d;
    int init = commonInit ? ((FnCommonInit)commonInit)() : -1;
    s_ok = s_init && s_status && s_result && s_term && commonInit;
    LogFmt(s_ok ? LOG_INFO : LOG_WARN, "IME dialog: sysmodule 0x%08X, CommonDialog 0x%08X (init 0x%08X), ImeDialog 0x%08X: %s",
           (unsigned)ret, (unsigned)common, (unsigned)init, (unsigned)ime, s_ok ? "ready" : "not available, built-in keyboard");
    return s_ok;
}

// UTF-8 -> UTF-16 (BMP only), at most max units, zero-terminated.
void ToUtf16(const std::string &in, uint16_t *out, size_t max)
{
    size_t n = 0;
    for (size_t i = 0; i < in.size() && n < max;)
    {
        unsigned char c = (unsigned char)in[i];
        int len = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
        unsigned cp = len == 1 ? c : len == 2 ? (c & 0x1F) : len == 3 ? (c & 0x0F) : (c & 0x07);
        for (int k = 1; k < len && i + k < in.size(); k++)
            cp = (cp << 6) | ((unsigned char)in[i + k] & 0x3F);
        i += len;
        if (cp < 0x10000)
            out[n++] = (uint16_t)cp;
    }
    out[n] = 0;
}

std::string FromUtf16(const uint16_t *in, size_t max)
{
    std::string out;
    for (size_t i = 0; i < max && in[i]; i++)
    {
        unsigned cp = in[i];
        if (cp >= 0xD800 && cp <= 0xDFFF)
            continue; // surrogates (emoji...): not for a search
        if (cp < 0x80)
            out += (char)cp;
        else if (cp < 0x800)
        {
            out += (char)(0xC0 | (cp >> 6));
            out += (char)(0x80 | (cp & 0x3F));
        }
        else
        {
            out += (char)(0xE0 | (cp >> 12));
            out += (char)(0x80 | ((cp >> 6) & 0x3F));
            out += (char)(0x80 | (cp & 0x3F));
        }
    }
    return out;
}
} // namespace

bool ImeDialogOpen(const std::string &title, const std::string &text, int maxChars)
{
    if (s_open || !Resolve())
        return false;
    if (maxChars < 1 || maxChars > 128)
        maxChars = 128;
    ToUtf16(text, s_buffer, (size_t)maxChars);
    ToUtf16(title, s_title, sizeof(s_title) / sizeof(s_title[0]) - 1);
    int32_t user = -1;
    sceUserServiceGetInitialUser(&user);
    ImeParam p;
    memset(&p, 0, sizeof(p));
    p.userId = user >= 0 ? user : 254; // 254: everyone
    p.enterLabel = 2;
    p.maxTextLength = (uint32_t)maxChars;
    p.inputTextBuffer = s_buffer;
    p.posx = 1920 / 2;
    p.posy = 1080 / 2;
    p.horizontalAlignment = 1;
    p.verticalAlignment = 1;
    p.title = s_title;
    int ret = s_init(&p, nullptr);
    LogFmt(ret == 0 ? LOG_INFO : LOG_WARN, "IME dialog: sceImeDialogInit (user %d) = 0x%08X", p.userId, (unsigned)ret);
    if (ret != 0)
        return false;
    s_open = true;
    return true;
}

int ImeDialogPoll(std::string &text)
{
    if (!s_open)
        return -1;
    int status = s_status();
    if (status == 1) // running
        return 0;
    ImeResult r;
    memset(&r, 0, sizeof(r));
    int ret = status == 2 ? s_result(&r) : -1;
    s_term();
    s_open = false;
    bool ok = status == 2 && ret == 0 && r.endStatus == 0;
    LogFmt(LOG_INFO, "IME dialog: closed (status %d, result 0x%08X, end %d)", status, (unsigned)ret, (int)r.endStatus);
    if (!ok)
        return -1;
    text = FromUtf16(s_buffer, sizeof(s_buffer) / sizeof(s_buffer[0]) - 1);
    return 1;
}
