# Collects the English UI strings (the translation keys) into assets/lang/en.json and reports
# what each translation is missing or has extra. Keys: every string literal in the UI sources that
# reads as text (logs, traces, paths, format strings and identifiers excluded), plus T()/TF() keys
# and TN() plural pairs (keyed by the "other" form). en.json maps each key to itself.
# usage: python3 tools/i18n_extract.py [--check]
import json, os, re, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FILES = ["ui.cpp", "splash.cpp", "tasks.cpp", "installer.cpp", "portal.cpp", "http.cpp", "content.cpp", "main.cpp"]
# Shown through T() at display time but defined elsewhere (updates_eval.cpp builds its reasons from
# fragments, which stay English/technical; only the verdict labels are translated).
EXTRA = ["Needed", "Recommended", "Installed", "Not needed", "Backport (not needed)", "Duplicate", "Not for your FW",
         "FW", "unknown", "not set", "Tabs", "Downloading {0}%", "Installing {0}%",
         "File", "Updated", "Ready to play", "DLC", "The console keeps installing; FPKGi stops following it.",
         # updates_eval.cpp's reasons (UpdateEval::reasonKey, shown with TFv)
         "Needs FW {0}, console is on {1}", "Same v{0} as another entry", "Console already has v{0}",
         "Base game package is already v{0}", "Superseded by v{0} (updates are cumulative)",
         "Latest update, same [{0}] build as the game", "Latest update for this game",
         "Latest update, backport build [{0}]: only build available", "Latest update; build differs from the game in the list",
         "Another build of v{0} fits better"]  # "Tabs": the label of the "L1/R1|Tabs" hint
STOP = re.compile(r"^(sce|catalog loader|task worker|ui watchdog|memory benchmark|self-update check|cover|FPKGi-device|FPKGi/|"
                  r"UnityOrbisBridge|options set|FPKGi V2 $|FPKGi$|V2$)")
SKIP_LINE = re.compile(r"LogFmt|printAndLogFmt|UI_TRACE|LogStep|#include|static_assert|snprintf\(what|sceKernel|"
                       r"Set\(\"|Get\(\"|GetString\(|GetBool\(|Field\(|strcmp|find\(\"|==|!=|StartsWith|kNames|"
                       r"themeKeys|kKbdRows|sortTypes|LOG_FILE|DownloadOptionString")
LIT = re.compile(r'"((?:[^"\\]|\\.)*)"')

def unescape(s):
    return bytes(s, "utf-8").decode("unicode_escape").encode("latin-1").decode("utf-8")

def is_text(s):
    if len(s) < 2 or not re.search(r"[A-Za-z]", s) or "%" in s:
        return False
    if re.fullmatch(r"[a-z0-9_.\-]+", s):           # identifiers, keys
        return False
    if s.startswith("/") or "://" in s or s.endswith(".json") or s.endswith(".pkg"):
        return False
    if re.fullmatch(r"[A-Z0-9_]+", s) and s not in ("USA",):  # constants like EUR, CUSA
        return False
    if re.match(r"^[A-Z0-9/]+\|", s):                # "L1/R1|Tabs" hints: only the label ("Tabs") is a key
        return False
    if s.endswith("="):                              # URL parameters ("w=")
        return False
    if s != s.strip() or s.startswith("["):  # fragments of composed names/messages
        return False
    if s.startswith("[FPKGiV2]") or s.startswith("X-") or "\\x" in s:
        return False
    return True

def source(name):
    text = open(os.path.join(ROOT, "src", name), encoding="utf-8").read()
    text = re.sub(r"//[^\n]*", "", text)
    return re.sub(r'"\s*\n\s*"', "", text)  # join adjacent literals

keys, plurals = {}, {}
for name in FILES:
    text = source(name)
    for m in re.finditer(r'TN\([^;]*?,\s*"((?:[^"\\]|\\.)*)",\s*"((?:[^"\\]|\\.)*)"\)', text):
        plurals[unescape(m.group(2))] = {"one": unescape(m.group(1)), "other": unescape(m.group(2))}
    for line in text.split("\n"):
        if SKIP_LINE.search(line) and not re.search(r"\bT[FN]?\(", line):
            continue
        for m in LIT.finditer(line):
            s = unescape(m.group(1))
            if is_text(s) and not STOP.search(s) and s not in plurals and all(s != p["one"] for p in plurals.values()):
                keys[s] = s

for e in EXTRA:
    keys[e] = e
out = dict(sorted(keys.items(), key=lambda kv: kv[0].lower()))
out.update({k: v for k, v in sorted(plurals.items())})
path = os.path.join(ROOT, "assets", "lang", "en.json")
json.dump(out, open(path, "w", encoding="utf-8"), ensure_ascii=False, indent=1)
print("%d keys (%d plural) -> %s" % (len(out), len(plurals), path))

if "--check" in sys.argv:
    for f in sorted(os.listdir(os.path.join(ROOT, "assets", "lang"))):
        if f == "en.json" or not f.endswith(".json"):
            continue
        tr = json.load(open(os.path.join(ROOT, "assets", "lang", f), encoding="utf-8"))
        missing = [k for k in out if k not in tr]
        extra = [k for k in tr if k not in out]
        bad = [k for k in out if k in tr and isinstance(out[k], str) and
               sorted(re.findall(r"\{\d\}", k)) != sorted(re.findall(r"\{\d\}", tr[k] if isinstance(tr[k], str) else ""))]
        print("%-12s missing %d, extra %d, placeholder mismatches %d" % (f, len(missing), len(extra), len(bad)))
