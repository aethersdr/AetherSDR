# FT8 highlighting and filters against WSJT-X

Two comparisons of what the FT8/FT4 window shows with what WSJT-X 3.0.2 shows, on the same decodes, settings, log and
`cty.dat`. The window is the real one, offscreen (`ft8_window_driver`).

- **`highlight.py`**: the rule that colors each decode, and its country. The other side is WSJT-X's own code, compiled unchanged
  into a small program (`oracle/`).
- **`filters.py`**: which decodes reach **Band activity** and **RX/QSO** under each filter. WSJT-X does this inside its
  main window, which can't be built apart, so the other side is `filters_port.py`: its rules in Python, written from its
  sources without looking at AetherSDR's.

Each script lists the differences it expects, with the reason, in `DIFFERENCES`. It exits 1 for any other difference, and for
a listed one that no longer happens. Run them after a change to `Ft8Highlighter`, `Ft8DecodeFilter`, `Ft8FalseDecodeFilter`,
`WorkedBefore` or `CtyDatParser`. They aren't part of the default build or of CI.

**Needs**
- For `highlight.py`: a source tree of WSJT-X 3.0.2 and a build of it (for its Fortran library), Boost and Qt 6. Built on
  macOS so far.
- For `filters.py`: nothing more than Python 3.

**Run**

```sh
cmake --build build --target ft8_window_driver
cmake -S tools/ft8-wsjtx-compare/oracle -B build-oracle -DCMAKE_PREFIX_PATH=<Qt> \
    -DWSJTX_SOURCE=<WSJT-X tree> -DWSJTX_BUILD=<its build>
cmake --build build-oracle

cd tools/ft8-wsjtx-compare
python3 filters.py --driver ../../build/ft8_window_driver
python3 highlight.py --driver ../../build/ft8_window_driver --oracle ../../build-oracle/wsjtx_highlight_oracle
```

`--decodes ALL.TXT` adds decodes of your own, from WSJT-X's or AetherSDR's file. `--tamper` changes one answer, to see that the
script notices.

**Results, 2026-12-23**, with 463 messages received on 20 m: nothing but the listed differences, in 2,100 decodes for
`highlight.py` and 54,908 answers for `filters.py`.
