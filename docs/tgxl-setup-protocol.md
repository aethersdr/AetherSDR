# TGXL setup protocol

What the Tuner Genius XL setup window (`src/gui/TunerGeniusSetupDialog.cpp`)
sends to the tuner on TCP port 9010, and where each fact comes from.

**Sources**

1. 4O3A, "Tuner Genius XL Protocol Description", linked from #7250.
2. 4O3A, "Tuner Genius XL User Guide", firmware 1.2.44, October 2026.
3. Packet captures of TCP port 9010, made by the tuner's owner on 2026-12-27
   while using 4O3A's Tuner Genius utility with an SO2R tuner on firmware 1.2.44.

No 4O3A program was disassembled or decompiled.

## Replies (source 3)

Serial numbers and addresses are replaced.

```text
info            R1|0|info serial=<SERIAL> version=1.2.44 nickname=Tuner_Genius_XL
setup read      R45|0|setup nickname=Tuner_Genius_XL code= backlight=128 bypass1=0 bypass2=0 tuneptt1=1 tuneptt2=1 dimtimeout=1200 dimlevel=50 tunemethod=0
ag read         R52|0|ag active=1 serial=<SERIAL>
pgxl get        R51|0|pgxl active=0 serial= bind=0
lan read        R49|0|lan ch=1 active=0 serial=
                R49|0|lan ch=2 active=0 serial=
band read       R135|0|band ch=1 id=1 ant=1 name=Vert bypass=0 bypass_start=0.00 bypass_stop=0.00 min_swr=1.25
                (one line for each row, then an empty reply)
ag list         R59|0|ag serial=<SERIAL> name=Antenna_Genius ports=2 antennas=8
pgxl list       R58|0|pgxl serial=<SERIAL> nickname=PowerGenius_XL version=3.9.9
lan list        R60|0|
```

`lan read` has no closing empty reply. The lists and `band read` have one.

## Writes

| Command | Source |
|---|---|
| `flexradio set ch= active= serial= antenna= source=` | 1, 3 |
| `catradio set ch= active= type= baud= control= civ=` | 1, 3 |
| `setup set nickname= code= backlight= bypass1= bypass2= tuneptt1= tuneptt2=` | 1, 3 |
| `setup set … dimtimeout= dimlevel=` | 3 |
| `ag set active= serial=` | 3 |
| `pgxl set active= serial= bind=` | 3 |
| `lan set ch= active= serial=` | 3 |
| `band set ch= id= [ant=] bypass= bypass_start= bypass_stop= min_swr=` | 3 |
| `ifconf set dhcp= ip= netmask= gateway=` | 1, 3 |
| `save` | 1, 3 |

From source 3:

- None of 14 saves restarted the tuner or closed the connection. Each followed an
  `ifconf set` that repeated the stored values and was answered `0`. The window
  expects a restart only after any other answer.
- For a moment after a save, `status` names no FlexRadio.
- A `setup set` that repeated the stored access code was accepted, and both the code
  and the new brightness were kept.
- With an Antenna Genius link, `band` has a row for each antenna, all with `ch=1`.
  Without one, it has a row for each port and no `ant`. The tuner keeps both sets.
- `band read` was empty until the first save.
- Bands 1 to 7 are 160, 80, 60, 40, 30, 20 and 17 m, in the order the utility shows
  them. Band 2 was confirmed by a write.
- `dimtimeout` was 1200, 3600 and 660, and `dimlevel` 50, 32 and 51.

## Not confirmed

- `dimtimeout` in seconds: every value seen is a whole number of minutes.
- Bands 8 to 11 as 15, 12, 10 and 6 m, which follows the order of the others.
- The limits of the dim settings and the minimal SWR. The window allows 1 to 60
  minutes, a level of 0 to 100, and an SWR of 1.00 to 3.00. A stored value outside
  them stays until it is edited.
- A `band` row with `bypass=1`, and `pgxl set` with a serial number. No capture has
  either.
- `lan` with a device. The tuner found none.
- The answer to `ifconf set` when a restart is needed, and the restart itself.
- `tunemethod`, which is never sent, and `bind`, which is sent back unchanged.
- The 1x3 model.
