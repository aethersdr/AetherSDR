---
title: "Memory Channels"
slug: "/memory-channels"
description: "The Memory Channels dialog stores and recalls operating setups — frequency, mode, filter, repeater offset, tone, squelch, step and digital-mode offsets — for quick recall."
---

The Memory Channels dialog stores and recalls operating setups — frequency,
mode, filter, repeater offset, tone, squelch, step and digital-mode offsets —
for quick recall. On a FlexRadio it is an editor for the radio's own memory
bank.

Open it from **Tools → Memory...**

For quick recall while operating, the panadapter's overlay **Memory** button
opens a browse panel (see [Memory browse panel](#memory-browse-panel)).

<img src="/img/screens/memory-dialog.png" width="1000" alt="Memory Channels window with a search box and a Profile filter set to All Memories. The table has columns Group, Owner, Frequency, Name, Mode, Step, Offset Dir, Repeater Offset and Tone Mode and lists five memories owned by KI4TTZ, two FM repeater channels on 146 MHz with CTCSS, and 20 m and AM broadcast entries in DIGU, RTTY and AM. A tip line explains how to tune and edit, and the buttons along the bottom are Add, Tune, Select All, Import…, Export… and Remove, with 1 of 5 selected." />

*The Memory Channels window, listing the memories stored in the radio.*

The window has no title bar. Drag any empty part of it to move it, and drag an edge or corner to resize it; it reopens at the size and place you left it. Close it with the round **✕** in the top-right corner, **Esc** or **Ctrl+W** (**⌘W** on macOS); while the search box holds text, **Esc** clears it first. **View → Frameless Window** does not apply to it.

## Using memory channels

### Finding a memory

- **Search** — type a memory name and press Enter to jump to that entry; the
  table filters as you type
- **Profile** — show "All Memories" or only the memories of one global
  profile

### Quick interactions

- **Double-click any row** — tunes the active slice to that memory
- **Shift-click** a range — selects multiple rows
- **Ctrl-click** (Command-click on macOS) rows — adds/removes rows from the
  selection
- **Edit in place** — click a selected cell (or press F2) to edit it; Tab
  moves between fields
- **Recall restores the whole setup** — mode, filter and slice settings, not
  just the frequency

### Importing and exporting

**Import...** detects the file format automatically:

- **SmartSDR CSV** (the format **Export...** writes)
- **CHIRP-next generic CSV** — import only

The result reads "Imported N … (format)". Export always writes SmartSDR CSV.

An import stops if the original radio connection or memory store changes. Records already completed remain in that store; unfinished records are not redirected to another radio. If a new radio slot cannot be populated, AetherSDR attempts cleanup only while that original slot is still identifiable. An unanswered request can leave a partial slot; inspect the memory list before retrying.

To move a whole radio database (memories along with profiles) between
SmartSDR and AetherSDR, use **Profiles → Import/Export Profiles...**; see
[Profile Management](./profile-management.md).

### Memory browse panel

The **Memory** button in the panadapter's overlay menu opens a compact list
(Frequency, Name) for recall without the full dialog. Its **Add Memory**
button always stores the **active** slice. The panel fits the panadapter height
when you open it or resize the window. In a short panadapter, use the mouse
wheel or the list's vertical scrollbar to reach every memory; **Add Memory**
stays above the scrolling list.

Select the **Search memories** magnifying-glass icon beside **Add Memory** to
show a filter directly below it. Results update as you type, ignoring letter
case, and match the displayed **Name** label: the stored name, or its group or
`Memory N` fallback when unnamed. Typing or pressing Enter in the filter does not recall a memory;
select a result to recall it. Clear the field to restore the full list, or
select the search icon again to hide the field and clear its filter. The query
is not saved between application sessions.

When SpotHub's **Memories** toggle is on, every memory also appears as a
marker on the panadapter at its frequency. See [SpotHub](./spothub.md).

<img src="/img/screens/memory-browse-panel.png" width="252" alt="Memory panel with Add Memory and a Search memories icon at the top. The Search memory names field is expanded above the Frequency and Name list, populated with synthetic Memory 1 through Memory 14 entries." />

*The Memory panel with Search memories expanded below Add Memory.*

### Memory profiles

On a FlexRadio, memories are grouped by global profile. Use the **Profile**
filter to see one profile's memories; manage the profiles themselves in
**Profiles → Profile Manager...** (see [Profile Management](./profile-management.md)).

### Manage channels with an assistant

Ask your MCP-connected assistant to find repeaters for a city, show their
operator sources and confirmed input/output settings, and add the channels you
select. The assistant can inspect the destination bank first, create entries
with explicit frequencies and tones, and verify each write without tuning the
radio. For a group rename, it can list the group, show the affected channels,
and patch each selected entry by its ID and revision. If another operator has
edited a row, the assistant should reread it before proposing a new patch.
Each change is saved independently. Ask for a summary of which channels were
added, skipped, changed, or still need checking before repeating a group edit.

New channels use the mode’s receive filter unless you specify filter edges.
For example, an FM channel starts at −8000 to 8000 Hz. Enter tones in tenths
of a hertz. Editing one field leaves the other settings alone.

If the assistant cannot verify a write, check the list on the original radio
or computer before trying again. Wait for any sync to finish and compare the
channel name, group and frequency. A FlexRadio can save an edit without
sending the new values back. If the assistant reports a stale list, reconnect
to the same radio when convenient and check the channel again before editing
or deleting it. A reconnect clears the record of earlier
requests, so repeating a create can leave two copies.

Flex memories belong to the connected radio. For a local bank, including
imported Icom channels, the edits are stored in AetherSDR. [Connect an MCP
assistant](./automation-bridge-and-mcp.md).

## Reference

### Table columns

Sortable columns:

| Column | What |
|---|---|
| Group | Grouping label (the profile the memory belongs to) |
| Owner | Callsign that created the memory |
| Frequency | Frequency in MHz |
| Name | User-assigned name (e.g. "K7ID Repeater") |
| Mode | USB, LSB, CW, FM, etc.; FreeDV uses FDVU or FDVL, with FDV also available for existing memories; RAD2 for RADE V2 |
| Step | Tuning step in Hz |
| Offset Dir | Up / Down / Simplex |
| Repeater Offset | MHz |
| Tone Mode | CTCSS / DCS tone mode |
| Tone Value | Hz (CTCSS) or DCS code |
| Squelch, Squelch Level | Squelch on/off and level |
| RX Filter Low, RX Filter High | Receive filter edges |
| RTTY Mark, RTTY Shift | RTTY settings |
| DIGL Offset, DIGU Offset | Digital-mode offsets |

### Buttons

| Button | Action |
|---|---|
| **Import...** | Import memories from a CSV file (see below) |
| **Export...** | Export the displayed memories to CSV |
| **Add** | Create a new memory from the active slice, preserving its mode and receive-filter edges |
| **Tune** | Tune the active slice to the selected memory (also: double-click any row) |
| **Select All** | Select every visible row |
| **Remove** | Delete the selected memory or memories |

The selection count is shown beside the buttons.

### Where memories live

- **FlexRadio:** memories live on the **radio**. They persist across power
  cycles and every client connected to the radio sees them.
- **Radios without memory slots** (Hermes-Lite 2, KiwiSDR receivers, Demo
  mode): AetherSDR stores the memories on your computer, with the same dialog,
  browse panel, CSV import/export and panadapter markers. This is **one shared
  bank** used by all such radios, not one per radio.
- **Networked Icom:** where the radio supports it, a **Sync Memories** button
  reads the radio's memory channels into the list (on the IC-705, choose a
  memory group first). The imported channels join the shared computer-side
  bank. Editing that bank does not write channels back to the Icom radio;
  Sync updates tuning data while preserving your name, owner and group annotations.
  On the IC-7851, sync reads channels 1–99. Recall restores the selected
  receiver's saved mode, filter and DATA variant (off, D1, D2 or D3). PSK
  and PSK-R entries are display-only. If the connection drops during sync,
  reconnect and select **Sync Memories** again.
  Memories saved with Split enabled are display-only. Because Icom memory
  channels do not store a per-channel squelch setting, recalling a synced Icom
  memory leaves your live slice squelch unchanged. If you edit **Squelch** or
  **Squelch Level** on that entry, recall applies your saved setting, including
  Off at level 0, even after you restart AetherSDR.

Computer-side changes are coalesced before writing to `AetherSDR.db` and flushed on disconnect or exit. A storage failure is reported; seeing a row in the current list alone does not prove it was saved to disk.

## Troubleshooting

### Tune is disabled for a synced IC-705 memory

Connect to the radio and select one memory. If you previously synced a memory
with Split OFF and **Tune** is still disabled, choose its radio memory group
and click **Sync Memories** again to refresh the saved tuning data.

### Some memories are missing from the list

The **Profile** filter is showing one profile's memories, or the search box is filtering the table.

1. Set **Profile** to "All Memories".
2. Clear the **Search** box.

### An import or removal stopped after reconnecting

The operation belongs to the connection and slots you originally selected.

1. Let the current connection finish loading its memory list.
2. Check which records completed and whether any partial slot remains.
3. Select the intended records again before retrying.

### Memories don't appear as markers on the panadapter

The markers come from SpotHub.

1. Open **Settings → SpotHub...** and turn on the **Memories** toggle. See [SpotHub](./spothub.md).

## See also

- [Net Scheduler](./net-scheduler.md) (reminders for recurring nets, with one-click tuning)
- [Profile Management](./profile-management.md)
- [SpotHub](./spothub.md)
- [Networked Icom](./networked-icom.md)
