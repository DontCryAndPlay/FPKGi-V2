# Builds the CJK font subsets (assets/fonts/NotoSans{JP,KR,SC,TC}-UI.otf) from Noto Sans CJK Regular
# (SIL OFL 1.1, see LICENSE-NotoSansCJK.txt). Each subset holds the glyphs that its language file
# (assets/lang/<code>.json) and its own name in Settings use and that NotoSans-Regular lacks, plus the
# language's common characters (kana + JIS X 0208 level 1, KS X 1001 Hangul, GB2312 level 1, Big5 frequent)
# so game descriptions from the store or a catalog show; it is loaded only when that language is active
# (src/i18n.cpp). Rerun after changing a ja/ko/zh file.
# usage: python3 tools/make_cjk_fonts.py [path/to/NotoSansCJK-Regular.ttc]
import json, os, sys
from fontTools import subset
from fontTools.ttLib import TTCollection, TTFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TTC = sys.argv[1] if len(sys.argv) > 1 else "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc"
# code -> (face in the collection, output file, the language's own name shown in Settings)
LANGS = {
    "ja": ("Noto Sans CJK JP", "NotoSansJP-UI.otf", "日本語"),
    "ko": ("Noto Sans CJK KR", "NotoSansKR-UI.otf", "한국어"),
    "zh-Hans": ("Noto Sans CJK SC", "NotoSansSC-UI.otf", "简体中文"),
    "zh-Hant": ("Noto Sans CJK TC", "NotoSansTC-UI.otf", "繁體中文"),
}
KEEP_NAMES = [0, 13, 14]  # the copyright and licence records stay in the subset

def charset(codec, leads, trails=range(0xA1, 0xFF)):
    out = set()
    for a in leads:
        for b in trails:
            try:
                out.add(bytes([a, b]).decode(codec))
            except UnicodeDecodeError:
                pass
    return "".join(sorted(out))


PUNCT = "".join(chr(c) for c in list(range(0x3000, 0x3040)) + list(range(0xFF01, 0xFF5F)) + [0x30FB, 0x30FC])
COMMON = {
    "ja": PUNCT + "".join(chr(c) for c in range(0x3041, 0x3097)) + "".join(chr(c) for c in range(0x30A1, 0x30FB))
          + charset("euc_jp", range(0xB0, 0xD0)),
    "ko": PUNCT + charset("euc_kr", range(0xB0, 0xC9)),
    "zh-Hans": PUNCT + charset("gb2312", range(0xB0, 0xD8)),
    "zh-Hant": PUNCT + charset("big5", range(0xA4, 0xC7), list(range(0x40, 0x7F)) + list(range(0xA1, 0xFF))),
}

main_cmap = set(TTFont(os.path.join(ROOT, "assets", "fonts", "NotoSans-Regular.ttf")).getBestCmap())


def load_face(family):
    # A fresh collection per face: the faces share their CFF table, and subsetting one would change the others.
    for f in TTCollection(TTC).fonts:
        if f["name"].getDebugName(1) == family:
            return f
    raise SystemExit("no %s in %s" % (family, TTC))


for code, (family, out_name, native) in LANGS.items():
    tr = json.load(open(os.path.join(ROOT, "assets", "lang", code + ".json"), encoding="utf-8"))
    text = native + COMMON[code]
    for value in tr.values():
        text += "".join(value.values()) if isinstance(value, dict) else value
    wanted = {ord(c) for c in text if ord(c) > 0x20 and ord(c) not in main_cmap}
    face = load_face(family)
    have = set(face.getBestCmap())
    missing = sorted(wanted - have)
    missing = [c for c in missing if chr(c) not in COMMON[code]]  # a few common ones aren't in the face
    if missing:
        print("%s: not in %s: %s" % (code, family, " ".join("U+%04X" % c for c in missing)))
    options = subset.Options()
    options.layout_features = []  # no GSUB/GPOS: stb_truetype ignores them
    options.hinting = False
    options.notdef_outline = True
    options.name_IDs = KEEP_NAMES
    options.name_languages = [0x409]
    options.glyph_names = False
    options.drop_tables += ["DSIG", "vhea", "vmtx", "VORG", "BASE", "GDEF", "GSUB", "GPOS", "STAT", "meta", "OS/2", "post"]  # stb_truetype needs none of them
    subsetter = subset.Subsetter(options)
    subsetter.populate(unicodes=sorted(wanted & have))
    subsetter.subset(face)
    # stb_truetype reads the Windows Unicode BMP table only: drop the Unicode-platform copies (bytes count,
    # the pkg stores files in 64 KB blocks).
    face["cmap"].tables = [t for t in face["cmap"].tables if (t.platformID, t.platEncID) == (3, 1)]
    path = os.path.join(ROOT, "assets", "fonts", out_name)
    face.flavor = None
    face.save(path)
    print("%s: %d glyphs -> %s (%d bytes)" % (code, len(wanted & have), out_name, os.path.getsize(path)))
