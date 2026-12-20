# Validates assets/lang/<code>.json against en.json: valid JSON, same key set, same {n} placeholders,
# plural forms the language needs, technical tokens (BGFT, PKG, config.json...) kept, and glyph
# coverage of the fonts (with --fonts). Exit status 1 when anything is wrong.
# usage: python3 tools/i18n_check.py [--dir DIR] [--fonts] [code ...]   (default: every file in assets/lang)
import json, os, re, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LANG_DIR = os.path.join(ROOT, "assets", "lang")
FONT_DIR = os.path.join(ROOT, "assets", "fonts")

CJK_FONT = {"ja": "NotoSansJP-UI.otf", "ko": "NotoSansKR-UI.otf", "zh-Hans": "NotoSansSC-UI.otf", "zh-Hant": "NotoSansTC-UI.otf"}
# CLDR categories the engine asks for (see PluralCategory in src/i18n.cpp). A plain string is fine
# where only "other" is needed.
PLURALS = {"ru": ["one", "few", "many", "other"], "pl": ["one", "few", "many", "other"],
           "ja": ["other"], "ko": ["other"], "zh-Hans": ["other"], "zh-Hant": ["other"]}
# Tokens that can be localised or dropped; every other technical token of the English key must survive.
OPTIONAL_TOKENS = {"ADD-ON", "ID", "UI", "USA", "DLC", "ADD", "ON"}
MAX_RATIO = 1.8  # warn when a translation is much longer than the English (truncation risk)
WIDE = re.compile(r"[ᄀ-ᇿ⺀-鿿가-힯豈-﫿＀-￯]")


def tokens(text):
    found = set(re.findall(r"\b[A-Z][A-Z0-9\-]+\b", text)) | set(re.findall(r"\b\w+(?:[._]\w+)+\b", text))
    found |= set(re.findall(r"\bL[12]/R[12]\b", text))
    return {t for t in found if t not in OPTIONAL_TOKENS and not re.fullmatch(r"\d+(\.\d+)*", t)}


def flat(value):
    return list(value.values()) if isinstance(value, dict) else [value]


def check(code, en, tr):
    errors, warnings = [], []
    for k in en:
        if k not in tr:
            errors.append("missing key: %r" % k)
    for k in tr:
        if k not in en:
            errors.append("extra key: %r" % k)
    for k, ev in en.items():
        if k not in tr:
            continue
        tv = tr[k]
        if isinstance(ev, dict):
            need = PLURALS.get(code, ["one", "other"])
            if isinstance(tv, str):
                if need != ["other"]:
                    errors.append("%r: plural needs forms %s" % (k, need))
                forms = [tv]
            elif isinstance(tv, dict):
                missing = [f for f in need if f not in tv]
                if missing:
                    errors.append("%r: plural forms missing %s" % (k, missing))
                bad = [f for f in tv if f not in ("zero", "one", "two", "few", "many", "other")]
                if bad:
                    errors.append("%r: unknown plural forms %s" % (k, bad))
                forms = list(tv.values())
            else:
                errors.append("%r: plural must be an object or string" % k)
                continue
            for f in forms:
                if not isinstance(f, str) or "{0}" not in f:
                    errors.append("%r: every form needs {0}: %r" % (k, f))
            continue
        if not isinstance(tv, str) or not tv.strip():
            errors.append("%r: empty or not a string" % k)
            continue
        if sorted(re.findall(r"\{\d+\}", k)) != sorted(re.findall(r"\{\d+\}", tv)):
            errors.append("%r: placeholders differ -> %r" % (k, tv))
        if "%" in tv and "%" not in k:
            errors.append("%r: translation has %% -> %r" % (k, tv))
        if "\n" in tv:
            errors.append("%r: newline in translation" % k)
        if tv != tv.strip():
            warnings.append("%r: leading/trailing space" % k)
        for t in sorted(tokens(k)):
            if t not in tv:
                errors.append("%r: technical token %r not kept -> %r" % (k, t, tv))
        if k in ("L1/R1", "L2/R2", "FPKGi V2", "FW") and tv != k:
            errors.append("%r must stay unchanged -> %r" % (k, tv))
        el = len(k) * (2 if WIDE.search(k) else 1)
        tl = sum(2 if WIDE.match(c) else 1 for c in tv) if code in CJK_FONT else len(tv)
        if len(k) >= 12 and tl > el * MAX_RATIO:
            warnings.append("%r: long (%d vs %d) -> %r" % (k, tl, el, tv))
    return errors, warnings


def cmap_of(path):
    from fontTools.ttLib import TTFont
    return set(TTFont(path).getBestCmap())


def coverage(code, tr):
    used = set()
    for v in tr.values():
        for s in flat(v):
            used |= {ord(c) for c in s}
    fonts = [cmap_of(os.path.join(FONT_DIR, "NotoSans-Regular.ttf")), cmap_of(os.path.join(FONT_DIR, "DejaVuSans-Glyphs.ttf"))]
    if code in CJK_FONT:
        path = os.path.join(FONT_DIR, CJK_FONT[code])
        if os.path.exists(path):
            fonts.append(cmap_of(path))
        else:
            return ["font %s not built yet" % CJK_FONT[code]], used
    missing = sorted(c for c in used if c >= 0x20 and not any(c in f for f in fonts))
    return ["no glyph for U+%04X %s" % (c, chr(c)) for c in missing], used


def main():
    args = sys.argv[1:]
    directory = LANG_DIR
    if "--dir" in args:
        i = args.index("--dir")
        directory = args[i + 1]
        del args[i:i + 2]
    fonts = "--fonts" in args
    codes = [a for a in args if not a.startswith("--")]
    en = json.load(open(os.path.join(LANG_DIR, "en.json"), encoding="utf-8"))
    if not codes:
        codes = sorted(f[:-5] for f in os.listdir(directory) if f.endswith(".json") and f != "en.json")
    failed = False
    for code in codes:
        path = os.path.join(directory, code + ".json")
        try:
            tr = json.load(open(path, encoding="utf-8"))
        except Exception as e:
            print("%-8s INVALID JSON: %s" % (code, e))
            failed = True
            continue
        errors, warnings = check(code, en, tr)
        if fonts:
            cov, used = coverage(code, tr)
            errors += cov
        status = "ok" if not errors else "%d errors" % len(errors)
        print("%-8s %s, %d warnings" % (code, status, len(warnings)))
        for line in errors[:40]:
            print("   ERROR", line)
        for line in warnings[:15]:
            print("   warn ", line)
        failed |= bool(errors)
    sys.exit(1 if failed else 0)


main()
