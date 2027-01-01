#!/usr/bin/env python3
# FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
# 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
# WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
"""Compares the colors and countries of the FT8/FT4 window with WSJT-X's own code. See README.md.

  highlight.py --driver build/ft8_window_driver --oracle <build>/wsjtx_highlight_oracle [--decodes ALL.TXT]

Exit 1 for any difference that DIFFERENCES doesn't list. --tamper changes one of our answers first: it must then fail.
"""
import argparse
import datetime
import json
import os
import re
import sys
import tempfile

import common
from filters_port import AD1CCty, DecodedText

MY_CALL, MY_GRID = "K9XYZ", "EN52"

# WSJT-X's default rules (DecodeHighlightingModel.cpp:26-43), highest priority first: type, on, background, foreground.
DEFAULTS = [
    ("MyCall", True, "#ff6666", None), ("Continent", True, "#ff0063", None), ("ContinentBand", True, "#ff99c2", None),
    ("CQZone", True, "#ffbf00", None), ("CQZoneBand", True, "#ffe499", None), ("ITUZone", False, "#a6ff00", None),
    ("ITUZoneBand", False, "#ddff99", None), ("DXCC", True, "#ff00ff", None), ("DXCCBand", True, "#ffaaff", None),
    ("Grid", False, "#ff8000", None), ("GridBand", False, "#ffcc99", None), ("Call", False, "#00ffff", None),
    ("CallBand", False, "#99ffff", None), ("LotW", False, None, "#990000"), ("CQ", True, "#66ff66", None),
    ("Tx", True, "#ffff00", None)]
WITH_LOTW = [(t, on or t == "LotW", bg, fg) for t, on, bg, fg in DEFAULTS]
# Another order, other rules off, and two colors each, so that the colors tell which rule decided.
REORDERED = [(t, on, "#%02x%02x%02x" % (0x10 + n * 13, 0xf0 - n * 11, 0x30 + (n * 37) % 160),
              "#%02x%02x%02x" % (0x80 + n * 7, (n * 53) % 200, 0xe0 - n * 9))
             for n, (t, on) in enumerate([
                 ("Tx", True), ("CallBand", True), ("LotW", True), ("MyCall", True), ("CQZoneBand", True), ("DXCC", True),
                 ("ContinentBand", True), ("Grid", True), ("ITUZone", False), ("Continent", False), ("CQZone", True),
                 ("DXCCBand", False), ("GridBand", True), ("Call", False), ("ITUZoneBand", True), ("CQ", True)])]
OUR_KEY = {"LotW": "lotw", "CQ": "cq", "DXCC": "dxcc", "DXCCBand": "dxccBand", "CQZone": "cqZone",
           "CQZoneBand": "cqZoneBand", "ITUZone": "ituZone", "ITUZoneBand": "ituZoneBand"}
FILTER_RULES = ["workedBand", "worked", "workedToday", "ignored", "territory1", "territory2", "territory3", "territory4",
                "whitelist"]

MESSAGES = [
    # CQ, worked before or not (LOG)
    "CQ W1AW FN31", "CQ K1ABC FN42", "CQ N0XYZ EN34", "CQ DL2XYZ JO40", "CQ DL3ABC JO31", "CQ VK2ABC QF56",
    "CQ VK3XYZ QF22", "CQ ZS6XYZ KG44", "CQ PY2XYZ GG77", "CQ ZL1ABC RF73", "CQ KC4ABC", "CQ W6ABC CM87",
    # directional, without a grid, compound and hashed calls
    "CQ DX K1ABC FN42", "CQ NA N0XYZ EN34", "CQ POTA W6ABC", "QRZ W1AW", "CQ W1AW/P FN31", "CQ DL1ABC/P JO40",
    "CQ VK9/W1ABC", "CQ PJ4/K1ABC FK52", "CQ DL3ABC", "CQ <DL1ABC>",
    # entities of the WAE list
    "CQ IT9ABC JM68", "CQ 2M0ZET IO90", "CQ IG9ABC JM75", "CQ TA1ABC KN41", "CQ TA2ABC KN41", "CQ 4U1VIC JN88", "CQ I1ABC JN35",
    "CQ GM3XYZ IO85", "CQ JW/LB2PG JQ68",
    # LoTW users
    "CQ DL3LOT JO40", "CQ K9LOT EN50",
    # to me, about me, from me
    "K9XYZ W1AW FN31", "K9XYZ DL1ABC R-05", "K9XYZ DL1ABC RR73", "K9XYZ N0XYZ 73", "W1AW K9XYZ 73", "W1AW K9XYZ -12",
    "CQ K9XYZ EN52", "<K9XYZ> DL1ABC +03", "DL1ABC <K9XYZ> R+01",
    # between others
    "W1AW DL3ABC RR73", "N0XYZ DL3ABC 73", "DL3LOT VK3XYZ RR73", "VK2ABC W6ABC 73", "W1AW N0XYZ -10", "DL3ABC W1AW R-12",
    "VK3XYZ JA1XYZ RRR", "JA1ABC PY2XYZ GG77"]
COMPOUND = ["PJ4/K9XYZ W1AW FN31", "W1AW PJ4/K9XYZ -10", "K9XYZ W1AW -12", "W1AW K9XYZ 73", "CQ PJ4/K9XYZ FK52",
            "<PJ4/K9XYZ> DL1ABC +03", "CQ W1AW FN31"]
LOG = [("W1AW", "FN31", "20m", "FT8"), ("K1ABC", "FN42", "40m", "FT8"), ("DL1ABC", "JO40", "20m", "FT8"),
       ("JA1ABC", "PM95", "20m", "FT8"), ("VK2ABC", "QF56", "40m", "FT8"), ("ZS6ABC", "KG33", "20m", "CW"),
       ("EA8ABC", "IL28", "40m", "FT8"), ("PY2ABC", "GG66", "15m", "FT8"), ("F5ABC", "JN18", "20m", "FT4"),
       ("I1ABC", "JN35", "20m", "FT8"), ("GM3ABC", "IO85", "20m", "FT8")]
LOTW = [("N0XYZ", 10), ("DL3LOT", 20), ("K9LOT", 364), ("DL1ABC", 366), ("W1AW", 400)]   # days since the last upload

DEFAULT_SWITCHES = dict(also73=True, includeWae=False, byMode=False, onlyFields=False, showDxcc=True, countryNames=False,
                        principalPrefix=False)
SWITCHES = [("defaults", {}), ("no-73", {"also73": False}), ("wae", {"includeWae": True}), ("by-mode", {"byMode": True}),
            ("only-fields", {"onlyFields": True}), ("no-dxcc", {"showDxcc": False}),
            ("all-countries", {"countryNames": True}), ("prefixes", {"principalPrefix": True})]


def our_key(wsjtx_type):
    return OUR_KEY.get(wsjtx_type, wsjtx_type[0].lower() + wsjtx_type[1:])


def case(name, rules, switches, lines, my_call=MY_CALL):
    s = dict(DEFAULT_SWITCHES, **switches)
    ours = common.settings(
        station={"myCall": my_call, "myGrid": MY_GRID},
        display={"showDxcc": s["showDxcc"], "dxccAllMessages": s["countryNames"], "principalPrefix": s["principalPrefix"]},
        highlight=dict({k: s[k] for k in ("also73", "includeWae", "byMode", "onlyFields")}, rules=[
            {"key": k, "enabled": False, "color": "#000000"} for k in FILTER_RULES] + [
            {"key": our_key(t), "enabled": on, "color": bg or fg} for t, on, bg, fg in rules]))
    theirs = dict(s, myCall=my_call, myGrid=MY_GRID,
                  rules=[{"type": t, "enabled": on, "bg": bg, "fg": fg} for t, on, bg, fg in rules])
    return {"name": name, "lines": lines, "settings": ours, "wsjtx": theirs, "rules": rules}


def senders(lines):
    """The stations that call CQ with a grid: some of them go into the log and the LoTW list."""
    for l in lines:
        m = re.match(r"CQ (?:[A-Z]{1,4} )?(\S+) ([A-R]{2}\d\d)$", l[24:].strip())
        if m:
            yield m.groups()


# ---- the differences we expect, each with its reason ---------------------------------------------------------------

def abbreviated(name, include_wae):
    """WSJT-X's shortened country names (displaytext.cpp:370-398, 441-466)."""
    for a, b in [("Islands", "Is."), ("Island", "Is."), ("North ", "N. "), ("Northern ", "N. "), ("South ", "S. "),
                 ("East ", "E. "), ("Eastern ", "E. "), ("West ", "W. "), ("Western ", "W. "), ("Central ", "C. "),
                 (" and ", " & "), ("Republic", "Rep."), ("United States of America", "U.S.A."),
                 ("United States", "U.S.A."), ("Fed. Rep. of ", ""), ("French ", "Fr."), ("Asiatic", "AS"),
                 ("European", "EU"), ("African", "AF")]:
        name = name.replace(a, b)
    if not include_wae:
        for a, b in [("Bear Is.", "Svalbard"), ("Shetland Is.", "Scotland"), ("AF Italy", "Italy"), ("Sicily", "Italy"),
                     ("Vienna Intl Ctr", "Austria"), ("AF Turkey", "Turkey"), ("EU Turkey", "Turkey")]:
            name = name.replace(a, b)
    return name


DIFFERENCES = [
    ("My Call and Transmitted message follow the rule order here. WSJT-X draws them over any other rule "
     "(displaytext.cpp:620-648).",
     lambda d: d["what"] == "rule" and d["theirs"] in (["myCall"], ["tx"])),
    ("One color a rule here, and the first match decides alone. WSJT-X draws the background of one rule with the "
     "foreground of another (displaytext.cpp:118-145).",
     lambda d: d["what"] == "rule" and len(d["theirs"]) == 2 and d["ours"] in d["theirs"]),
    ("Entities follow the ARRL's DXCC list here unless WAE entities are included, so a contact with Italy counts for "
     "Sicily. WSJT-X keeps them apart in the log and by prefix, though it shows Sicily as Italy.",
     lambda d: not d["switches"]["includeWae"] and (
         d["wae"] and (d["what"] == "rule" or d["switches"]["principalPrefix"])
         or d["what"] == "country" and d["ours"] == "Turkey")),
    ("The country column always shows the country. WSJT-X shows the zone or continent when that rule decided "
     "(displaytext.cpp:392-405).",
     lambda d: d["what"] == "country" and re.fullmatch(r"(CQ|ITU) Zone \d+|AF|AN|AS|EU|NA|OC|SA", d["theirs"])),
    ("Country names are not shortened here.",
     lambda d: d["what"] == "country" and d["ours"]
     and abbreviated(d["ours"], d["switches"]["includeWae"]) == d["theirs"]),
]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--driver", required=True)
    ap.add_argument("--oracle", required=True)
    ap.add_argument("--decodes", help="an ALL.TXT with FT8 decodes, to compare those too")
    ap.add_argument("--show", type=int, default=3, help="examples of each listed difference")
    ap.add_argument("--tamper", action="store_true")
    args = ap.parse_args()
    os.environ["TZ"] = "UTC"   # WSJT-X counts LoTW ages in local days, the window in UTC days

    received = common.read_all_txt(args.decodes) if args.decodes else []
    made = [common.jt9_line(-10 + i % 15, 0.1, 500 + 40 * i, m) for i, m in enumerate(MESSAGES)]
    compound = [common.jt9_line(-8, 0.2, 1500 + 20 * i, m) for i, m in enumerate(COMPOUND)]
    cases = []
    for name, rules in (("default", DEFAULTS), ("lotw", WITH_LOTW), ("reordered", REORDERED)):
        cases += [case("%s/%s" % (name, s), rules, sw, made) for s, sw in SWITCHES]
        cases.append(case(name + "/compound", rules, {}, compound, "PJ4/" + MY_CALL))
        if received:
            cases.append(case(name + "/received", rules, {}, received))

    today = datetime.datetime.now(datetime.timezone.utc).date()
    log = [r + ("20260101",) for r in LOG]
    lotw = list(LOTW)
    for n, (call, grid) in enumerate(senders(received)):
        if n % 6 == 0 or n % 11 == 0:
            log.append((call, grid, "20m" if n % 6 == 0 else "40m", "FT8", "20260101"))
        if n % 4 == 0 or n % 7 == 0:
            lotw.append((call, 30 if n % 4 == 0 else 500))

    with tempfile.TemporaryDirectory() as work:
        doc = {"ctyFile": common.CTY, "adif": os.path.join(work, "log.adi"), "lotw": os.path.join(work, "lotw.csv"),
               "band": common.BAND, "dialMhz": common.DIAL_MHZ, "cases": cases}
        common.write_adif(doc["adif"], log)
        with open(doc["lotw"], "w") as f:
            f.writelines("%s,%s,12:00:00\n" % (c, today - datetime.timedelta(days=d)) for c, d in lotw)
        path = os.path.join(work, "input.json")
        json.dump(doc, open(path, "w"))
        theirs, ours = common.run(args.oracle, path), common.run(args.driver, path)

    if args.tamper:
        row = ours[("default/defaults", 0)]
        row["rule"] = "dxcc" if row["rule"] != "dxcc" else "cq"

    cty = AD1CCty(common.CTY)
    explained = {name: [] for name, _ in DIFFERENCES}
    unexplained, compared = [], 0
    for c in cases:
        rule_of = {color: our_key(t) for t, on, bg, fg in c["rules"] if on for color in (bg, fg) if color}
        for i, line in enumerate(c["lines"]):
            compared += 1
            message = line[24:].strip()
            o, t = ours[(c["name"], i)], theirs[(c["name"], i)]
            found = []
            if not o["band"] or t["text"] != message:
                found.append(("message", message if o["band"] else None, t["text"]))
            else:
                decided = sorted({rule_of.get(x, "?" + x) for x in (t["bg"], t["fg"]) if x})
                if decided != ([o["rule"]] if o["rule"] else []):
                    found.append(("rule", o["rule"], decided))
                if t["country"] != o["country"]:
                    found.append(("country", o["country"], t["country"]))
            for what, mine, wsjtx in found:
                d = {"what": what, "ours": mine, "theirs": wsjtx, "switches": c["wsjtx"],
                     "wae": cty.lookup(DecodedText(line).de_call_and_grid()[0]).WAE_only}
                text = "%s: %s  %s: %s, WSJT-X %s" % (c["name"], message, what, mine or "none", wsjtx or "none")
                name = next((n for n, applies in DIFFERENCES if applies(d)), None)
                (explained[name] if name else unexplained).append(text)
    return common.report("Highlighting", compared, explained, unexplained, args.show)


if __name__ == "__main__":
    sys.exit(main())
