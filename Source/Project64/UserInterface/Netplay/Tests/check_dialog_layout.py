#!/usr/bin/env python3
"""Checks the netplay dialog templates in ../Netplay.rc2 for layout problems.

For every dialog it checks that:
  * every control lies inside the dialog,
  * no two controls overlap (a group box may only fully contain controls),
  * static text fits its box (lines needed vs. lines available) unless the
    control truncates with an ellipsis, and button labels fit their buttons.

Text width is estimated in dialog units from the MS Shell Dlg 8 metrics
(4 dialog units = one average character), then widened by 20% so that a
wider font or a slightly different renderer still fits.

Run: python3 check_dialog_layout.py   (exit code 1 on any problem)
"""
import math
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
RC = os.path.join(HERE, "..", "Netplay.rc2")

NARROW = set("iljtfrI.,:;'!|() ")
WIDE = set("mwMW@%")


def text_width(text):
    text = text.replace("&&", "&")
    w = 0.0
    for c in text:
        if c in NARROW:
            w += 2.5
        elif c in WIDE:
            w += 6.5
        elif c.isupper():
            w += 5.2
        else:
            w += 4.2
    return w * 1.2


def wrapped_lines(text, width):
    lines, current = 1, 0.0
    for word in text.split(" "):
        ww = text_width(word)
        if current == 0:
            current = ww
            if ww > width:
                return 99
        elif current + text_width(" ") + ww <= width:
            current += text_width(" ") + ww
        else:
            lines += 1
            current = ww
    return lines


def parse(path):
    dialogs = {}
    name = None
    for raw in open(path, encoding="ascii"):
        line = raw.strip()
        m = re.match(r"^(IDD_\w+)\s+DIALOGEX\s+(\d+),\s*(\d+),\s*(\d+),\s*(\d+)", line)
        if m:
            name = m.group(1)
            dialogs[name] = {"w": int(m.group(4)), "h": int(m.group(5)), "controls": []}
            continue
        if name is None or line in ("BEGIN",) or line.startswith(("STYLE", "EXSTYLE", "CAPTION", "FONT")):
            continue
        if line == "END":
            name = None
            continue
        m = re.match(r'^(\w+)\s+(.*)$', line)
        if not m:
            continue
        kind, rest = m.group(1), m.group(2)
        text = ""
        tm = re.match(r'^"((?:[^"]|"")*)",(.*)$', rest)
        if tm:
            text, rest = tm.group(1), tm.group(2)
        parts = [p.strip() for p in rest.split(",")]
        if kind == "CONTROL":
            ident, cls, styles = parts[0], parts[1].strip('"'), parts[2]
            x, y, w, h = map(int, parts[3:7])
        else:
            ident = parts[0]
            x, y, w, h = map(int, parts[1:5])
            cls, styles = kind, ",".join(parts[5:])
        if kind == "COMBOBOX" or cls == "COMBOBOX":
            h = 13  # visible part of a drop-down list; the rest is the list
        dialogs[name]["controls"].append(
            {"kind": kind, "cls": cls, "id": ident, "text": text, "x": x, "y": y, "w": w, "h": h, "styles": styles}
        )
    return dialogs


def inside(a, b):
    return a["x"] >= b["x"] and a["y"] >= b["y"] and a["x"] + a["w"] <= b["x"] + b["w"] and a["y"] + a["h"] <= b["y"] + b["h"]


def overlap(a, b):
    return a["x"] < b["x"] + b["w"] and b["x"] < a["x"] + a["w"] and a["y"] < b["y"] + b["h"] and b["y"] < a["y"] + a["h"]


def check(dialogs):
    problems = []
    for name, d in dialogs.items():
        box = {"x": 0, "y": 0, "w": d["w"], "h": d["h"]}
        ctrls = d["controls"]
        for c in ctrls:
            if not inside(c, box):
                problems.append(f"{name}: {c['id']} leaves the dialog")
            label = c["text"]
            if c["kind"] in ("PUSHBUTTON", "DEFPUSHBUTTON") and label:
                if text_width(label) + 8 > c["w"]:
                    problems.append(f"{name}: button {c['id']} too narrow for '{label}'")
            if c["kind"] in ("LTEXT", "RTEXT", "CTEXT") and label and "ELLIPSIS" not in c["styles"]:
                need = wrapped_lines(label, c["w"])
                have = c["h"] // 8
                if need > have:
                    problems.append(f"{name}: {c['id']} needs {need} lines, has room for {have}: '{label}'")
        for i, a in enumerate(ctrls):
            for b in ctrls[i + 1 :]:
                if not overlap(a, b):
                    continue
                if a["kind"] == "GROUPBOX" and inside(b, a) and b["y"] >= a["y"] + 10:
                    continue
                if b["kind"] == "GROUPBOX" and inside(a, b) and a["y"] >= b["y"] + 10:
                    continue
                problems.append(f"{name}: {a['id']} overlaps {b['id']}")
    # Settings pages must fit inside the tab control's display area
    tabs = next(c for c in dialogs["IDD_Netplay_Settings"]["controls"] if c["id"] == "IDC_NP_SETTINGS_TABS")
    for page in [n for n in dialogs if n.startswith("IDD_Netplay_Page_")]:
        # Tab display area: about 2 dlu border each side and 14 dlu for the tab row
        if dialogs[page]["w"] > tabs["w"] - 4 or dialogs[page]["h"] > tabs["h"] - 16:
            problems.append(f"{page}: larger than the settings tab area")
    return problems


def main():
    dialogs = parse(RC)
    problems = check(dialogs)
    count = sum(len(d["controls"]) for d in dialogs.values())
    for p in problems:
        print("PROBLEM", p)
    print(f"{len(dialogs)} dialogs, {count} controls, {len(problems)} problems")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
