#!/usr/bin/env python3
"""Compares which decodes the FT8/FT4 window shows, under each filter, with a port of WSJT-X's rules. See README.md.

  filters.py --driver build/ft8_window_driver [--decodes ALL.TXT] [--allcall ALLCALL7.TXT]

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
import filters_port as port

MY_CALL, MY_GRID, RX_HZ = "K1ABC", "FN42", 1500

MESSAGES = [  # SNR, DT, Hz, message
    # a CQ from every continent, away from the Rx offset
    (-5, 0.1, 800, "CQ DL1ABC JO31"), (-5, 0.1, 810, "CQ JA1ABC PM95"), (-5, 0.1, 820, "CQ VK2ABC QF56"),
    (-5, 0.1, 830, "CQ ZS6ABC KG44"), (-5, 0.1, 840, "CQ LU1ABC GF05"), (-5, 0.1, 850, "CQ W1ABC FN42"),
    (-5, 0.1, 860, "CQ KC4AAA RB32"), (-5, 0.1, 870, "CQ KH6ABC BL01"), (-5, 0.1, 880, "CQ TF3ABC HP94"),
    (-5, 0.1, 890, "CQ 9A1ABC JN95"), (-5, 0.1, 900, "CQ VP9ABC FM72"), (-5, 0.1, 910, "CQ PJ4ABC FK52"),
    (-5, 0.1, 920, "CQ G3ABC IO91"), (-5, 0.1, 930, "CQ EA8ABC IL28"), (-5, 0.1, 940, "CQ ZL1ABC RF73"),
    (-5, 0.1, 950, "CQ FR1ABC LG79"), (-5, 0.1, 960, "CQ SV9ABC KM25"), (-5, 0.1, 970, "CQ OH0ABC KP20"),
    # directional
    (-5, 0.1, 1000, "CQ DX K2ABC FN20"), (-5, 0.1, 1010, "CQ NA DL2ABC JO40"), (-5, 0.1, 1020, "CQ 123 K3ABC FM19"),
    (-5, 0.1, 1030, "QRZ DL3ABC JO41"), (-5, 0.1, 1040, "CQDX K4ABC EM73"),
    # to me and from me, at, near and away from the Rx offset
    (-8, 0.2, 1500, "K1ABC DL1ABC -10"), (-8, 0.2, 1505, "K1ABC W9XYZ R-12"), (-8, 0.2, 1520, "K1ABC W9XYZ RR73"),
    (-8, 0.2, 1600, "K1ABC JA2ABC 73"), (-8, 0.2, 1700, "DL1ABC K1ABC -05"), (-8, 0.2, 1710, "DL1ABC K1ABC R-06"),
    (-8, 0.2, 1490, "W9XYZ DL4ABC JO30"), (-8, 0.2, 1511, "W9XYZ DL5ABC JO30"), (-8, 0.2, 1489, "W9XYZ DL6ABC JO30"),
    (-8, 0.2, 1500, "<K1ABC> W9XYZ -03"), (-8, 0.2, 1750, "K1ABC/P W9XYZ -03"), (-8, 0.2, 1760, "W9XYZ/P K1ABC -03"),
    (-8, 0.2, 1770, "PJ4/K1ABC W9XYZ -03"), (-8, 0.2, 1780, "K1ABC <PJ4/W1XX> R-03"),
    (-8, 0.2, 1790, "DE K1ABC W9XYZ"), (-8, 0.2, 1795, "W9XYZ DE K1ABC"),
    # 73, free text, hashed calls, a Fox's double message
    (-5, 0.1, 1100, "W9XYZ DL1ABC 73"), (-5, 0.1, 1110, "W9XYZ DL1ABC RR73"), (-5, 0.1, 1120, "TNX 73 GL"),
    (-5, 0.1, 1130, "<...> W1AW/0 RR73"), (-5, 0.1, 1140, "W9XYZ RR73; DL1ABC <K2ABC> -12"),
    (-5, 0.1, 1150, "W9XYZ <DL1ABC> R-05"), (-5, 0.1, 1160, "CQ POTA W3ABC FM19"), (-5, 0.1, 1170, "N1ABC W2ABC 73"),
    (-5, 0.1, 1180, "N1ABC W2ABC RRR"), (-5, 0.1, 1185, "HELLO WORLD"), (-5, 0.1, 1190, "W9XYZ"), (-5, 0.1, 1195, "CQ W5ABC"),
    # for the list entries: found anywhere, or in the second word
    (-5, 0.1, 1200, "W3BGE K2JB EM85"), (-5, 0.1, 1210, "K2JB W3BGE -10"), (-5, 0.1, 1220, "N4FJB W3ABC R-04"),
    (-5, 0.1, 1230, "CQ W3ZZZ FM19"), (-5, 0.1, 1240, "AA1AAA W3ZZZ FM19"), (-5, 0.1, 1250, "DL1ZZZ W3AAA -01"),
    (-5, 0.1, 1260, "KB9ZZZ DL2ZZZ -01"), (-5, 0.1, 1270, "CQ NA W3QQQ FM19"), (-5, 0.1, 1280, "W3QQQ K1QQQ FN42"),
    # what "Reduce false decodes" judges by
    (-22, 0.2, 1300, "W9XYZ DL1ABC R-22"), (-25, 0.2, 1310, "CQ DL9ABC JO31"), (-19, 0.2, 1320, "W9XYZ DL1ABC R-19"),
    (-16, 0.2, 1330, "W9XYZ DL1ABC R-16"), (-13, 0.2, 1340, "W9XYZ/P DL1ABC/P -13"), (-14, 2.1, 1350, "W9XYZ DL1ABC -14"),
    (-16, 2.1, 1360, "W9XYZ DL1ABC -16"), (-21, -1.2, 1370, "W9XYZ DL1ABC -21"), (-21, 2.3, 1380, "W9XYZ DL1ABC -21"),
    (-19, 0.3, 1390, "<...> W9XYZ R-19"), (-19, 0.3, 1395, "<A> <B> -19"), (-16, 0.3, 1397, "W9XYZ DL1ABC/R -16"),
    (-17, 0.3, 1398, "W1ABC/R DL1ABC/R -17"), (-14, 0.3, 1399, "W1ABC/P DL1ABC/P R-14"),
    (-22, 0.3, 1410, "ZZ9ZZZ QQ9QQQ -22"), (-22, 0.3, 1420, "CQ QQ9QQQ"), (-23, 0.3, 1430, "TNX 73 QRZ"),
    (-21, 0.3, 1440, "XQ9ABCDE W9XYZ -21")]
LOG = [("DL1ABC", "20M", "FT8", 400), ("W9XYZ", "40M", "FT8", 400), ("JA1ABC", "20M", "SSB", 400),   # days ago
       ("VK2ABC", "20M", "FT8", 0), ("W1ABC", "40M", "FT8", 0), ("ZS6ABC", "20M", "FT8", 1), ("LU1ABC", "15M", "FT8", 1),
       ("K2JB", "20M", "FT8", 400), ("W3BGE", "20M", "FT8", 0), ("N4FJB", "20M", "RTTY", 400)]
IGNORED = ["DL2ABC", "W3ZZZ", "K2JB", "DL1ABC"]
ALLCALL = "".join(c + "\n" for c in ("DL1ABC", "W9XYZ", "DL9ABC", "K1ABC", "W1AW"))
ANYWHERE, WORD2, SHOW, PASS = ["W3", "POTA"], ["W3Q", "DL1"], ["DL", "W3"], ["W3", "K2"]
IN_COLUMNS = ["12", "W9X"]   # "12" is also in the time and the reports


def cases():
    """(name, filter settings, the switches of other pages). Each filter alone, some together, and all again with Bypass."""
    hide = dict(hideListOn=True, hideList=ANYWHERE)
    show = dict(showOnlyOn=True, showOnly=SHOW)
    always = dict(alwaysPassOn=True, alwaysPass=PASS)
    germany = dict(territory=["Germany", "", "", ""], hideTerritory=[True, False, False, False])
    texts = ["Germany", "Is.", "U.S.A.", "Rep."]
    out = [
        ("no filter", {}, {}), ("CQ only", dict(cqOnly=True), {}), ("CQ only, no 73", dict(cqOnly=True), dict(also73=False)),
        ("reduce false decodes", {}, dict(reduceFalseDecodes=True)),
        ("hide list", hide, {}), ("hide list, text of the time", dict(hide, hideList=IN_COLUMNS), {}),
        ("hide list, caller", dict(hide, hideList=WORD2, callingOnly=True), {}),
        ("show only", show, {}), ("show only, caller", dict(show, callingOnly=True), {}),
        ("always pass", always, {}), ("always pass, hide list", dict(always, **hide), {}),
        ("always pass, hide list, caller", dict(always, **dict(hide, hideList=WORD2, callingOnly=True)), {}),
        ("hide list, show only", dict(hide, **show), {}),
        ("worked on band", dict(hideWorkedBand=True), {}), ("worked on band, by mode", dict(hideWorkedBand=True), dict(byMode=True)),
        ("worked today", dict(hideWorkedToday=True), {}),
        ("worked today or yesterday", dict(hideWorkedToday=True, twoDays=True), {}),
        ("ignored", dict(hideIgnored=True, ignoreList=IGNORED), {}), ("ignored, empty list", dict(hideIgnored=True), {}),
        ("territories unchecked", dict(territory=texts), {}), ("territories empty", dict(hideTerritory=[True] * 4), {}),
        ("together 1", dict(hide, hideContinents=["EU", "AS"], hideWorkedBand=True, hideIgnored=True, ignoreList=IGNORED), {}),
        ("together 2", dict(show, hideWorkedToday=True, twoDays=True, **germany), {}),
        ("together 3", dict(always, hideContinents=["EU", "NA", "OC"], hideIgnored=True, ignoreList=IGNORED,
                            hideWorkedToday=True, callingOnly=True), {}),
        ("together 4", dict(show, hideContinents=["AS"]), dict(reduceFalseDecodes=True)),
        ("CQ only, hide EU", dict(cqOnly=True, hideContinents=["EU"]), {})]
    out += [("hide " + c, dict(hideContinents=[c]), {}) for c in ("EU", "NA", "AS", "SA", "AF", "OC", "AN")]
    for i, text in enumerate(texts):
        out.append(("territory " + text, dict(territory=[text if k == i else "" for k in range(4)],
                                              hideTerritory=[k == i for k in range(4)]), {}))
    return out + [(name + ", Bypass", dict(f, bypass=True), other) for name, f, other in out]


def wsjtx_settings(f, other, tx_log, allcall, today):
    """The same settings under the port's names."""
    entries = lambda key: (f.get(key, []) + [""] * 12)[:12]
    reduce = other.get("reduceFalseDecodes", False)
    return dict(
        my_call=MY_CALL, rx_freq=RX_HZ, band=common.BAND, mode="FT8", bypass=f.get("bypass", False),
        cq_only=f.get("cqOnly", False), filters_for_word2=f.get("callingOnly", False),
        always_pass=f.get("alwaysPassOn", False), blacklisted=f.get("hideListOn", False),
        whitelisted=f.get("showOnlyOn", False), blacklist=entries("hideList"), whitelist=entries("showOnly"),
        hide_territory=f.get("hideTerritory", [False] * 4), territory=f.get("territory", [""] * 4),
        hide_b4=f.get("hideWorkedBand", False), hide_continents=f.get("hideContinents", []),
        hide_ignored=f.get("hideIgnored", False), hide_today=f.get("hideWorkedToday", False),
        two_days=f.get("twoDays", False), highlight_73=other.get("also73", True),
        highlight_by_mode=other.get("byMode", False), reduce_false_decodes=reduce, allcall7=allcall if reduce else "",
        ignore_list="".join(c + ",\n" for c in f.get("ignoreList", [])), tx_log=tx_log, today=today.isoformat(),
        yesterday=(today - datetime.timedelta(days=1)).isoformat(), **{"pass": entries("alwaysPass")})


# ---- the differences we expect, each with its reason ---------------------------------------------------------------

def judges_sender(s):
    return s["hide_continents"] or any(s["hide_territory"]) or s["hide_b4"]


DIFFERENCES = [
    ("A list entry is looked for in the message here. WSJT-X searches the whole line, with its time, SNR, DT and Hz "
     "(mainwindow.cpp:6640-6657).",
     lambda d: not d["s"]["filters_for_word2"] and any(
         e and e in d["line"][:24] and e not in d["line"][24:]
         for key in ("blacklist", "whitelist", "pass") for e in d["s"][key])),
    ("Rx Frequency shows messages to me and those near the Rx offset. With no DX Call, WSJT-X also shows any with "
     "\"<my call> \" in it (mainwindow.cpp:7344).",
     lambda d: d["pane"] == "rx" and d["theirs"] and MY_CALL + " " in d["line"].replace("<", "").replace(">", "")),
    ("A message without a sender isn't on the Ignore List here. WSJT-X finds the \",\" of any entry "
     "(mainwindow.cpp:6803).",
     lambda d: d["pane"] == "band" and d["s"]["hide_ignored"] and d["s"]["ignore_list"] and not d["sender"]),
    ("\"CALL DE CALL\": WSJT-X takes DE for the sender (decodedtext.cpp:222-232).",
     lambda d: d["pane"] == "band" and d["sender"] == "DE" and judges_sender(d["s"])),
    ("A Fox's double message: WSJT-X takes its second half's second call for the sender (decodedtext.cpp:222-228).",
     lambda d: d["pane"] == "band" and ";" in d["line"] and judges_sender(d["s"])),
    ("Free text has no sender here. WSJT-X looks its second word up as a call (decodedtext.cpp:222-232).",
     lambda d: d["pane"] == "band" and d["sender"] and not re.search(r"\d[A-Z]|[A-Z]\d", d["sender"])
     and judges_sender(d["s"])),
]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--driver", required=True)
    ap.add_argument("--decodes", help="an ALL.TXT with FT8 decodes, to compare those too")
    ap.add_argument("--allcall", help="WSJT-X's ALLCALL7.TXT, instead of a list of five calls")
    ap.add_argument("--show", type=int, default=3, help="examples of each listed difference")
    ap.add_argument("--tamper", action="store_true")
    args = ap.parse_args()

    lines = [common.jt9_line(*m) for m in MESSAGES] + (common.read_all_txt(args.decodes) if args.decodes else [])
    lines = list({l[15:]: l for l in lines}.values())
    today = datetime.datetime.now(datetime.timezone.utc).date()
    dated = [(call, band, mode, today - datetime.timedelta(days=ago)) for call, band, mode, ago in LOG]
    tx_log = "".join("%s,11:00:00,%s,\n" % (day.isoformat(), call) for call, _, _, day in dated)
    allcall = open(args.allcall, errors="replace").read() if args.allcall else ALLCALL

    matrix = cases()
    with tempfile.TemporaryDirectory() as work:
        adif = os.path.join(work, "log.adi")
        common.write_adif(adif, [(call, "", band, mode, day.strftime("%Y%m%d")) for call, band, mode, day in dated])
        open(os.path.join(work, "ALLCALL7.TXT"), "w").write(allcall)
        doc = {"ctyFile": common.CTY, "adif": adif, "jt9": os.path.join(work, "jt9"), "band": common.BAND,
               "dialMhz": common.DIAL_MHZ, "cases": [
                   {"name": name, "lines": lines, "settings": common.settings(
                       station={"myCall": MY_CALL, "myGrid": MY_GRID}, filters=f,
                       decoder={"rxOffsetHz": RX_HZ, "reduceFalseDecodes": other.get("reduceFalseDecodes", False)},
                       highlight={"also73": other.get("also73", True), "byMode": other.get("byMode", False)})}
                   for name, f, other in matrix]}
        path = os.path.join(work, "input.json")
        json.dump(doc, open(path, "w"))
        ours = common.run(args.driver, path)
        cty = port.AD1CCty(common.CTY)
        log = port.WorkedBefore(adif, cty)

    if args.tamper:
        ours[("no filter", 0)]["band"] = False

    explained = {name: [] for name, _ in DIFFERENCES}
    unexplained, compared = [], 0
    for name, f, other in matrix:
        s = wsjtx_settings(f, other, tx_log, allcall, today)
        for i, line in enumerate(lines):
            theirs = port.process_decode(line, s, cty, log)
            for pane in ("band", "rx"):
                compared += 1
                mine = ours[(name, i)][pane]
                if mine == getattr(theirs, pane):
                    continue
                d = {"line": line, "pane": pane, "s": s, "theirs": not mine,
                     "sender": port.DecodedText(line).de_call_and_grid()[0]}
                text = "%s: %s  %s: %s" % (name, line[24:].strip(), "Band activity" if pane == "band" else "Rx Frequency",
                                           "only here" if mine else "only in WSJT-X")
                why = next((n for n, applies in DIFFERENCES if applies(d)), None)
                (explained[why] if why else unexplained).append(text)
    return common.report("Filters", compared, explained, unexplained, args.show)


if __name__ == "__main__":
    sys.exit(main())
