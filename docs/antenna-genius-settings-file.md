# The Antenna Genius settings file

AG Setup imports and exports the settings file of 4O3A's Windows utility
(`src/models/AntennaGeniusSettingsFile`). 4O3A does not document the format.

**Sources.** Files exported by utility 4.1.19 from an 8-antenna, 2-port device
on firmware 4.1.19, compared with that device's replies to the
[public TCP/IP API](https://github.com/4o3a/genius-api-docs/wiki); the user's
reports of using the utility; and the published user guide. No 4O3A program file
was examined.

The file is one line of UTF-8 JSON without a byte-order mark:
`{"Antennas":[…],"Bands":[…],"OutputGroups":[…]}`.

| Field | Meaning | Device field |
|---|---|---|
| `Index` | Antenna, band (1–15), group or output number. Output numbers run across all groups. Band 0 is left out. | ID |
| `Name` | Text with spaces | `name`, `_` for a space |
| `TX`, `RX`, `Inband` | Band masks, decimal; bit 0 is "None" | `tx`, `rx`, `inband`, hex |
| antenna `Hotkey` | Windows key code + 65536 Shift, 131072 Ctrl, 262144 Alt | `hotkey`, hex |
| `FreqStart`, `FreqStop` | MHz, six decimals | `freq_start`, `freq_stop` |
| `Mode` | 1 = antenna, 0 = band | `mode` ANT, BAND |
| `Antenna`, group `Bands` | Antenna number or decimal band mask; 0 when the mode does not use it | `antenna`, `bands` |
| `AntennaItem` | A copy of the group's antenna, or `null` | — |
| `AllowNone` | Boolean | `allow_none` |
| output `State` | Four numbers of 32 relays each; the first two hold relays 1–32 and 33–48 | `state`, hex |
| output `ToggleRX` | Boolean | `trx` |

**Not in the file**, even when set: device name, in-band port, band protection,
port source, FlexRadio PTT source and output hotkeys.

**Importing in the utility** changes the device at once. It replaces antennas,
bands and groups, and removes groups the file lacks. It ignores antenna hotkeys,
zero or not. Utility 4.1.19 imported a file written by AetherSDR with antennas,
bands, and output groups in both modes, and the device then held those values.

**Not known**, so refused in both directions: how relay 32 is written, a nonzero
output `Mask`, the last two `State` numbers, and files from a stacked pair.
