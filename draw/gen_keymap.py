#!/usr/bin/env python3
"""Render the Cornix keymap and status-LED guide as one SVG + draw.io diagram.

Reads config/<keyboard>.keymap and writes

    draw/<keyboard>_keymap.svg          embedded in README.md / README_en.md
    draw/<keyboard>_keymap.drawio.xml   editable in draw.io / diagrams.net

Only the Python standard library is used. Re-run after every keymap change:

    python3 draw/gen_keymap.py

It also rewrites the box-drawn key tables (//╭──┬──╮) in each layer of the
keymap, so after a keymap change: edit the binding lines, run this, commit.

CI (keymap-draw job in build.yml) fails if the committed outputs are stale.
"""
import base64
import html
import math
import re
import struct
import sys
import unicodedata
import urllib.parse
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
KEYBOARD = sys.argv[1] if len(sys.argv) > 1 else "cornix"
KEYMAP = ROOT / "config" / f"{KEYBOARD}.keymap"
OUT_DRAWIO = ROOT / "draw" / f"{KEYBOARD}_keymap.drawio.xml"
OUT_SVG = ROOT / "draw" / f"{KEYBOARD}_keymap.svg"

# ------------------------------------------------------------------- style --
FONT = "-apple-system, 'SF Pro Text', 'Helvetica Neue', 'PingFang SC', 'Segoe UI', 'Noto Sans CJK SC', 'Microsoft YaHei', sans-serif"
# The only font sizes in the diagram.
F_TITLE, F_KEY, F_TEXT, F_SUB = 22, 17, 13, 11

# Muted (Morandi) palette.
PAGE, CARD, CARD_EDGE = "#F3EFE9", "#FCFBF9", "#DED7CC"
BODY, BODY_EDGE = "#EEE9E1", "#D3CBBF"
KEYCAP, KEY_EDGE, KEY_EMPTY_EDGE = "#FDFCFB", "#D0C8BB", "#DFD8CD"
INK, INK_SOFT = "#4F4A44", "#7A736A"
# (fill, line, text)
LAYER_COLORS = [  # by layer index
    ("#DAD3C8", "#A89F92", "#4F4A44"),  # Base: stone
    ("#BACAD7", "#8DA5B8", "#3B5163"),  # Number: dusty blue
    ("#CFC2D4", "#A995B1", "#574761"),  # Symbol: mauve
    ("#E0BAB3", "#C49088", "#74403A"),  # Red: dusty rose
    ("#BFCEB3", "#94AA85", "#45593A"),  # Green: sage
]
MOD = ("#E8DCC8", "#CDBC9F", "#6B5636")
BT = ("#C6D6D5", "#9FB6B5", "#3A5655")
BOOT = ("#E8C6AC", "#CD9F80", "#7A4526")
BADGE = "#6E675E"

# LED colours, muted versions of the ones in cornix_indicator.c.
BLUE, GREEN, CORAL, AMBER = "#6D93BC", "#7DAA78", "#DB8A72", "#D9A548"
PROFILE_COLORS = [BLUE, GREEN, "#9C82B8", "#C96F6B", "#D79BB4"]

# ---------------------------------------------------------------- geometry --
# Idealised, mirror-symmetric drawing of the case (not the ZMK physical
# layout): 1u = PITCH, every gap between neighbouring keys = GAP.
PITCH, GAP = 60, 5
KEY = PITCH - GAP
COLUMN_Y = [28, 28, 14, 0, 14, 28]  # column stagger / 110, as on the product drawing
COLUMN_Y = [y / 110 * PITCH for y in COLUMN_Y]
THUMB_ROT = [0, 12, 24]
PAD = 13  # case edge to keys
HALF_W = 7.42 * PITCH  # one half of the case
SPLIT = 18  # between the halves

TRACK = 16  # spacing of the layer lines in the page margin
MARGIN = 3 * TRACK
CARD_PAD = 26
BOARD_W = 2 * HALF_W + SPLIT
CARD_W = BOARD_W + 2 * CARD_PAD
WIDTH = CARD_W + 2 * MARGIN
TITLE_H = 58  # card top to case top
CARD_GAP = 22

# ------------------------------------------------------------------- labels --
MOD_SYM = {
    "LALT": "⌥", "RALT": "⌥", "LSHIFT": "⇧", "RSHIFT": "⇧", "LSHFT": "⇧", "RSHFT": "⇧",
    "LCTRL": "⌃", "RCTRL": "⌃", "LGUI": "⌘", "RGUI": "⌘", "LCMD": "⌘", "RCMD": "⌘",
    "HYPER": "Hyper",
}
MOD_NAME = {"⌥": "Opt", "⇧": "Shift", "⌃": "Ctrl", "⌘": "Cmd"}
MOD_FN = {"LA": "⌥", "RA": "⌥", "LS": "⇧", "RS": "⇧", "LC": "⌃", "RC": "⌃", "LG": "⌘", "RG": "⌘"}
KEY_LABEL = {
    "ESC": "Esc", "BSPC": "⌫", "DEL": "⌦", "TAB": "Tab", "ENTER": "⏎", "RET": "⏎", "SPACE": "Space",
    "CAPS": "Caps", "UP": "↑", "DOWN": "↓", "LEFT": "←", "RIGHT": "→",
    "PG_UP": "PgUp", "PG_DN": "PgDn", "HOME": "Home", "END": "End",
    "SEMI": ";", "COMMA": ",", "DOT": ".", "FSLH": "/", "BSLH": "\\", "GRAVE": "`", "TILDE": "~",
    "EXCL": "!", "AT": "@", "HASH": "#", "DLLR": "$", "PRCNT": "%", "CARET": "^", "AMPS": "&",
    "ASTRK": "*", "LPAR": "(", "RPAR": ")", "LBRC": "{", "RBRC": "}", "LBKT": "[", "RBKT": "]",
    "MINUS": "-", "UNDER": "_", "EQUAL": "=", "PLUS": "+", "PIPE": "|", "COLON": ":",
    "SQT": "'", "DQT": "\"", "QMARK": "?", "APOS": "'",
    "C_VOL_UP": "Vol+", "C_VOL_DN": "Vol−", "C_BRI_UP": "Bri+", "C_BRI_DN": "Bri−",
    "C_PP": "Play", "C_NEXT": "Next", "C_PREV": "Prev", "C_MUTE": "Mute",
    "KP_MINUS": "-", "KP_PLUS": "+", "KP_ENTER": "⏎", "KP_EQUAL": "=", "KP_ASTERISK": "*", "KP_SLASH": "/",
    "PSCRN": "PrtSc",
}
for _n in range(10):
    KEY_LABEL[f"N{_n}"] = KEY_LABEL[f"KP_N{_n}"] = str(_n)
for _f in range(1, 25):
    KEY_LABEL[f"F{_f}"] = f"F{_f}"
BINDING_LABEL = {"kp LC(LG(Q))": "锁屏"}  # diagram label for a whole binding
ENCODER_LABEL = {"C_VOL_UP": "音量", "LC(C_BRI_UP)": "亮度"}  # by clockwise keycode

# --------------------------------------------------------------------- notes --
# Short notes in the bottom corners of each card: display-name -> (left, right).
LAYER_NOTES = {
    "Base": (["两键之间的标签 = 同按这两键", "Hyper = ⌃⌥⇧⌘"],
             ["⏻ 两键同按 = 软关机，按旋钮唤醒", "亮度旋钮调节外接显示器"]),
    "Number": (["BOOT = 左半进入刷机模式"], []),
    "Symbol": ([], ["BOOT = 右半进入刷机模式"]),
    "Red": (["锁屏 = ⌃⌘Q", "BT 0–2 = 切换蓝牙设备"], ["右手为数字小键盘"]),
    "Green": (["CLR 0–2 = 清除单个蓝牙配对", "BT CLR = 清除全部配对"], ["OUT = 切换 USB / 蓝牙输出"]),
}
SOFT_OFF_KEYS = (41, 46)  # soft_off_combo in boards/jzf/cornix/cornix.dtsi

# Status LEDs, left to right as numbered on the Base board. Rows are
# (pattern, colour, meaning, effect); behaviour lives in cornix_indicator.c.
LEDS = [
    ("左半外侧", "蓝牙主机 · 大写锁定", [
        ("blink", BLUE, "已连接 / 切换设备", "双闪"),
        ("breath", BLUE, "等待设备连接", "呼吸"),
        ("solid", AMBER, "Caps Lock 开启", "常亮"),
        ("profiles", None, "颜色对应 BT", ""),
    ]),
    ("左半内侧", "左半电量 · 左右连接", [
        ("breath", GREEN, "充电中", "呼吸"),
        ("solid", GREEN, "已充满", "常亮 3s"),
        ("blink", CORAL, "电量 ≤ 20%", "双闪 5s"),
        ("breath", BLUE, "右半失联", "呼吸"),
        ("blink", BLUE, "右半已连上", "双闪"),
    ]),
    ("右半内侧", "右半电量", [
        ("breath", GREEN, "充电中", "呼吸"),
        ("solid", GREEN, "已充满", "常亮 3s"),
        ("blink", CORAL, "电量 ≤ 20%", "双闪 5s"),
    ]),
    ("右半外侧", "左右连接", [
        ("breath", BLUE, "正在寻找左半", "呼吸"),
        ("blink", BLUE, "已连上左半", "双闪"),
    ]),
]
LED_NOTE = "连接类呼吸最长 60 秒后熄灭　·　低电量每 5 分钟提醒一次　·　软关机时两灯白色双闪确认"


# ------------------------------------------------------------------ parsing --
def tokenize_bindings(body):
    out = []
    for chunk in body.split("&")[1:]:
        parts = chunk.split()
        if parts:
            out.append(parts)
    return out


def parse_keymap(path):
    text = path.read_text(encoding="utf-8")
    text = re.sub(r"//[^\n]*", "", text)
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    defines = {m.group(1): m.group(2) for m in re.finditer(r"#define\s+(\w+)\s+([^\n]+)", text)}
    layers, encoders = [], []
    for m in re.finditer(r'display-name\s*=\s*"([^"]+)"\s*;\s*bindings\s*=\s*<([^>]*)>\s*;'
                         r'(?:\s*sensor-bindings\s*=\s*<([^>]*)>)?', text):
        layers.append((m.group(1), tokenize_bindings(m.group(2))))
        encoders.append(tokenize_bindings(m.group(3) or ""))
    combos = []
    cm = re.search(r"combos\s*\{(.*)\n    \};", text, flags=re.S)
    if cm:
        for c in re.finditer(r"key-positions\s*=\s*<([^>]*)>\s*;\s*bindings\s*=\s*<([^>]*)>", cm.group(1)):
            combos.append(([int(p) for p in c.group(1).split()], tokenize_bindings(c.group(2))[0]))
    return defines, layers, encoders, combos


def layer_index(name, defines, layers):
    if name in defines and defines[name].strip().isdigit():
        return int(defines[name])
    for i, (dn, _) in enumerate(layers):
        if dn.lower() == name.lower():
            return i
    return None


def keycode_label(code):
    """'LC(LG(Q))' -> '⌃⌘Q'; 'BSPC' -> '⌫'."""
    mods = ""
    while True:
        m = re.fullmatch(r"(\w\w)\((.*)\)", code)
        if not m or m.group(1) not in MOD_FN:
            break
        mods += MOD_FN[m.group(1)]
        code = m.group(2)
    if code in MOD_SYM and not mods:
        return MOD_SYM[code]
    return mods + KEY_LABEL.get(code, code.replace("_", " ").title() if len(code) > 3 else code)


class Key:
    def __init__(self, main="", sub="", kind="key", layer=None, profile=None):
        self.main, self.sub, self.kind, self.layer, self.profile = main, sub, kind, layer, profile


def binding_to_key(tok, defines, layers):
    b, args = tok[0], tok[1:]
    if " ".join(tok) in BINDING_LABEL:
        return Key(BINDING_LABEL[" ".join(tok)])
    if b == "none":
        return Key(kind="empty")
    if b == "trans":
        return Key("▽")
    if b == "bootloader":
        return Key("BOOT", kind="boot")
    if b == "hold_boot":
        return Key("BOOT", "长按 1s", "boot")
    if b == "sys_reset":
        return Key("RESET", kind="boot")
    if b == "bt":
        if args[0] == "BT_SEL":
            return Key(f"BT {args[1]}", kind="bt", profile=int(args[1]))
        return Key(args[0].replace("BT_", "BT ").replace("_ALL", ""), kind="bt")
    if b == "hold_bt":
        return Key(args[0].replace("BT_", "BT ").replace("_ALL_CMD", ""), "长按 1s", "bt")
    if b == "hold_bt_clr":
        return Key(f"CLR {args[0]}", "长按 1s", "bt")
    if b == "out":
        return Key({"OUT_TOG": "OUT", "OUT_USB": "USB", "OUT_BLE": "BLE"}.get(args[0], args[0]), kind="bt")
    if b == "kp":
        main = keycode_label(args[0])
        return Key(main, MOD_NAME.get(main, ""), "mod") if args[0] in MOD_SYM else Key(main)
    if b in ("hml", "hmr", "tmt", "mt", "hm"):
        return Key(keycode_label(args[1]), MOD_SYM.get(args[0], args[0]))
    if b in ("vlt", "lt"):
        return Key(keycode_label(args[1]), args[0].title(), "layer", layer_index(args[0], defines, layers))
    if b in ("mo", "to", "tog"):
        return Key({"mo": "Hold"}.get(b, b.title()), args[0].title(), "layer", layer_index(args[0], defines, layers))
    return Key(" ".join(tok))


# -------------------------------------------------------------------- model --
defines, layers, encoders, combos = parse_keymap(KEYMAP)
assert layers, f"no layers parsed from {KEYMAP}"
for name, toks in layers:
    assert len(toks) == 50, f"layer {name}: {len(toks)} bindings, expected 50"

model = [[binding_to_key(t, defines, layers) for t in toks] for _, toks in layers]
layer_keys = [(pos, k.layer) for pos, k in enumerate(model[0]) if k.kind == "layer" and k.layer]
used_profiles = sorted({k.profile for keys in model for k in keys if k.profile is not None})
for pos, li in layer_keys:  # the thumb key held to stay in the layer
    model[li][pos] = Key("按住", kind="layer", layer=li)


# ------------------------------------------------------ keymap comment grid --
# Rewrites each layer's `bindings = < ... >` in the keymap as a box-drawn
# table: a `//│ label │` row above every binding row, cells sized per column
# across all layers so the grids line up. Labels are generated from the
# bindings; COMMENT_LABEL overrides a whole binding, COMMENT_KEY a keycode
# (plain-text stand-ins for glyphs that render double-width in terminals).
COMMENT_LABEL = {
    "kp LC(LG(Q))": "Lock",
    "hold_bt BT_CLR_ALL_CMD 0": "Hold Clr All",
}
COMMENT_KEY = {
    "C_VOL_DN": "Vol-", "C_BRI_DN": "Bri-", "CAPS": "⇪", "SPACE": "␣", "TAB": "⇥",
}
# Bindings per row of the 50-key layout; row 2 carries the two encoder presses
# (indices 6, 7) between the halves.
COMMENT_ROWS = [12, 12, 14, 12]
COMMENT_INDENT = " " * 16


def comment_key(code):
    return COMMENT_KEY.get(code) or keycode_label(code)


def comment_label(tok):
    b, args = tok[0], tok[1:]
    if " ".join(tok) in COMMENT_LABEL:
        return COMMENT_LABEL[" ".join(tok)]
    if b == "none":
        return ""
    if b == "kp":
        return comment_key(args[0])
    if b in ("hml", "hmr", "tmt", "mt", "hm"):
        return f"{comment_key(args[1])}/{MOD_SYM.get(args[0], args[0])}"
    if b in ("vlt", "lt"):
        return f"{comment_key(args[1])}/{args[0].title()}"
    if b == "bootloader":
        return "Boot"
    if b == "hold_boot":
        return "Hold Boot"
    if b == "bt" and args[0] == "BT_SEL":
        return f"BT {args[1]}"
    if b == "hold_bt_clr":
        return f"Hold Clr {args[0]}"
    if b == "out":
        return {"OUT_TOG": "USB/BT", "OUT_USB": "USB", "OUT_BLE": "BLE"}.get(args[0], args[0])
    return binding_to_key(tok, defines, layers).main


def text_width(s):
    return sum(2 if unicodedata.east_asian_width(c) in "WF" else 1 for c in s)


def center(s, w):
    pad = w - text_width(s)
    left = pad // 2 + (pad & w & 1)  # same split as str.center()
    return " " * left + s + " " * (pad - left)


def write_keymap_comments(path):
    grids = []  # per layer: 4 rows x 14 columns of (binding, label) or None
    for _, toks in layers:
        rows, i = [], 0
        for n in COMMENT_ROWS:
            row = [("&" + " ".join(t), comment_label(t)) for t in toks[i:i + n]]
            i += n
            rows.append(row if n == 14 else row[:6] + [None, None] + row[6:])
        grids.append(rows)
    width = [max(max(text_width(c[0]), text_width(c[1]) + 2) for g in grids for r in g if (c := r[col]))
             for col in range(14)]
    segs = [range(0, 6), range(6, 8), range(8, 14)]

    def present(s, r):
        return 0 <= r < len(COMMENT_ROWS) and (s != 1 or COMMENT_ROWS[r] == 14)

    def blank(seg):
        return " " * (sum(width[c] for c in seg) + len(seg) + 1)

    def border(r):  # line between row r-1 and row r
        out = []
        for s, seg in enumerate(segs):
            above, below = present(s, r - 1), present(s, r)
            if not (above or below):
                out.append(blank(seg))
                continue
            l, m, rr = ("├┼┤" if above and below else "╭┬╮" if below else "╰┴╯")
            out.append(l + m.join("─" * width[c] for c in seg) + rr)
        return "  ".join(out).rstrip()

    def cells(r, row, idx, edge):
        return "  ".join(edge + edge.join(center(row[c][idx], width[c]) for c in seg) + edge
                         if present(s, r) else blank(seg) for s, seg in enumerate(segs)).rstrip()

    text = path.read_text(encoding="utf-8")
    for (lname, _), grid in zip(layers, grids):
        lines = []
        for r, row in enumerate(grid):
            lines += [COMMENT_INDENT + "//" + border(r),
                      COMMENT_INDENT + "//" + cells(r, row, 1, "│"),
                      COMMENT_INDENT + "  " + cells(r, row, 0, " ")]
        lines.append(COMMENT_INDENT + "//" + border(len(grid)))
        pat = re.compile(r'(display-name\s*=\s*"%s"\s*;\s*bindings\s*=\s*<\n).*?(\n\s*>;)' % re.escape(lname), re.S)
        text, n = pat.subn(lambda m: m.group(1) + "\n".join(lines) + m.group(2), text, count=1)
        assert n == 1, f"layer {lname}: bindings block not found"
    path.write_text(text, encoding="utf-8")


# ----------------------------------------------------------------- geometry --
def rotate(x, y, deg):
    a = math.radians(deg)
    return x * math.cos(a) - y * math.sin(a), x * math.sin(a) + y * math.cos(a)


def half_geometry():
    """Left half relative to the case's top-left corner."""
    x0, y0 = PAD + KEY / 2, PAD + KEY / 2
    keys = {}  # (row, column) -> (cx, cy, rotation)
    for row in range(4):
        for col in range(6 if row < 3 else 3):
            keys[row, col] = (x0 + col * PITCH, y0 + COLUMN_Y[col] + row * PITCH, 0)
    # Thumb keys fan out so that their nearest corners stay GAP apart.
    x, y = x0 + 3.66 * PITCH, y0 + 3.2 * PITCH + COLUMN_Y[0]
    leds = []
    for i, rot in enumerate(THUMB_ROT):
        if i:
            mid = (THUMB_ROT[i - 1] + rot) / 2
            half = math.radians((rot - THUMB_ROT[i - 1]) / 2)
            dx, dy = rotate(KEY * (math.cos(half) + math.sin(half)) + GAP, 0, mid)
            ux, uy = rotate(0, -KEY / 2 - 5, mid)
            leds.append((x + dx / 2 + ux, y + dy / 2 + uy))
            x, y = x + dx, y + dy
        keys[3, 3 + i] = (x, y, rot)
    knob = (HALF_W - 0.62 * PITCH, y0 + COLUMN_Y[3] + 2.12 * PITCH)

    # Case outline: straight edges, then PAD outside each thumb key.
    def outside(key, side):  # point and direction of the padded bottom / right edge
        cx, cy, rot = key
        ox, oy = rotate(*((0, KEY / 2 + PAD) if side == "bottom" else (KEY / 2 + PAD, 0)), rot)
        return (cx + ox, cy + oy), rotate(*((1, 0) if side == "bottom" else (0, 1)), rot)

    def cross(a, b):
        (ax, ay), (adx, ady) = a
        (bx, by), (bdx, bdy) = b
        t = ((bx - ax) * bdy - (by - ay) * bdx) / (adx * bdy - ady * bdx)
        return ax + t * adx, ay + t * ady

    t1, t2, t3 = (outside(keys[3, c], "bottom") for c in (3, 4, 5))
    side = outside(keys[3, 5], "right")
    outline = [(0, 0), (5.35 * PITCH, 0), (5.6 * PITCH, COLUMN_Y[2]), (HALF_W, COLUMN_Y[2]),
               cross(side, ((HALF_W, 0), (0, 1))), cross(t3, side), cross(t2, t3), cross(t1, t2), (0, t1[0][1])]
    return keys, knob, leds, outline


HALF_KEYS, HALF_KNOB, HALF_LEDS, HALF_OUTLINE = half_geometry()
BOARD_H = max(y for _, y in HALF_OUTLINE)
CASE_SIDE_H = HALF_OUTLINE[-1][1]


def mirror(x):
    return BOARD_W - x


KEYS, KNOBS = [], {}  # KEYS: keymap position -> (cx, cy, rotation); KNOBS: position -> centre
for _row in range(4):
    left = [HALF_KEYS[_row, c] for c in range(6)]
    KEYS += left
    if _row == 2:
        KNOBS = {len(KEYS): HALF_KNOB, len(KEYS) + 1: (mirror(HALF_KNOB[0]), HALF_KNOB[1])}
        KEYS += [None, None]
    KEYS += [(mirror(x), y, -r) for x, y, r in reversed(left)]
LED_POS = HALF_LEDS + [(mirror(x), y) for x, y in reversed(HALF_LEDS)]


# ------------------------------------------------------------------ canvas --
def mix(color, other, t):
    a, b = (tuple(int(c[i:i + 2], 16) for i in (1, 3, 5)) for c in (color, other))
    return "#" + "".join(f"{round(x + (y - x) * t):02X}" for x, y in zip(a, b))


def num(v):
    return f"{v:.1f}".removesuffix(".0").replace("-0", "0" if abs(v) < 0.05 else "-0")


def rounded(points, radius, closed):
    """Corner-rounded path as [("M"|"L", p) | ("Q", control, p)]."""
    def toward(a, b, limit):
        d = math.dist(a, b)
        t = min(radius, d * limit) / d
        return a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t

    n, ops = len(points), []
    for i, p in enumerate(points):
        if not closed and i in (0, n - 1):
            ops.append(("L", p))
            continue
        ops += [("L", toward(p, points[i - 1], 0.5)), ("Q", p, toward(p, points[(i + 1) % n], 0.5))]
    return [("M", ops[0][1])] + ops[1:]


class Canvas:
    """Collects boxes (shape + centred text lines) and paths; writes SVG and draw.io."""

    def __init__(self, width, height):
        self.width, self.height, self.items = width, height, []

    def box(self, x, y, w, h, lines=(), r=0, fill=None, stroke=None, sw=1, rot=0, align="center", ellipse=False):
        """lines: (text, size, colour, bold)"""
        self.items.append(("box", x, y, w, h, list(lines), r, fill, stroke, sw, rot, align, ellipse))

    def dot(self, cx, cy, r, fill, lines=(), stroke=None, sw=1):
        self.box(cx - r, cy - r, 2 * r, 2 * r, lines, fill=fill, stroke=stroke, sw=sw, ellipse=True)

    def text(self, x, cy, s, size=F_TEXT, color=INK, bold=False, align="left", w=300):
        x -= {"left": 0, "center": w / 2, "right": w}[align]
        self.box(x, cy - 10, w, 20, [(s, size, color, bold)], align=align)

    def path(self, points, stroke, sw=1, radius=0, closed=False, fill=None, arrow=False):
        self.items.append(("path", points, stroke, sw, radius, closed, fill, arrow))

    # -- SVG
    def svg(self):
        o = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{num(self.width)}" height="{num(self.height)}" '
             f'viewBox="0 0 {num(self.width)} {num(self.height)}" font-family="{FONT}">']
        for item in self.items:
            o += getattr(self, f"_svg_{item[0]}")(*item[1:])
        return "\n".join(o + ["</svg>"]) + "\n"

    def _svg_box(self, x, y, w, h, lines, r, fill, stroke, sw, rot, align, ellipse):
        o, cx, cy = [], x + w / 2, y + h / 2
        paint = f'fill="{fill or "none"}"' + (f' stroke="{stroke}" stroke-width="{num(sw)}"' if stroke else "")
        if ellipse:
            o.append(f'<circle cx="{num(cx)}" cy="{num(cy)}" r="{num(w / 2)}" {paint}/>')
        elif fill or stroke:
            o.append(f'<rect x="{num(x)}" y="{num(y)}" width="{num(w)}" height="{num(h)}" rx="{num(r)}" {paint}/>')
        anchor, tx = {"left": ("start", x), "center": ("middle", cx), "right": ("end", x + w)}[align]
        top = cy - sum(1.2 * l[1] for l in lines) / 2
        for s, size, color, bold in lines:
            o.append(f'<text x="{num(tx)}" y="{num(top + 0.96 * size)}" font-size="{size}" fill="{color}" text-anchor="{anchor}"'
                     + (' font-weight="600"' if bold else "") + f">{html.escape(s, quote=False)}</text>")
            top += 1.2 * size
        return [f'<g transform="rotate({num(rot)} {num(cx)} {num(cy)})">', *o, "</g>"] if rot else o

    def _svg_path(self, points, stroke, sw, radius, closed, fill, arrow):
        d = " ".join(op[0] + " ".join(f"{num(x)},{num(y)}" for x, y in op[1:]) for op in rounded(points, radius, closed))
        o = [f'<path d="{d}{" Z" if closed else ""}" fill="{fill or "none"}" stroke="{stroke}" stroke-width="{num(sw)}" '
             f'stroke-linecap="round" stroke-linejoin="round"/>']
        if arrow:
            (ax, ay), (bx, by) = points[-2:]
            a = math.degrees(math.atan2(by - ay, bx - ax))
            o.append(f'<path d="M-8,-5 L0,0 L-8,5 Z" transform="translate({num(bx)} {num(by)}) rotate({num(a)})" '
                     f'fill="{stroke}" stroke="{stroke}" stroke-width="1.5" stroke-linejoin="round"/>')
        return o

    # -- draw.io
    def drawio(self):
        mxfile = ET.Element("mxfile", host="app.diagrams.net")
        diagram = ET.SubElement(mxfile, "diagram", id=f"{KEYBOARD}-keymap", name=KEYBOARD)
        graph = ET.SubElement(diagram, "mxGraphModel", grid="1", gridSize="10", guides="1", tooltips="1", connect="1",
                              arrows="1", fold="1", page="0", pageScale="1", math="0", shadow="0")
        root = ET.SubElement(graph, "root")
        ET.SubElement(root, "mxCell", id="0")
        ET.SubElement(root, "mxCell", id="1", parent="0")
        for i, item in enumerate(self.items, 2):
            getattr(self, f"_drawio_{item[0]}")(root, f"c{i}", *item[1:])
        ET.indent(mxfile, "")
        return ET.tostring(mxfile, encoding="unicode", xml_declaration=False) + "\n"

    @staticmethod
    def _drawio_vertex(root, cid, value, style, x, y, w, h):
        c = ET.SubElement(root, "mxCell", id=cid, value=value, style=style, vertex="1", parent="1")
        ET.SubElement(c, "mxGeometry", x=num(x), y=num(y), width=num(w), height=num(h), **{"as": "geometry"})

    def _drawio_box(self, root, cid, x, y, w, h, lines, r, fill, stroke, sw, rot, align, ellipse):
        value = "<br>".join(f'<font style="font-size:{size}px" color="{color}">' + ("<b>%s</b>" if bold else "%s")
                            % html.escape(s, quote=False) + "</font>" for s, size, color, bold in lines)
        style = ("ellipse;" if ellipse else f"rounded=1;absoluteArcSize=1;arcSize={num(2 * r)};" if r else "") + (
            f"html=1;fillColor={fill or 'none'};strokeColor={stroke or 'none'};strokeWidth={num(sw)};"
            f"fontFamily=Helvetica;align={align};verticalAlign=middle;spacing=0;")
        self._drawio_vertex(root, cid, value, style + (f"rotation={num(rot)};" if rot else ""), x, y, w, h)

    def _drawio_path(self, root, cid, points, stroke, sw, radius, closed, fill, arrow):
        if closed:  # filled outline: an inline draw.io stencil
            x0, y0 = (min(p[i] for p in points) for i in (0, 1))
            w, h = (max(p[i] for p in points) - o for i, o in ((0, x0), (1, y0)))
            tags = {"M": '<move x="%s" y="%s"/>', "L": '<line x="%s" y="%s"/>', "Q": '<quad x1="%s" y1="%s" x2="%s" y2="%s"/>'}
            d = "".join(tags[op[0]] % tuple(num(v - o) for p in op[1:] for v, o in zip(p, (x0, y0)))
                        for op in rounded(points, radius, True))
            xml = (f'<shape w="{num(w)}" h="{num(h)}" aspect="variable" strokewidth="inherit"><background><path>{d}<close/></path>'
                   "</background><foreground><fillstroke/></foreground></shape>")
            # draw.io expects raw deflate; one stored block keeps the output
            # identical across zlib versions (CI diffs this file).
            raw = urllib.parse.quote(xml, safe="!'()*-._~").encode()
            data = b"\x01" + struct.pack("<HH", len(raw), len(raw) ^ 0xFFFF) + raw
            style = f"shape=stencil({base64.b64encode(data).decode()});html=1;fillColor={fill};strokeColor={stroke};strokeWidth={num(sw)};"
            self._drawio_vertex(root, cid, "", style, x0, y0, w, h)
            return
        style = (f"rounded={int(bool(radius))};arcSize={num(2 * radius)};html=1;strokeColor={stroke};strokeWidth={num(sw)};"
                 f"endArrow={'block' if arrow else 'none'};endFill=1;endSize=5;")
        c = ET.SubElement(root, "mxCell", id=cid, style=style, edge="1", parent="1")
        g = ET.SubElement(c, "mxGeometry", relative="1", **{"as": "geometry"})
        for (px, py), role in ((points[0], "sourcePoint"), (points[-1], "targetPoint")):
            ET.SubElement(g, "mxPoint", x=num(px), y=num(py), **{"as": role})
        arr = ET.SubElement(g, "Array", **{"as": "points"})
        for px, py in points[1:-1]:
            ET.SubElement(arr, "mxPoint", x=num(px), y=num(py))


# ----------------------------------------------------------------- drawing --
def draw_card(c, y, h, title, color):
    fill, line, ink = color
    c.box(MARGIN, y, CARD_W, h, r=18, fill=CARD, stroke=CARD_EDGE)
    w = 150
    c.box(WIDTH / 2 - w / 2, y + 14, w, 32, [(title, F_KEY, ink, True)], r=16, fill=fill)
    return WIDTH / 2 - w / 2, WIDTH / 2 + w / 2, y + 30  # where layer lines arrive


def draw_key(c, x, y, rot, k):
    if k.kind == "empty":
        c.box(x - KEY / 2, y - KEY / 2, KEY, KEY, r=10, fill=BODY, stroke=KEY_EMPTY_EDGE, rot=rot)
        return
    fill, edge, ink = {"mod": MOD, "bt": BT, "boot": BOOT}.get(k.kind, (KEYCAP, KEY_EDGE, INK))
    if k.kind == "layer":
        fill, edge, ink = LAYER_COLORS[k.layer]
    lines = [(k.main, F_KEY if len(k.main) == 1 else F_TEXT, ink, True)]
    if k.sub:
        lines.append((k.sub, F_SUB, INK_SOFT if k.kind == "key" else ink, False))
    if k.profile is not None:
        lines.append(("", F_SUB, ink, False))  # room for the dot
    c.box(x - KEY / 2, y - KEY / 2, KEY, KEY, lines, r=10, fill=fill, stroke=edge, rot=rot)
    if k.profile is not None:  # same colour as the status LED for this profile
        c.dot(x, y + 10, 3.5, PROFILE_COLORS[k.profile])


def draw_board(c, x0, y0, li):
    for outline in (HALF_OUTLINE, [(mirror(x), y) for x, y in HALF_OUTLINE]):
        c.path([(x0 + x, y0 + y) for x, y in outline], BODY_EDGE, radius=16, closed=True, fill=BODY)
    for pos, k in enumerate(model[li]):
        if pos in KNOBS:
            x, y = KNOBS[pos]
            enc = encoders[li][list(KNOBS).index(pos)] if encoders[li] else ["encoder_none"]
            if enc[0] == "encoder_none":
                c.dot(x0 + x, y0 + y, KEY / 2, BODY, stroke=KEY_EMPTY_EDGE)
                continue
            label = ENCODER_LABEL.get(enc[1]) or keycode_label(enc[1])
            c.dot(x0 + x, y0 + y, KEY / 2 + 3, None, stroke=KEY_EDGE)
            c.dot(x0 + x, y0 + y, KEY / 2 - 1, KEYCAP, [(label, F_TEXT, INK, True), ("−  +", F_SUB, INK_SOFT, False)], stroke=KEY_EDGE)
        else:
            x, y, rot = KEYS[pos]
            draw_key(c, x0 + x, y0 + y, rot, k)


def draw_notes(c, y, name):
    for lines, align, x in zip(LAYER_NOTES.get(name, ()), ("left", "right"), (MARGIN + CARD_PAD, WIDTH - MARGIN - CARD_PAD)):
        for i, s in enumerate(lines):
            c.text(x, y + i * 18, s, color=INK_SOFT, align=align)


def draw_base_marks(c, x0, y0):
    """Combos, soft-off keys and numbered LEDs on the Base board."""
    for poss, b in combos:
        xs, ys, _ = zip(*(KEYS[p] for p in poss))
        label = keycode_label(b[1]) if b[0] == "kp" else " ".join(b)
        c.box(x0 + sum(xs) / len(xs) - 15, y0 + sum(ys) / len(ys) + 6, 30, 18, [(label, F_SUB, INK, True)],
              r=9, fill=LAYER_COLORS[0][0], stroke=CARD)
    for pos in SOFT_OFF_KEYS:
        x, y, _ = KEYS[pos]
        x, y = x0 + x + (-1 if x < BOARD_W / 2 else 1) * (KEY / 2 - 4), y0 + y - KEY / 2 + 4
        c.dot(x, y, 8, KEYCAP, stroke=BADGE, sw=1.2)
        c.path([(x + 3.8 * math.sin(math.radians(a)), y + 0.4 - 3.8 * math.cos(math.radians(a))) for a in range(40, 321, 28)],
               BADGE, 1.3)
        c.path([(x, y - 4.4), (x, y - 0.4)], BADGE, 1.3)
    for i, (x, y) in enumerate(LED_POS, 1):
        led_badge(c, x0 + x, y0 + y, i)


def led_badge(c, x, y, n):
    c.dot(x, y, 8.5, BADGE, [(str(n), F_SUB, CARD, True)], stroke=CARD, sw=1.5)


def draw_leds(c, y):
    x0, col = MARGIN + CARD_PAD, (CARD_W - 2 * CARD_PAD) / len(LEDS)
    for i, (title, role, rows) in enumerate(LEDS):
        x, right = x0 + i * col + (12 if i else 0), x0 + (i + 1) * col - (12 if i < len(LEDS) - 1 else 0)
        if i:
            c.path([(x - 12, y - 8), (x - 12, y + 148)], CARD_EDGE)
        led_badge(c, x + 9, y, i + 1)
        c.text(x + 26, y, title, bold=True)
        c.text(x + 26, y + 18, role, F_SUB, INK_SOFT)
        for j, (pattern, color, meaning, effect) in enumerate(rows):
            ry = y + 48 + j * 23
            if pattern == "profiles":
                c.text(x + 26, ry, meaning)
                for n, p in enumerate(used_profiles):
                    px = right - 26 * (len(used_profiles) - n) + 6
                    c.dot(px, ry, 4.5, PROFILE_COLORS[p])
                    c.text(px + 8, ry, str(p), color=INK_SOFT, w=12)
                continue
            if pattern == "blink":
                c.dot(x + 4.5, ry, 4, color)
                c.dot(x + 14.5, ry, 4, color)
            else:
                if pattern == "breath":
                    c.dot(x + 9.5, ry, 8, mix(color, CARD, 0.7))
                c.dot(x + 9.5, ry, 4.5, color)
            c.text(x + 26, ry, meaning)
            c.text(right, ry, effect, color=INK_SOFT, align="right", w=80)


def draw():
    x0, base = MARGIN + CARD_PAD, 72
    card_h = TITLE_H + BOARD_H + 18
    led_y = base + card_h + 3 * TRACK
    led_h = 270
    first = led_y + led_h + CARD_GAP
    tops = [base] + [first + i * (card_h + CARD_GAP) for i in range(len(layers) - 1)]
    c = Canvas(WIDTH, tops[-1] + card_h + 30)
    c.box(0, 0, c.width, c.height, r=20, fill=PAGE)
    c.text(MARGIN + 4, 40, "Cornix 键位与指示灯", F_TITLE, INK, True)
    c.text(WIDTH - MARGIN - 4, 42, "大字 = 点按　　小字 = 按住　　色块拇指键 = 按住切层", color=INK_SOFT, align="right", w=440)

    ports = []
    for li, (name, _) in enumerate(layers):
        ports.append(draw_card(c, tops[li], card_h, f"{name} Layer", LAYER_COLORS[li]))
        draw_board(c, x0, tops[li] + TITLE_H, li)
        draw_notes(c, tops[li] + TITLE_H + CASE_SIDE_H + 22, name)
    draw_base_marks(c, x0, tops[0] + TITLE_H)

    draw_card(c, led_y, led_h, "指示灯", LAYER_COLORS[0])
    draw_leds(c, led_y + 74)
    c.text(WIDTH / 2, led_y + led_h - 22, LED_NOTE, F_SUB, INK_SOFT, align="center", w=CARD_W)

    # Layer lines: thumb key -> gutter below Base -> page margin -> layer title.
    # The outer thumb key takes the outer track, so lines never cross.
    for left in (True, False):
        side = [(pos, li) for pos, li in layer_keys if (KEYS[pos][0] < BOARD_W / 2) == left]
        side.sort(key=lambda e: abs(KEYS[e[0]][0] - BOARD_W / 2), reverse=True)
        for n, (pos, li) in enumerate(side, 1):
            kx, ky, rot = KEYS[pos]
            dx, dy = rotate(0, KEY / 2 + 1, rot)
            sx, sy = x0 + kx + dx, tops[0] + TITLE_H + ky + dy
            gutter, lane = base + card_h + n * TRACK, n * TRACK if left else WIDTH - n * TRACK
            tx, ty = ports[li][0 if left else 1], ports[li][2]
            c.path([(sx, sy), (sx, gutter), (lane, gutter), (lane, ty), (tx + (-3 if left else 3), ty)],
                   LAYER_COLORS[li][1], 2, radius=14, arrow=True)
    return c


canvas = draw()
OUT_SVG.write_text(canvas.svg(), encoding="utf-8")
OUT_DRAWIO.write_text(canvas.drawio(), encoding="utf-8")
write_keymap_comments(KEYMAP)
print(f"wrote {OUT_SVG.relative_to(ROOT)}, {OUT_DRAWIO.relative_to(ROOT)} and the key tables in {KEYMAP.relative_to(ROOT)}")
