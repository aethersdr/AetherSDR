"""What highlight.py and filters.py share: decode lines, the log, and running a program on a JSON file."""
import json
import os
import re
import subprocess

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CTY = os.path.join(REPO, "resources", "cty.dat")
BAND, DIAL_MHZ = "20m", 14.074


def jt9_line(snr, dt, hz, message):
    """A line as jt9 prints it; WSJT-X reads the message from column 24 and expects the padding."""
    return "120000%4d%5.1f%5d ~  %-40s" % (snr, dt, hz, " ".join(message.split()).upper())


def read_all_txt(path):
    """The FT8 decodes of an ALL.TXT, WSJT-X's or AetherSDR's, as jt9 lines, each message and frequency once."""
    seen, lines = set(), []
    for text in open(path, encoding="utf-8", errors="replace"):
        m = re.match(r"\d{6}_\d{6}\s+[\d.]+\s+Rx\s+FT8\s+(-?\d+)\s+(-?[\d.]+)\s+(\d+)\s+(.+?)(?:\s{2,}.*)?$", text.rstrip())
        if m and (m[3], m[4]) not in seen:
            seen.add((m[3], m[4]))
            lines.append(jt9_line(int(m[1]), float(m[2]), int(m[3]), m[4]))
    return lines


def write_adif(path, records):
    """(call, grid, band, mode, date yyyymmdd) each."""
    with open(path, "w") as f:
        f.write("Test log\n<EOH>\n")
        for call, grid, band, mode, date in records:
            fields = [("CALL", call), ("GRIDSQUARE", grid), ("BAND", band), ("QSO_DATE", date), ("TIME_ON", "110000")]
            fields += [("MODE", "MFSK"), ("SUBMODE", "FT4")] if mode == "FT4" else [("MODE", mode)]
            f.write(" ".join("<%s:%d>%s" % (k, len(v), v) for k, v in fields if v) + " <EOR>\n")


def settings(**pages):
    """A settings document as Ft8ToolConfig stores it; what is left out has its default."""
    return {"active": "test", "sets": {"test": pages}}


def run(program, path):
    """The program's output lines, decoded, keyed by (case, line number)."""
    p = subprocess.run([program, path], capture_output=True, text=True, timeout=900)
    if p.returncode:
        raise SystemExit("%s exited %d: %s" % (program, p.returncode, p.stderr.strip()[-500:]))
    rows = [json.loads(l) for l in p.stdout.splitlines() if l.startswith("{")]
    return {(r["case"], r["i"]): r for r in rows if "case" in r}


def report(title, compared, explained, unexplained, show):
    """Prints the groups of differences; the exit code."""
    print("%s: %d compared, %d differ as listed, %d differ otherwise"
          % (title, compared, sum(len(v) for v in explained.values()), len(unexplained)))
    for name, items in explained.items():
        print("\n%5d  %s" % (len(items), name))
        for text in items[:show]:
            print("       " + text)
    if unexplained:
        print("\nNOT EXPECTED:")
        for text in unexplained[:40]:
            print("  " + text)
    unused = [name for name, items in explained.items() if not items]
    if unused:
        print("\nListed differences that no longer happen: remove them.")
    return 1 if unexplained or unused else 0
