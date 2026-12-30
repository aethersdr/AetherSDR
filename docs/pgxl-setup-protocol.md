# PGXL setup protocol

What the Power Genius XL setup window (`src/gui/PowerGeniusSetupDialog.cpp`)
sends to the amplifier on TCP port 9008, and where each fact comes from.

**Sources**

1. FlexRadio, "PowerGenius XL API Documentation", March 2024, firmware 3.8.8,
   [copy](https://github.com/sm6srw/node-red-contrib-power-genius/tree/main/API%20Docs).
2. 4O3A, "Power Genius XL User Guide", firmware 3.9.9, October 2026.
3. Read commands sent to an SO2R PGXL on firmware 3.9.9 on 2026-12-27, amplifier
   in STANDBY. Nothing was written.
4. Earlier observations in
   [4o3a-remote-auth-hardware-evidence.md](4o3a-remote-auth-hardware-evidence.md)
   and `tests/pgxl_direct_protocol_test.cpp`.
5. Packet captures of TCP port 9008, made by the amplifier's owner on 2026-12-27
   while using 4O3A's Power Genius XL utility with the same amplifier. Every
   setting was read back after the restart.

No 4O3A program was disassembled or decompiled.

## Replies (source 3)

The serial number and addresses are replaced.

```text
info              R1|0|serial=<SERIAL>  version=3.9.9 protocol=1.0 mains=240
status            R2|0|state=STANDBY bandA=0 bandB=0 bsrcA=FLEX bsrcB=FLEX bsrcAutoA=0 bsrcAutoB=0 ... fanmode=STANDARD meffa=ACTIVE unkey=0 antA=0 ants=000
setup read        R3|0|ledintens=100 txdelay=16 inactivity-timeout=0 nickname=PowerGenius_XL authcode= ants=000000000 ant1name= ant2name= ant3name=
ifconf read       R4|0|address=<IP> netmask=0.0.0.0 gateway=0.0.0.0 dhcp=true dhcpstatus=true address-status=<IP> netmask-status=255.255.255.0 gateway-status=<GATEWAY>
catradio read=A   R5|0|type=None baud=9600 parity=N stopbits=1 civ=0 active=0
flexradio read=A  R7|0|serial= txant=ANT1 ptt=LAN active=0
```

`flexradio read` reported an empty serial and `active=0` for both ports while
`status` named a FlexRadio on both. The reason is not known.

## Writes

| Command | Source |
|---|---|
| `setup nickname= meffa={AUTO\|OFF} ledintens={0..150} fanmode= [authcode=]` | 4, 5 |
| `ifconf address= netmask= gateway= dhcp={true\|false}` | 1, 5 |
| `flexradio ampslice={A\|B} serial= txant={ANT1\|ANT2} ptt={LAN\|RCA} active={0\|1}` | 1, 5 |
| `catradio ampslice={A\|B} active= type= baud= parity= stopbits= civ=` | 1, 5 |
| `save` stores the configuration and restarts the amplifier | 1, 5 |

From source 5:

- The utility writes every group on each save, then `save`, and reads nothing
  back in between. The amplifier
  accepted a new connection about 12 seconds later.
- `catradio type=` words seen: `None`, `Elecraft_1`, `Icom`, `Kenwood_2`.
- `type=None active=1` is accepted, then stored as `active=0`.
- `civ=00` reads back as `civ=0`; `civ=94` reads back unchanged.
- With `dhcp=true` the stored `netmask` and `gateway` read back as `0.0.0.0`.
- `ledintens` is 0 and 150 at the ends of the utility's slider.
- An access code was set, repeated, changed and cleared (`authcode=`).
  Firmware 3.9.8 refused a `setup` that repeated the stored code (source 4), so
  the window leaves an unchanged code out.
- The utility also reads and writes `tciradio`, which the window does not use.

From this window, on the same amplifier: `flexradio` writes were accepted, but
`flexradio read` still reported the old values before `save`. So the settings are
compared only after the restart. The amplifier's owner then applied changes from
the window, which reported them kept; that exchange was not captured.

## Not confirmed

- The `type` words of the utility's other CAT radio types.
- Whether `civ` is decimal or hexadecimal. The window takes hexadecimal digits.
- Parity and stop bits other than `N` and `1`.
- The 3WAY model's `ants` and `ant1name` to `ant3name` fields.
