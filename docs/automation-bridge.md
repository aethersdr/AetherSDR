# Agent Automation Bridge

> **AI agents (Claude, Codex, …) read this first.** This doc is written for
> *you*, an agent working in this repo who needs to introspect or capture the
> running GUI — to verify a change, assert on UI state, or grab the panadapter.
> Everything below is copy-pasteable. Skip to [Quickstart](#quickstart) and go.

AetherSDR is a **Qt 6 Widgets** native app — no QML, no web layer, so there is
no DOM or browser tooling to drive. The automation bridge is the in-process
substitute: an opt-in command channel that exposes the widget tree and lets you
capture any widget (including the GPU panadapter) as a PNG. It is the
deterministic, cross-OS way to do "snapshot → act → assert" testing of the UI.

Introduced in issue
[#3646](https://github.com/aethersdr/AetherSDR/issues/3646) (Phase 0). Off in
production; it only exists when you ask for it via an env var.

---

## When to use it

| Goal | Use the bridge? |
|---|---|
| Assert a control's state after a change (slider value, button checked, label text) | **Yes** — `dumpTree`, read the `value` field. No screenshot needed. |
| Confirm a widget exists / is enabled / has the right accessibleName | **Yes** — `dumpTree`. |
| Capture what the panadapter/waterfall actually rendered | **Yes** — `grab SpectrumWidget`. |
| Visually check a dialog or applet layout | **Yes** — `grab <widget>` → view the PNG. |
| Click a button or move a slider programmatically | **Yes** — `invoke <target> <action> [value]`. |
| Read live model truth (freq, mode, center, dBm, NB/NR) | **Yes** — `get radio\|slice\|pan …`. Assert on state, no pixels. |
| Key the radio (MOX/PTT/Tune) | **Only deliberately** — `invoke` refuses transmit controls by design; the dedicated [transmit verbs](#transmit-verbs--gated) (`key`/`cwx`/`txtest`/`atu`) work **only** under `AETHER_AUTOMATION_ALLOW_TX=1` (see [TX safety](#tx-safety)). Drive (`transmit rfpower\|tunepower`) never keys and needs no permission; the power ceiling bounds it. |
| Read client-side DSP / window / floor state | **Yes** — `get dsp`, `dumpTree` `windowState`, `floors`. |

---

## Quickstart

```bash
# 1. Build with the bridge available (it's compiled in unconditionally;
#    the env var below is what turns it on at runtime).
cmake --build build --parallel

# 2. Launch the app with the bridge enabled.
AETHER_AUTOMATION=1 ./build/AetherSDR.app/Contents/MacOS/AetherSDR &   # macOS
#   AETHER_AUTOMATION=1 ./build/AetherSDR &                            # Linux/Windows

# 3. Drive it. The dependency-free probe needs no Qt:
python3 tools/automation_probe.py ping
python3 tools/automation_probe.py demo --out /tmp/phase0   # → tree.json + panadapter.png
```

`demo` produces the two canonical artifacts: a semantic snapshot of the UI
(`tree.json`) and a PNG of the live panadapter (`panadapter.png`). View the PNG
to confirm a visual change; parse the JSON to assert on control state.

For headless / CI runs, add `QT_QPA_PLATFORM=offscreen` — no display required.
Saved-radio autoconnect follows the `AutoConnectToLastRadio` setting; a bridge
run reconnects to the last radio just as an interactive launch does. Use the
`connect` verb to drive a specific radio, or clear the setting to start idle.

Parallel worktrees should give each bridge a stable automation identity and a
human-readable agent name:

```bash
AETHER_AUTOMATION=1 \
AETHER_AUTOMATION_IDENTITY=issue-4166-worktree \
AETHER_AUTOMATION_AGENT_NAME=Codex-GPT-5.6 \
AETHER_AUTOMATION_SOCKET=aethersdr-4166 \
./build/AetherSDR.app/Contents/MacOS/AetherSDR
```

`AETHER_AUTOMATION_IDENTITY` deterministically selects a process-scoped Flex
GUI client UUID, so concurrent worktrees do not displace one another through
the radio's duplicate-client takeover behavior. If it is omitted, the socket,
automation label, or PID is used in that order (transient identity, so multi-slice
session restore is not preserved across runs; set a stable identity when testing
session persistence). `AETHER_AUTOMATION_AGENT_NAME`
sets the station label shown to other Multi-Flex clients; the legacy
`AETHER_AUTOMATION_STATION` and then `AETHER_AUTOMATION_LABEL` are fallbacks,
followed by the neutral default `Automation`. The agent name is display-only
and is never used as the UUID because several worktrees may use the same LLM.

The identity also decides what the radio gives back. A FlexRadio restores
per-client panadapter state (WNB on/off and level, for one) keyed by the GUI
client UUID, so a run under an automation identity gets that identity's last
state, not the operator's. To check that a radio-owned setting survives an
AetherSDR restart *for the operator*, first close any other AetherSDR instance
using the same settings store, then launch without `AETHER_AUTOMATION` and
enable the bridge from Radio Setup → Network instead. The app uses the
persistent `GUIClientID` when it can acquire the identity lock; otherwise it
falls back to a transient UUID, which would invalidate this comparison. The
same token works. If you do not normally run the bridge, disable it again
afterwards: the Radio Setup setting is saved across launches, unlike the
process-only `AETHER_AUTOMATION` override.

Seen on a FLEX-8600 (firmware 4.2.20.41343) while proving #6070: the same
radio restored WNB on (level 50) for the operator's identity and off (level
90) for the automation identity, with no client WNB command sent in either
fix-build run.

Automation identities never overwrite the user's persistent `GUIClientID`.

KiwiSDR compression can be forced for diagnostic runs by adding
`AETHER_KIWI_SND_COMP=1` and/or `AETHER_KIWI_WF_COMP=1` at launch. These are
receive-only automation knobs: SND changes the outbound sound setup request
from `SET compression=0` to `SET compression=1`; W/F changes the outbound
waterfall setup request from `SET wf_comp=0` to `SET wf_comp=1`. The runtime
still decodes the actual observed frame layout. The `get kiwi` snapshot exposes
top-level `diagnosticSoundCompressionRequested` and
`diagnosticWaterfallCompressionRequested` fields, plus connected profiles'
per-stream `compressedRequested`, so automation can assert that the process
launched with the intended diagnostic mode and then separately check
`compressedObserved`. Kiwi profile `state` may also report
`busy`, `waiting`, `camping`, or `camp_disconnected`; the profile `metadata`
object includes typed busy/camping fields such as `campStatus`,
`campReceiverChannel`, `campQueuePosition`, `campQueueWaiters`, and
`campQueueReloadRecommended` when the server reports them.

On macOS, do not host the bridge from a Codex-style sandboxed command. The
native Cocoa platform can abort during `QApplication` startup if pasteboard or
HIServices are unavailable, before AetherSDR reaches the automation bridge; with
`QT_QPA_PLATFORM=offscreen`, the same sandbox can still deny the `QLocalServer`
socket the bridge needs. When the MCP wrapper is configured, prefer its secure
[`app_instance`](#secure-fresh-build-handoff) launch. For a manual launch, run
outside the command sandbox instead:

```bash
QT_QPA_PLATFORM=offscreen AETHER_AUTOMATION=1 ./build/AetherSDR.app/Contents/MacOS/AetherSDR &
```

---

## Repeatable CLI proofs

Run `python3 tools/automation_probe.py --socket SOCKET batch proof.json`.
Use `batch -` or just `batch` to read the same JSON array from stdin.
For example, on a proof instance launched with TX disabled:

```json
[
  {"request": {"cmd": "whoami"}, "expect": {"txAllowed": false}},
  {"request": {"cmd": "grab", "target": "connectionPanel"}}
]
```

The probe checks the plan's structure before connecting, reads the build SHA
with `ping`, then runs the steps in order on the same authenticated connection.
For a build-specific proof, add a first `ping` step with `expect` set to
`{"build.sha": "YOUR_BUILD_SHA"}`. Use the exact value reported by `ping`,
including its abbreviation. A request uses the bridge's JSON fields.
`expect` maps dotted object paths to exact JSON scalar values. A missing field
fails even when the expected value is `null`. All numbers must be finite.

Review a plan before running it. Its commands can change controls and write
files. Each `grab` without a path saves a separate temporary PNG, even when
you capture the same widget twice. Use distinct output paths within a plan.
The CLI resolves relative paths for `grab` and `audioCapture read` against
its working directory. An explicit destination can replace an existing file.
For positional captures, use `args` alone with `cmd`. Use named fields for
widget names that contain spaces. A pan capture takes a string index such
as `"selector": "1"`.

For asynchronous model updates, put a separate read after the action:

```json
{"request": {"cmd": "get", "model": "slice", "selector": "active", "property": "mode"}, "expect": {"value": "USB"}, "wait_ms": 3000}
```

`wait_ms` accepts 1–120000 milliseconds and polls a successful `get`, `ping`,
or `whoami` reply until its fields match. The deadline includes the first
read and all reply time. A bridge error stops the batch.
Other requests run once with a 120-second response timeout. Earlier actions
may have taken effect when a later step fails. Use a specialized runner for
operations that need conditional restoration, log subscriptions, or TX cleanup.

Once execution starts, stdout contains one JSON verdict with the count of
passed steps, the build SHA when available, and paths reported by successful
`grab` and `audioCapture read` commands. A failed step adds its one-based
index, command and error, plus the expected and observed field when available.
Step zero identifies the initial connection and build check. The CLI exits
0 on success or 1 on execution failure. Invalid plans, unreadable input and
missing socket selection exit 2 with a diagnostic on stderr only. Ctrl-C
during execution exits 130. A request already sent may still complete.
Use `--verbose` to write individual replies to stderr.

## MCP server — drive the bridge from any AI assistant

`tools/aether_mcp.py` wraps this bridge in the Model Context Protocol, so
an MCP-capable coding assistant (Claude Code, Cursor, Copilot, Codex CLI,
Gemini CLI, …) can validate your PR against the running app natively —
no socket scripting required. Use MCP to explore a UI change interactively.
Use a [CLI batch](#repeatable-cli-proofs) to rerun a known proof.

**Setup** (zero dependencies — plain Python 3):

1. Register the server with your assistant:
   - **Claude Code**: nothing to do — the repo's `.mcp.json` registers it;
     approve the prompt on first use. (Manual: `claude mcp add aethersdr
     -- python3 tools/aether_mcp.py`)
   - **Cursor / Windsurf / others**: add to your MCP config:
     ```json
     {"mcpServers": {"aethersdr-automation": {
        "command": "python3", "args": ["tools/aether_mcp.py"]}}}
     ```
   - **Windows**: use `python` (or `py -3`) instead of `python3`.
2. Launch through `app_instance` (recommended for a fresh proof build), or
   manually with `AETHER_AUTOMATION=1 ./build/AetherSDR`.

**Typed tools.** Activity reporting — `set_agent_activity`; process handoff — `app_instance`;
introspection — `bridge_status`,
`dump_tree` (with a `filter` arg), `grab_widget` (set `inline: false` for metadata and file path only; optional
`path` for where the PNG is written, else a temp file),
`get_state`, `get_log`, `floors`, `streams`; driving — `invoke`, `gesture`
(on a target-not-found failure it appends `did_you_mean` candidates),
`shortcut`, `tune`, `slice`, `pan`, `record`, `mark`, `window`, `menu`;
assert/await — `assert_state` / `wait_for` (read a model property and
check/await a value — validation reads as pass/fail, not a manual diff);
connection — `connect` / `disconnect`; audio — `capture_audio`; and
`bridge_command` (raw escape hatch for everything else).

The verbs kept behind `bridge_command` on purpose: the low-level widget
primitives (`close`, `hover`, `tooltip`, `scrollTo`, `drag`, `showMenu`,
`contextMenu`, `rightClick`, `hitTest`, `clickAt`, `doubleClick`,
`doubleClickAt` — `invoke`/`grab` cover the common cases), the transmit-keying verbs (`key`, `txtest`,
`atu`, `cwx`, `testtone` — gated by
`AETHER_AUTOMATION_ALLOW_TX`, deliberately less convenient), the non-keying
`transmit` drive verb (no permission, bounded by the power ceiling) and
`txwaterfall` display toggle, and the
niche/complex ones (`dss`, `layout`, `scale`, `panmessage`, `tci`,
`station`, `resize`, `qrz`).

**Agent activity.** Before driving AetherSDR through MCP or Computer Use, send
a short phrase such as “Testing meters”. Include what you are checking when it fits. For example, call
`set_agent_activity({"text":"Reading the meters to check which signal levels are available."})`.
When the step changes, call
`set_agent_activity({"text":"Tuning Slice A to 14.105 MHz and checking the readback."})`.
Short labels such as “Testing tuning” also work. Finish with
`set_agent_activity({"text":""})`. Existing radio notices take priority.
The wrapper pins the app instance and holds a local connection for the claim.
On success, `expiresInMs` gives the remaining claim lifetime in milliseconds
while active. The wrapper releases its pin at expiry or on a failed connection
to that instance. The next call resolves the currently selected app.
With the raw bridge, send `{"cmd":"agentActivity","text":"Testing meters"}`
on a connection you keep open. The same connection can replace or clear the
text. A competing caller receives `busy`. Closing the owner connection,
stopping the bridge, or five minutes without an explicit owner report clears the
badge and notice. For a long step, repeat its text before the deadline. Other
tool calls leave the deadline unchanged. The bridge strips Unicode control and format
characters, including bidi and zero-width controls, simplifies whitespace, and displays the first 64 Unicode
code points. Only an explicitly empty string releases the claim. Nonempty input
that leaves no display text returns an error and preserves the current report.
Observe-only sessions cannot claim the indicator.

**Prompts and resources.** The server also exposes an MCP **prompt**,
`validate_ui_change` (the loop below as a guided workflow — pass your
`widget` and `change`), and read-only **resources** that pull live state
as context without a tool round-trip: `aethersdr://widget-tree`,
`aethersdr://state/radio`, `.../slices`, `.../pans`, `aethersdr://verbs`.

A typical assistant validation loop for a PR:
`bridge_status` → `dump_tree filter=<your widget>` → `invoke` the
control you changed → `assert_state` / `wait_for` on the model property
that should have changed → `grab_widget` for a visual check.

**Access token.** Enabling the bridge in Radio Setup → Network mints a
random token (stored in your OS secret store via QtKeychain — macOS
Keychain / Windows Credential Manager / libsecret-KWallet, never in the
settings store — RFC #4603 bans credentials from it outright). Make it
available as `AETHER_MCP_TOKEN` only in the shell session that launches
your assistant, using a secret-safe input method that does not record the
value in shell history. `tools/aether_mcp.py` inherits it from the parent
process environment automatically, so no file needs to carry it. **Do not**
put the literal token in a shell profile or add an `env` block to `.mcp.json`
(or any other MCP config file) — those put a live credential on disk instead
of keeping it in your OS keychain and risk it landing in a commit. The bridge
rejects every verb except `ping` without a matching token. Headless/CI can
supply the token via `AETHER_MCP_TOKEN` directly, which overrides the keychain.

### Secure fresh-build handoff

Use the typed MCP `app_instance` tool when the MCP wrapper already has
`AETHER_MCP_TOKEN` from a secure runtime source (for example macOS Keychain,
Credential Manager, or libsecret) but a newly built app has a different secret-
store requester identity:

```json
{"action":"launch","worktree":"/absolute/path/to/AetherSDR","label":"issue-4354-proof"}
```

`worktree` must be an absolute AetherSDR Git worktree. The wrapper runs only its
canonical `build/AetherSDR` artifact (`build/AetherSDR.app/Contents/MacOS/AetherSDR`
on macOS), directly without a shell. It passes the wrapper token only in the
child process environment using the app's existing `AETHER_MCP_TOKEN` runtime
override; the token is never a command-line argument, MCP result, discovery
field, log message, or settings value.

Launch preserves an inherited `AETHER_SETTINGS_DIR`, or uses the normal saved
profile when it is unset. It honors `AutoConnectToLastRadio` and can connect
the saved radio during startup. Use a profile and connection authorized for
the task. The launcher does not disable autoconnect, change saved preferences,
or force simulator mode.

Each launch gets a unique explicit local socket and safe label. The wrapper
pins TX automation off with `AETHER_AUTOMATION_NO_TX=1`, removes any inherited
TX-enable flag, and refuses success unless token-free `ping` reports that auth
is required and authenticated `whoami` matches the exact child PID, socket, and
label with `txAllowed:false`.
All other MCP tools then target that owned socket. `status` inspects only the
owned process; `stop`, wrapper exit, or a failed launch terminates only that
process and releases its socket.

The tool fails closed if the wrapper has no token. It does not read, print, or
copy a secret from the app settings UI, so an assistant never needs to put the
credential in chat or a plaintext MCP configuration. Observe-only remains
operator-authoritative: if the saved setting is enabled, the launched instance
reports `readOnly:true` and mutating tools remain blocked.

What the token *does* and *doesn't* do: it opts a **specific** client in
and protects the secret at rest (nothing in a backed-up / synced /
screen-shared dotfile), across other user accounts, and over any network
reach. It is **not** a hard wall against a determined *same-user* process
on Linux/Windows — once your login keychain is unlocked, libsecret and
DPAPI hand the secret to any same-user caller (macOS, with its per-item
ACL prompt, is the exception). Treat it as "this app deliberately grants
this client access," not "same-user isolation."

The TX-safety gate is unchanged in spirit: the bridge refuses transmit-
keying controls regardless of who's calling (see [TX safety](#tx-safety)).
An assistant can only key your radio if **you** opt in — either by
launching with `AETHER_AUTOMATION_ALLOW_TX=1`, or by checking **"Allow
TX via MCP"** in Radio Setup → Network. That checkbox raises a one-time
confirmation spelling out that automated software will be able to
transmit and that you, the operator, remain responsible for all
emissions; once confirmed the choice persists. Toggling it drives the
same `m_txAllowed` gate live. Enabling grants permission but does not claim
unrelated operator, DAX, or TCI transmissions; the force-unkey watchdog arms
when the bridge actually accepts a TX-capable action.

For proof-build process owners, `AETHER_AUTOMATION_NO_TX=1` pins this gate off
even when the operator preference was previously enabled. The HL2 backend
reads the same answer (`AutomationBridgeSettings::launchTxAllowed()`) for its
own transmit gate in an automation run, so the two layers agree. The Radio Setup
checkbox is disabled for that process and live attempts to enable it are
ignored. `app_instance launch` always sets this pin and verifies it through
authenticated `whoami` before returning success.

### Observe-only (read-only) mode

For a look-but-don't-touch session — handing an assistant visibility
without letting it change anything — check **"Observe only"** in Radio
Setup → Network. The bridge then refuses **every** mutating verb and
answers only pure-introspection reads (`ping`, `verbs`, `whoami`, `get`,
`dumpTree`, `grab`, `cell`, the read-only `log` actions, `floors`, the inventory-only
`streams` actions, `interlock probe`, and `hitTest`). In particular, it blocks `log set/reset`
and `streams reset/resync/refresh`; the latter two stream actions clear local
diagnostics or request a fresh radio inventory. It is
enforced in the app, not in the MCP server, so no client can flip it
off; the refusal message points the operator back to the checkbox. The
toggle takes effect immediately on a running bridge — no restart — so
the intended flow works: start the app with the bridge off, check
"Observe only", then start the bridge. `ping` and `whoami` report the
current state as `readOnly`, and the MCP server surfaces it in
`bridge_status` as `bridge_read_only`. Headless/CI runs can pin it with
`AETHER_AUTOMATION_READONLY=1`.

![Observe only setting in Radio Setup → Network](assets/automation-observe-only.png)

---

## How it works (the contract)

- **Transport:** a `QLocalServer` — an `AF_UNIX` socket on macOS/Linux, a named
  pipe on Windows. No TCP port, no network exposure.
- **Framing:** newline-delimited. You send one request per line; you get back
  exactly one compact-JSON response line.
- **Request line** is *either* a bare command or a JSON object — both work:
  - `dumpTree`
  - `grab SpectrumWidget /tmp/pan.png`
  - `{"cmd":"grab","target":"SpectrumWidget","path":"/tmp/pan.png"}`
  - `{"cmd":"grab","args":"SpectrumWidget /tmp/pan.png","token":"..."}`
    (the optional `args` string uses the same positional parser as a bare
    command, which is useful when authenticated requests also need a token)
- **Discovery:** on startup the app writes the resolved socket path to
  `${TMPDIR:-/tmp}/aethersdr-automation.json`, so you never have to guess the
  platform-specific endpoint:
  ```json
  {"socket":"/var/folders/.../aethersdr-automation","name":"aethersdr-automation","pid":7326,"version":"26.6.3"}
  ```
  `tools/automation_probe.py` reads this automatically. Override the socket name
  at launch with `AETHER_AUTOMATION_SOCKET=<name>`.

### Driving it without the probe

Any language can talk to it; it's just a Unix socket and line-delimited JSON.
Raw shell example:

```bash
SOCK=$(python3 -c 'import json,os,tempfile; print(json.load(open(os.path.join(tempfile.gettempdir(),"aethersdr-automation.json")))["socket"])')
printf '{"cmd":"ping"}\n' | nc -U "$SOCK"
```

---

## Verbs

Every request is one verb. The table below is the **complete** catalog, grouped
by category; each verb links to its detailed section. A ⚠️ marks the
transmit-gated verbs (refused unless `AETHER_AUTOMATION_ALLOW_TX=1` — see
[TX safety](#tx-safety)).

| Category | Verb | One-liner |
|---|---|---|
| **Introspection** | [`ping`](#ping) | Handshake; returns app + version + build identity. |
| | [`verbs`](#verbs) | Machine-readable catalog of every verb + aliases + help. |
| | [`dumpTree`](#dumptree) | ARIA-style snapshot of the whole widget tree. |
| | [`grab <target> [path]`](#grab) | PNG of one widget (GPU-correct for the panadapter). |
| | [`grab pan <index> [path]`](#grab) | Raw spectrum surface of a specific pan. |
| | [`grab pan-visible <index> [path]`](#grab) | Pan applet incl. VFO/flag overlays (alias `pan-composite`). |
| | [`floors`](#floors) | Per-pan measured noise + display floor (dBm). |
| | [`whoami`](#whoami) | This bridge instance: pid, socket, label, station, `txAllowed`, `readOnly`. |
| | [`health`](#health) | Backend health snapshot — what the **radio** reports, not what was asked for. |
| **Drive** | [`invoke <target> <action> [v]`](#invoke) | Click/toggle/set/selectRow/submit/trigger a control (TX-guarded). |
| | [`close <target>`](#close) | Close the target's top-level window. |
| | [`drag <target> "<dx> <dy>"`](#drag-alias-mouse) | Synthesize press→move→release (alias `mouse`). |
| | [`dragAt <target> "<x> <y> <dx> <dy> [modifiers]"`](#dragat) | Drag from a target-local point with optional keyboard modifiers. |
| | [`gesture <phase>`](#gesture) | Hold press/move/release across requests for delayed-event tests. |
| | [`showMenu <target>`](#showmenu-alias-openmenu) | Pop a button's drop-down menu (alias `openMenu`). |
| | [`contextMenu <target> [x y]`](#contextmenu) | Trigger a custom right-click menu. |
| | [`rightClick <target> [x y]`](#rightclick) | Trigger a mousePressEvent-based right-click menu. |
| | [`hitTest <target> [x y]`](#hittest) | Read Qt's widget owner for a target-local point. |
| | [`clickAt [<target>] <x> <y>`](#clickat) | Click at a global (or target-local) point — fallback when name matching is ambiguous (TX-guarded). |
| | [`doubleClick <target> [x y]`](#doubleclick) | Double-click a widget (its centre by default) — the only way to raise `mouseDoubleClickEvent`. |
| | [`doubleClickAt [<target>] <x> <y>`](#doubleclickat) | Double-click at a global (or target-local) point (TX-guarded, same guards as `clickAt`). |
| | [`menu list \| open <name>`](#menu) | Enumerate / pop a menu-bar menu. |
| | [`resize <w> <h> [target]`](#resize) | Resize a window (drives panadapter `x_pixels`). |
| | [`window <state> [target]`](#window) | maximize / restore / minimize / fullscreen. |
| | [`titlebar <action> [id]`](#titlebar) | Drive the unified title bar: selectRadio / showRadioMenu / showDiscovery / minimize / maximize / close. |
| | [`shortcut <id>`](#shortcut) | Fire a ShortcutManager/MIDI action by id (TX-guarded). |
| | [`midi cc <0-127>`](#midi) | Inject a learned VFO Tune Knob CC event (RX-only). |
| | [`scrollTo <target>`](#scrollto-alias-ensurevisible) | Scroll a widget into its scroll-area viewport. |
| **State (`get`)** | [`get audio`](#get) | Audio-engine stream/buffer snapshot. |
| | [`get dsp`](#get-dsp) | Client-side AetherDSP NR state (NR2…BNR), plus the backend's own DSP read-back. |
| | [`get radio \| transmit \| eq \| meters`](#get) | Radio / TX-chain / EQ / meters snapshots. |
| | [`get gps`](#get) | GPS fix, location, satellite-count, time, course, and reference snapshot. |
| | [`get slice[s] \| pan[s]`](#get) | Slice & panadapter model snapshots. |
| | [`get flags`](#get) | VFO flag attachment state for slice-to-pan assertions, and the split pair and marker state each pan presents for its slices. |
| | [`get cwx`](#get-cwx) | CWX keyer state + queue-drain watch (#3949). |
| | [`get panstats`](#get-panstats) | Per-panadapter render-cost counters (profiling). |
| | [`get renderstats`](#get-renderstats) | Combined 2D/3D pan, waterfall, DSS, scheduler, and WAVE profiling snapshot. |
| | [`get eqstats`](#get-eqstats) | Client EQ analyzer paint/cache counters. |
| | [`get tracedebug`](#get-tracedebug) | Per-panadapter Flex/Kiwi FFT and 3D trace diagnostics. |
| | [`get clients`](#get-clients) | Radio client roster, GUI IDs + foreign-pan-write forensics (#3977/#4166). |
| | [`get sync`](#get-sync) | Receive-Sync (Auto Assist) state. |
| | [`get clock`](#get-clock) | AetherClock time-signal decode state (lock, station, decoded UTC, offset, quality). |
| | [`get wavestats`](#get-wavestats) | WAVE/strip scope paint-cost counters. |
| | [`get hostnb`](#get-hostnb) | Host-side noise blanker, read from the backend (HL2 and ANAN). |
| | `get waveforms` | Installed waveform list, WFP state, local D-STAR service/configuration, delivery health/metrics, and recent waveform status reports. |
| | [`get dax`](#get-dax) | DAX RX channel-ownership table (holders/streams, #3305). |
| | [`get daxtx`](#get-daxtx) | This client's radio-confirmed DAX TX ownership, audio readiness, pending request, and guard reasons. |
| | [`get txtimer`](#get-txtimer) | Status-bar transmit-timer state (visible/running/holding/fading/elapsed). |
| | [`get serial`](#get-serial) | Serial PTT/CW port — observed open state and the last open failure (#6972). |
| | [`get titlebar`](#get-titlebar) | Unified 52 px title bar — brand, radio tabs, audio cluster, window chrome. |
| **Connection** | [`connect …`](#connect--disconnect) | list / show / hide / local / ip / wait. |
| | [`disconnect`](#connect--disconnect) | Normal user disconnect. |
| **Tuning & slices** | [`tune <mhz>`](#tune) | Set the active slice frequency (VFO; not keying). |
| | [`targettune <mhz>`](#targettune) | Absolute tune through the commanded-target and band-stack path. |
| | [`memory`](#memory) | Use `list`, `get`, `create`, `update` or `delete` for saved channels. Only `activate <index> [panId]` recalls one. |
| | [`slice <action>`](#slice) | Per-slice actions — mode, filter, AGC, DSP, FM tone/offset, antennas, links, fixtures. The authoritative set is the [`slice` action table](#slice); it is pinned to the code by `tools/gen_bridge_docs.py --check`. |
| **GPS fixtures** | [`gps fixture <6000\|8000>`](#gps) | Disconnected-only GPS status fixture using each production wire format. |
| **Display / pans** | [`pan <action>`](#pan) | create / center / close a panadapter. |
| | [`panmessage <action>`](#panmessage) | Add, remove, clear, or list panadapter overlay messages for UI testing. |
| | [`dss <action>`](#dss) | Inject/read 3D stacked-trace + waterfall scrollback state. |
| | [`streams [radio\|resync\|reset]`](#streams) | Radio-side display-stream leak detector. |
| | [`txwaterfall on\|off`](#txwaterfall) | Toggle "show TX in waterfall". |
| **DAX / TCI** | [`daxTx take\|release\|status`](#daxtx) | Request this client's DAX TX stream selection or yield; never keys TX. |
| | [`tci start\|status\|stop\|send\|trace\|monitor\|routes`](#tci) | TCI client simulator (multi-client via `@id` / `rx=N`) plus ordered protocol and route diagnostics. |
| **Observability** | [`log <action>`](#log) | Runtime log-category control + ring-buffer tail/subscribe. |
| | [`mark <text>`](#mark) | Drop a sequenced timeline marker. |
| | [`audioCapture <action>`](#audiocapture) | Bounded PCM capture for sync diagnostics. |
| | [`record <action>`](#record) | Drive the client QSO WAV recorder. |
| **Identity** | [`station <name>`](#station) | Set this client's MultiFlex station name. |
| **QRZ lookup** | [`qrz <action>`](#qrz) | Callsign-lookup status / cache probe / lookup / CW-spot simulation. |
| **Transmit ⚠️** | [`key ptt on\|off` / `key mox`](#key) | Key/unkey via PTT / MOX. |
| | [`cwx send <text> \| speed <wpm> \| stop`](#cwx) | Drive the CWX CW keyer. |
| | [`txtest twotone\|off`](#txtest) | Two-tone test signal. |
| | [`atu bypass\|start`](#atu) | ATU bypass (no TX) / tune cycle (keys TX). |
| | [`testtone on [hz] [db] \| off`](#testtone) | Client TX test tone into the mic path. |
| | [`transmit rfpower\|tunepower <0..100>`](#transmit) | Set RF / tune drive (clamped by `AETHER_AUTOMATION_TX_MAX_POWER`). |

> **Two request forms, always interchangeable.** Bare line (`get slice active mode`)
> or JSON (`{"cmd":"get","model":"slice","selector":"active","property":"mode"}`).
> The JSON field names per verb are noted in each section; positional order is
> shown in the bare-line examples.
>
> Server-side, every verb is one entry in a single registry table
> (`AutomationServer::verbRegistry()`, #4174) that owns its name, aliases,
> bare-line parsing, and dispatch; the startup banner, the unknown-command
> error, and [`verbs`](#verbs) are all derived from it. When this table and
> the running app disagree, trust `verbs` — it cannot go stale. The bridge
> startup log lists the top-level verbs and the canonical models accepted by
> `get`.

### `ping`
Connectivity / handshake, and which build is answering.

```json
→ {"cmd":"ping"}
← {"ok":true,"app":"AetherSDR","version":"26.9.3",
   "build":{"describe":"v26.9.3-68-g7e841682","sha":"7e841682",
            "baseline":"v26.9.3","commitsSinceTag":68,"dirty":false},
   "authRequired":false,"readOnly":false}
```

`version` is the release string, and a branch with unmerged changes reports the
same one as `main`. `build` tells them apart (#5804). It is `git describe --tags
--always --dirty`, captured when the binary is **built**, not when CMake was
configured, so it cannot name an older commit after an incremental rebuild.
`dirty` is `git describe`'s own notion: tracked files differed from `HEAD` at
build time. Outside a git checkout (a source tarball) the strings are
`"unknown"` and `commitsSinceTag` is `-1`; when no tag is reachable (a shallow
clone), `describe` and `sha` carry the bare hash, `baseline` is `"unknown"` and
`commitsSinceTag` is likewise `-1`.

### `verbs`
Machine-readable catalog of every verb the running build understands —
canonical name, aliases, and a one-line help string, straight from the server's
verb registry (#4174). Use it instead of hand-maintained verb lists in drivers;
`tools/automation_probe.py` passes any verb not in its own mapping table
through as a bare line, so new simple verbs work in the probe with no probe
changes.

```json
→ {"cmd":"verbs"}
← {"ok":true,"count":45,"verbs":[
    {"name":"ping","help":"liveness check → app + version"},
    {"name":"drag","aliases":["mouse"],"help":"drag <target> <dx> <dy> — synthesize press→move→release"},
    …]}
```

### `dumpTree`
ARIA-style semantic snapshot of **every** top-level `QWidget` hierarchy. This is
your "DOM snapshot" for controls.

```json
→ {"cmd":"dumpTree"}
← {"ok":true,"roots":[ <node>, <node>, … ]}
```

A widget that is itself a window — a floated pan, a dialog, a popup menu —
appears exactly once, as a **root**, never nested under its `QObject` parent
even when it has one. Walk `roots` to find them; do not expect to reach a
floated pan (or a parented context menu) by descending from `MainWindow`.

For a read-only audit of accessible names, run `python3 tools/audit_a11y_tree.py`
or `python3 tools/automation_validate.py --a11y`. Open the panel or dialog to
inspect before running the command. The audit checks visible focusable widgets
and buttons exposed by Qt accessibility, including controls created when a
device becomes available. Qt can derive a name from button text or an associated
label. The report lists missing names and identifies disabled controls. Pass
`--json FILE` to save the report for comparison.

The scripts request `{"cmd":"dumpTree","action":"accessibility"}`. That mode
adds `accessibilityAudit` to the reply and `accessibilityNamed` to each widget
that was checked. Both fields are Boolean. Use the JSON request or the
audit scripts. The positional `dumpTree` command returns the ordinary tree.
A name derived from button text counts as present, even for a symbol. Review
symbol-only names manually for clarity.

Each `<node>`:

```jsonc
{
  "class": "AetherSDR::SpectrumWidget",   // C++ class (full, namespaced)
  "objectName": "masterVolume",            // present only if set
  "accessibleName": "Master volume",       // present only if set
  "toolTip": "Clear the displayed SWR sweep trace.",  // present only if set
  "enabled": true,
  "visible": true,
  "cursor": "pointinghand",                // present only if the widget owns a cursor (WA_SetCursor); shape name — see below
  "geometry": { "x": 1, "y": 104, "w": 1448, "h": 751 },  // GLOBAL screen coords
  "windowState": "maximized",              // top-level windows only: normal|maximized|minimized|fullscreen
  "value": "42",                           // best-effort; see below
  "text": "NR2",                           // checkable buttons: the label (value would just be "checked")
  "checked": false,                        // checkable buttons: explicit boolean check-state
  "range": { "min": 0, "max": 100 },       // numeric controls only (slider/spinbox)
  "sliderDown": false,                     // sliders only: real QAbstractSlider press ownership
  "items": ["LSB","USB","AM","CW"],        // QComboBox only: full option list
  "currentIndex": 1,                       // QComboBox only: selected index
  "panIndex": 0,                           // SpectrumWidget only: pass to `grab pan`/`pan close`
  "noiseFloorDbm": -99.68,                 // SpectrumWidget only: measured floor (see `floors`)
  "displayFloorDbm": -99.17,               // SpectrumWidget only: display floor
  "gaugeLabel": "71.3°C",                  // HGauge only: centred bar label (live overlay text)
  "gaugeValue": 71.3,                      // HGauge only: current numeric value
  "gaugeFraction": 0.594,                  // HGauge only: the fill actually PAINTED (derived)
  "gaugeRange": { "min": 0, "max": 120, "redStart": 70, "yellowStart": 55 },  // HGauge only: scale + zones
  "gaugeTicks": "0,30,55,70,90,120",       // HGauge only: comma-joined tick labels
  "sliceId": 0,                            // present on widgets tagged with a slice
  "keying": true,                          // present only on TX-keying controls (invoke refuses these)
  "actions": [ <action>, … ],              // QMenu only: popup actions and state
  "children": [ <node>, … ]                // present only if non-empty
}
```

The `range` lets a driver validate against the real bounds (scale) and detect
**circular/wrapping** controls without guessing: if `setValue(max)` doesn't stick
but a mid value does, the control wraps (e.g. a 0–360° phase slider where step 72
≡ 0°) — classify it as wrapping, not broken.

**The `value` field** is the fast path for state assertions — it's filled in
for common controls so you can assert without a screenshot:

| Widget | `value` |
|---|---|
| `QAbstractSlider` (sliders, scrollbars, dials) | numeric position, e.g. `"42"` |
| `QAbstractButton` checkable (checkbox, toggle) | `"checked"` / `"unchecked"` |
| `QAbstractButton` non-checkable (push button) | its text |
| `QComboBox` | current text |
| `QLineEdit` | current text |
| `QSpinBox` / `QDoubleSpinBox` | numeric value |
| `QProgressBar` | numeric value |
| `QLabel` | its text |
| `QTextEdit` / `QPlainTextEdit` (transcripts, decode logs, consoles) | plain text, capped at 2048 characters with a trailing `…<truncated>` marker; the `dump_tree` node also carries `valueTruncated: true` when cut (the cap itself applies wherever `value` is reported, including `invoke`'s `newValue` echo, which carries only the in-band marker) — use [`text`](#text) for the full document |
| `QAction` inside a `QMenu` | label text, or `"checked"` / `"unchecked"` for checkable actions |
| containers / custom-painted surfaces | omitted |

`QMenu` nodes also expose their `QAction` entries as action objects under
`actions` and as synthetic `children`, so popup menus can be inspected while
another request is blocked inside `QMenu::exec()`. Action objects include the
display `text`, check state, enabled/visible state, global `geometry` when the
menu is visible, and metadata such as `toolTip`, `statusTip`, and `data` when
present.

**Extra observable fields** (all non-destructive — no control is stepped):

- `toolTip` — any widget's hint text, so distinctions that live only in the
  tooltip are assertable (e.g. two "Clear" buttons: *Clear all bookmarks* vs
  *Clear the displayed SWR sweep trace.*).
- `items` + `currentIndex` — a `QComboBox`'s full option list and active index,
  so you can verify the available choices without stepping (and applying) each
  selection.
- `panIndex` — a `SpectrumWidget`'s pan index in a multi-pan layout; pass it to
  `grab pan <index>` or `pan close <index>`.
- `windowState` — on top-level windows: `normal` / `maximized` / `minimized` /
  `fullscreen`, so a `window` action (or a manual maximize) is assertable.
- `text` + `checked` — on a **checkable** button, the label and an explicit
  boolean state. `value` alone reports only `"checked"`/`"unchecked"`, which hid
  *which* control it was (e.g. the six DSP method buttons NR2…BNR all read
  `"checked"`); `text` restores the identity.
- `noiseFloorDbm` / `displayFloorDbm` — a `SpectrumWidget`'s live measured floors
  (the same values [`floors`](#floors) returns), for numeric floor assertions.
- `gaugeLabel` / `gaugeValue` / `gaugeRange` / `gaugeTicks` — an `HGauge`'s
  centred bar label, current numeric value, scale (`min`/`max`/`redStart`/`yellowStart`),
  and tick labels. `HGauge` is a custom-painted widget with no `Q_OBJECT`, so it
  otherwise serializes as a bare `QWidget` carrying only its `accessibleName`;
  these fields make the horizontal bar gauges (PA temp / supply / fan on the
  Radio Hardware applet, and the TX SWR / forward-power / ALC / mic / compression
  meters) numerically assertable — e.g. proving the MtrApplet °C↔°F toggle
  switches the PA-temp scale from `0–120` (ticks `0,30,55,70,90,120`) to `32–248`
  (ticks `32,86,131,158,194,248`) and updates the live overlay text, without a
  screenshot. Published only under `AETHER_AUTOMATION` (zero cost otherwise).
- `gaugeFraction` — the `[0,1]` fill an `HGauge` **actually paints**, after
  ballistics. Every field above it is an *input*; this is the *derived* state,
  and the two can disagree. That is not hypothetical: until #4636, `setRange()`
  moved the axis without re-mapping the fill, so a gauge on a steady reading
  painted the old fraction against the new scale indefinitely — an ACOM
  reflected-power bar showed **206 W for 120 W** while `gaugeValue`, `gaugeMin`
  and `gaugeMax` all read correct, so a `dumpTree` assertion passed with the
  defect fully present. Prefer `gaugeFraction` whenever you are asserting what
  the operator can *see*; use `gaugeValue` for what the widget was *told*.
  Two caveats: it tracks the animation, so read it once the bar has settled
  (`setValueImmediate` and `setRange` snap; `setValue` sweeps over
  ~30 ms attack / 180 ms release), and on a **reversed** gauge
  (`setReversed`, e.g. the compression bar) the painted width is
  `1 - gaugeFraction` because min means a full bar there.
- `cursor` — the widget's mouse-cursor **shape name**, reported only when the
  widget explicitly owns a cursor (`WA_SetCursor`); inheriting widgets omit it.
  Lets a driver assert **hover affordance** — a clickable control carries
  `pointinghand`, a text field `ibeam` — without observing the live OS cursor,
  which no `grab`/screenshot captures. Shape names: `arrow`, `pointinghand`,
  `ibeam`, `splith`, `splitv`, `sizehor`, `sizever`, `openhand`, `forbidden`,
  `wait`, `busy`, `cross`, `blank`, … (`other` for anything unmapped). Used to
  prove every interactive slice-flag field now signals clickability (#4036).

### `grab`
PNG capture of a single widget.

```json
→ {"cmd":"grab","target":"SpectrumWidget","path":"/tmp/pan.png"}
← {"ok":true,"target":"SpectrumWidget","class":"SpectrumWidget",
   "path":"/tmp/pan.png","width":2896,"height":1502,"bytes":2248854}
```

- A raw `grab` without `path` writes to `${TMPDIR}/aether-grab-<target>.png`.
  CLI batches and MCP `grab_widget` supply a unique temporary path by default.
  Relative MCP paths start in the MCP server's working directory.
- The panadapter is a GPU (`QRhiWidget`) surface; the bridge does the correct
  framebuffer readback for it, so the capture is the *real* rendered spectrum,
  not a blank.
- **The panadapter message overlay is *not* in this framebuffer.** Connection
  status cards (e.g. the KiwiSDR "Not connected" card), interlock
  "Transmit disabled" warnings, and anything posted via [`panmessage`](#panmessage)
  are a sibling widget stacked over the surface — they are captured only by
  `grab pan-visible <index>`, never by `grab SpectrumWidget` / `grab pan <index>`.
  A flow that verifies disconnect/interlock state from a framebuffer grab will
  silently pass on a broken connection; use `grab pan-visible` (or read
  `panmessage list`) for that state.

**`grab pan <index> [path]`** captures a *specific* pan's raw spectrum surface
in a multi-pan layout, keyed on the `panIndex` from `dumpTree`. Plain
`grab SpectrumWidget` always resolves the first one, so it can't reach pan 1+.
This is the GPU framebuffer only; child overlays such as VFO flags are not part
of this image.

```json
→ {"cmd":"grab","target":"pan","selector":"1","path":"/tmp/pan1.png"}
← {"ok":true,"target":"pan1","class":"SpectrumWidget","panIndex":1,
   "path":"/tmp/pan1.png","width":2280,"height":686}
```

**`grab pan-visible <index> [path]`** captures the operator-visible pan applet,
including the indexed pan's spectrum surface and child overlays such as VFO
flags. Use this for screenshots of what the user sees. `pan-composite` is an
alias.

```json
→ {"cmd":"grab","target":"pan-visible","selector":"1","path":"/tmp/pan1-visible.png"}
← {"ok":true,"target":"pan-visible1","class":"PanadapterApplet","panIndex":1,
   "surfaceClass":"SpectrumWidget","path":"/tmp/pan1-visible.png",
   "width":2280,"height":710}
```

An unknown index returns `{"ok":false,"error":"no pan with index N","available":[0]}`.

### `invoke`
Drive a control deterministically — no pixel-hunting. Resolves `target` exactly
like `grab`.

```json
→ {"cmd":"invoke","target":"Master volume","action":"setValue","value":"35"}
← {"ok":true,"target":"Master volume","class":"QSlider","action":"setValue","newValue":"35"}
```

Sliders and integer fields take a whole number, decimal fields and the DSP pages'
knobs and gain handles any number in the control's own unit.

`newValue` echoes the control's state *after* the action (same field `dumpTree`
reports) — a free round-trip confirmation.

**Disabled controls are refused.** Qt's `setValue()`/`setChecked()` still mutate
a *disabled* widget, so without a guard the bridge would report a happy
`newValue` while the radio never sees the change (the control is greyed out for
a reason — wrong mode, not connected, …). `invoke` on a disabled widget returns
`{"ok":false,"disabled":true,"error":"refused: '…' is disabled …"}` instead, so
the no-op is an explicit, assertable signal.

| `action` | applies to | `value` |
|---|---|---|
| `click` | any `QAbstractButton` | — |
| `toggle` | any `QAbstractButton` (checkable → toggle, else click) | — |
| `setChecked` | checkable button | `true`/`false`/`on`/`off`/`1`/`0` |
| `setValue` | slider / scrollbar / spinbox; also a knob, fader or gain handle of our own that takes keyboard focus and has an accessible value | integer (a number for a double-spin and our own controls) |
| `wheel` | any visible widget | one wheel notch: `-1` or `1` |
| `setText` | `QLineEdit` | the text (side-effect-free — does **not** submit) |
| `editText` | opted-in editable `QLineEdit` (currently **Radio nickname** and AetherMap's **Forecast destination**) | text, including empty; a changed value marks the field modified without committing |
| `commit` | the same opted-in field | no value; emits `editingFinished` on a later event-loop turn, preserving the modified flag |
| `submit` | `QLineEdit` | optional text, then fires `returnPressed` (retune / login / send) |
| `setCurrentText` | `QComboBox` (item text) / `QTabBar` (tab label, case-insensitive — reaches deferred setup-dialog tabs) | text |
| `setCurrentIndex` | `QComboBox` / `QTabBar` | integer index |
| `selectRow` | `QAbstractItemView` (`QTableWidget`/`QTreeWidget`/`QListWidget`) | integer row index |
| `showPopup` / `hidePopup` | `QComboBox` — holds the drop-down open under bridge control (deferred to a clean main-loop turn, like `showMenu`); the open container is named `aetherComboPopup` so a follow-up `grab_widget aetherComboPopup` / `dump_tree` lands on it instead of a hidden sibling. The name is valid **only while the popup is open** — it is cleared on `hidePopup` and when the list closes on its own (item pick, Esc, click-away) — so grab before hiding; a stale name is never left behind | — |
| `trigger` / `click` / `toggle` | visible `QMenu` `QAction` | — |
| `setChecked` | checkable visible `QMenu` `QAction` | `true`/`false`/`on`/`off`/`1`/`0` |

Combo selection refuses disabled items. `setCurrentIndex` also rejects invalid or out-of-range combo indices (`-1` still clears the selection); `setCurrentText` rejects missing items on non-editable combos. Editable combos still accept free text. These boundary checks report unreachable requests instead of claiming success and keep automation from bypassing capability-disabled choices.

**`submit` vs `setText`.** `setText` only sets the field — deliberately
side-effect-free, because several bridge-reachable fields wire irreversible
actions to `returnPressed` (SmartLink login, manual-connect host, DX-cluster
send). `submit` is the explicit opt-in that sets (optional) then fires
`returnPressed` — use it to commit a frequency entry, a login, or a cluster
command.

**Nickname edits.** Use `invoke radioNicknameEdit editText <text>`, then
`invoke radioNicknameEdit commit`. In JSON, `"value":""` clears the field.
The production dialog handler sends the request and waits for the radio's
reply; read `get radio` and `dumpTree` afterward to verify the accepted value.
Repeating `commit` does not re-arm an unchanged field. These actions require
the field owner to set `aetherAutomationEditCommit=true`; they refuse other
fields and read-only edits. Deferred commits recheck visibility, enabled state,
the opt-in, and observe-only authorization before running.

**`selectRow`** selects a whole row in an item view (sets the current index
**and** a full-row selection), so a dialog's row-scoped buttons (Tune / Edit /
Remove / Disable) — which read the view's current row or selection — become
drivable; plain `invoke click` on those buttons is a no-op until a row is
selected. The reply echoes `selectedRow` and `selectedRowText` (first-column
text) as the round-trip confirmation. Row index is **order-sensitive**:
re-`dumpTree` (or re-read) after any sort, filter, or insert.

```json
→ {"cmd":"invoke","target":"Scheduled nets","action":"selectRow","value":"0"}
← {"ok":true,"target":"Scheduled nets","class":"QTableWidget","action":"selectRow",
   "selectedRow":0,"selectedRowText":"✓"}
```

**`showPopup` → grab → `hidePopup`** is the intended sequence for reading an
open drop-down (#5080). `showPopup` defers to a clean main-loop turn (reply is
`ok` + `deferred`), then names the open container `aetherComboPopup`; grab or
dump it under that name, then close. The name is held by exactly one open
popup at a time and only while it is open; an empty combo is refused up front
(`showPopup` would be a no-op and nothing would ever open).

```json
→ {"cmd":"invoke","target":"computeDeviceCombo","action":"showPopup"}
← {"ok":true,"target":"computeDeviceCombo","class":"QComboBox","action":"showPopup","deferred":true}
→ {"cmd":"grab","target":"aetherComboPopup"}
← {"ok":true,"class":"QComboBoxPrivateContainer","path":"…/grab.png", …}
→ {"cmd":"invoke","target":"computeDeviceCombo","action":"hidePopup"}
← {"ok":true,"target":"computeDeviceCombo","class":"QComboBox","action":"hidePopup","deferred":true}
```

<a name="tx-safety"></a>
> **🚨 TX safety.** `invoke` **refuses any control that keys the transmitter**,
> returning `{"ok":false,"error":"blocked: …"}` and never calling the widget. A
> test bridge must never key a live transmitter by accident.
>
> The guard is **marker-driven, not name-driven**. Genuinely-keying controls
> (MOX/PTT, TUNE, ATU, CWX CW send, AX.25 packet/APRS send) are tagged at their
> creation site with `markTxKeying()` — the `aetherTxKeying` dynamic property —
> and the guard refuses anything carrying it. This is authoritative: a control
> is blocked because it was *declared* keying, not because its label matched a
> word, so it catches keying buttons like **"Send"** that no keyword would. A
> marked control shows `"keying": true` in `dumpTree`, so you can see what's
> off-limits before you try. A button-scoped name heuristic
> (`mox/ptt/transmit/cwx`) remains as a logged belt-and-suspenders
> fallback for any keying control that predates the marker. The fallback is
> **whole-token anchored**: the name is split on camelCase humps and separators,
> and a deny-word must equal a complete token — so `aprsSvcWXBOT` (svc + wxbot)
> no longer false-matches `cwx`, while `moxButton` still matches `mox`. The list
> was deliberately narrowed from the old `…/tune/atu/vox/…` set: `tune`/`atu`/`vox`
> false-blocked **RX-only** buttons like **"Tune Now"** (net/spot retune) and VOX
> toggles, and the genuine keying TUNE/ATU buttons all carry `markTxKeying()`
> anyway, so the marker still covers them (#3918). The **drive setpoints**
> `RF power`, `Tune power` and the TX Band Settings per-band RF/Tune power
> edits carry a second marker, `markTxSetpoint()`
> (`aetherTxSetpoint`, `"txSetpoint": true` in `dumpTree`). They never key, so
> TX permission does not gate them (#5851): `invoke`, the pointer verbs and
> `transmit rfpower|tunepower` set them without it. What bounds drive is the
> power ceiling, `AETHER_AUTOMATION_TX_MAX_POWER`, below. The same holds for
> the `rf_power_up` / `rf_power_down` shortcuts, the slider keyboard-lease keys
> and `tci send` of `drive:` / `tune_drive:`: none needs TX permission. Other
> setpoints like `VOX level` or `Microphone gain` are not blocked either.
>
> **VOX:** `invoke "VOX voice-operated transmit" setChecked false` disarms
> without TX permission; `0`, `off`, `no`, and `unchecked` are also accepted.
> Arming through `invoke` remains refused. The `vox_toggle` shortcut requires
> TX permission in either direction; use the explicit disarm command to switch
> VOX off without that permission.
>
> To deliberately drive a keying control (e.g. hardware-in-the-loop on a dummy
> load), set `AETHER_AUTOMATION_ALLOW_TX=1` in the app's environment at launch.
> Adding a new keying control? Call `markTxKeying(theButton)` — see
> `src/core/TxKeyingMarker.h`.
>
> `AETHER_AUTOMATION_TX_MAX_POWER=N` is a **0–100 control-percentage ceiling**
> for RF Power and Tune Power. It is not a physical-watt limit: radios map the
> setpoint differently, two-tone can use Tune Power rather than RF Power, and an
> ATU cycle can have its own drive policy. Hardware-in-the-loop tests need a
> separate authorized watt ceiling and a fresh calibrated forward-power
> watchdog. See [`docs/automation/TX_TEST_PROMPT.md`](automation/TX_TEST_PROMPT.md).
>
> The ceiling holds whenever it is armed, **with TX permission too**, on every
> `markTxSetpoint()` control (the RF/Tune power sliders and the TX Band Settings
> per-band RF/Tune power edits), keyed on the marker rather than the name
> (#5851). Where the bridge knows the target value it clamps (`invoke` `setValue`,
> `setText`, `editText`, `submit`; `transmit rfpower|tunepower`); `tci send` sends
> its payload as written, so a `drive:`/`tune_drive:` SET above the ceiling is
> refused instead. Where it does not know the value it refuses while armed:
> pointer input on a setpoint, `invoke … wheel`, the `rf_power_up` /
> `rf_power_down` shortcuts through `shortcut` and `keyevent`, and a `keyevent`
> lease key (arrows, Page, Home/End) on a focused power slider. These are
> refused in both directions: `rf_power_down`, Down/Left, PageDown and Home
> cannot raise drive, but the bridge does not tell steps apart, so a session
> turns power down under an armed ceiling with `invoke setValue` or `transmit
> rfpower|tunepower`. Clicking a per-band edit, which only focuses it, is
> refused while armed for the same reason.

### `get`
Read live model state — assert on truth without a screenshot. Requires a radio
model (present once the app is running; fields are empty until a radio
connects).

```json
→ {"cmd":"get","model":"radio"}
← {"ok":true,"model":"radio","radio":{"connected":true,"connectState":"connected",
   "model":"FLEX-8400M","transmitting":false,"txPower":null,"sliceCount":1,
   "panCount":1, …}}

→ {"cmd":"get","model":"slice","selector":"active","property":"frequency"}
← {"ok":true,"model":"slice","property":"frequency","value":3.6}
```

| `model` | `selector` | returns |
|---|---|---|
| `audio` | — | audio-engine snapshot (RX/TX stream state, mute, buffer counters, Opus TX pacing counters, KiwiSDR TX mute gate, Receive Presentation output-signal counters) |
| `dsp` | — | client-side AetherDSP noise-reduction state, **plus a `backend` object** carrying the backend-owned DSP read-back (`family` and a `chains` list, each entry naming its `chain` and its `level`) when the active backend reports one — see [`get dsp`](#get-dsp) |
| `radio` | — | radio snapshot (name, model, version, connected, **connectState**, fullDuplex, transmitting, txPower, paTemp, slice/pan counts) — see [`connectState`](#connectstate). `txPower` is measured forward power in watts, the same value as `get meters`.`fwdPower` while live. Both `txPower` and `paTemp` are **null** without a live sample. The operator's requested drive is `get transmit`.`rfPower`. |
| `gps` | — | GPS status, normalized `fixState` (`3D`, `2D`, `TIME_ONLY`, `NO_FIX`, `Unknown`), backend-normalized `positionValid`, `timeValid` and `source`, tracked/visible counts, grid, radio-format coordinates, altitude, speed, course, UTC time and date, frequency error, the Flex-hosted `ntpServerAddress`, the radio-owned NTP client state (`ntpClientEnabled`, `ntpClientServer`, `gpsTimeCorrection`, `ntpSyncStatus` — IC-705), and oscillator-reference state. This authenticated diagnostic response contains precise location data; the compact status bar and tooltip do not. |
| `transmit` | — | TX-chain snapshot: RF/tune power, mic/processor/monitor, VOX/AM/DEXP, TX filter, CW (speed/pitch/break-in/delay/sidetone/iambic mode/paddle swap/CWL/monitor gain+pan), ATU, APD, Quindar phase and QUIN indicator. Validate that a TX/Phone/CW applet control reached the radio model. |
| `cwx` | — | CWX keyer + queue-drain watch — see [`get cwx`](#get-cwx) |
| `equalizer` (or `eq`) | — | 8-band RX+TX graphic EQ: `rxEnabled`/`txEnabled` and `rx`/`tx` band maps keyed by label (`63`…`8k`). Validate EQ-applet slider changes. |
| `meters` | — | `{all:[…]}` — every radio meter with `name`, `value`, `unit`, `low`/`high`, `description`, and **`age_ms`** (staleness): a meter that updates has small `age_ms` and a tracking `value`. The reply also carries a few scalars beside `all`. **`sLevel`** (S-meter, dBm) is **null** in three distinct cases and a client cannot tell them apart from the value: no receiver declares a LEVEL meter; **two or more do**, in which case the scalar has no single answer and `all` is where you name the receiver you mean; or the newest sample is older than the vitals window, which is **1500 ms** and is NOT the 2000 ms window `txMetersFresh` two keys away reports on. If you need a specific receiver's S-meter, read `all` — the scalar is a convenience for the single-receiver case and declines rather than guessing. |
| `slices` | — | array of all slice snapshots |
| `slice` | `active` (default) / `tx` / `<sliceId>` | one slice (sliceId, letter, frequency, mode, filterLow/High, **filterPresetId/filterPreset** for a radio-owned FIL slot, rxAntenna, nb/nr/anf + levels, **squelch/squelchLevel, agcMode/agcThreshold, apf/apfLevel**, **adaptiveFilterEnabled/adaptiveMinLowCut/adaptiveMaxHighCut/adaptiveMinSnr/adaptiveResponse/adaptiveSplatter/adaptiveActive** (SSB adaptive RX filter — `adaptiveActive` is the live AUTO-fit state), **linkedTo** (Slice Link peer id, `-1` when unlinked), active, **inCapture** (full guarded passband is receiving; false means parked at its saved RF), txSlice, …) |
| `hostnb` | — (optional property) | HOST-SIDE noise blanker, read from the DSP: `{receivers:[{ddc,panId,on,level,threshold,requestedOn,requestedLevel,hasChain}]}`. **Distinct from `get slice nb`** — that reports the slice model, which is set the instant the button is clicked and stays true even if the intent never reached the DSP. `on`/`level` here are what the WDSP stage actually has; `requestedOn`/`requestedLevel` are what the backend was asked for, reported alongside so the two can be COMPARED. Errors on a radio that does not declare `hasHostNoiseBlanker` rather than returning an empty success. |
| `clock` | — | AetherClock snapshot: `state`/`stateName` (NoSignal/Acquiring/Locked), `station`/`stationName` (WWV/WWVH/WWVB), `decodedUtc` (ISO-8601, empty until a decode), `offsetMs` (decoded − host at the second edge; positive = host behind broadcast), `lockQuality` (0–100), `sliceId` (bound slice, −1 when stopped), `gpsTimeAvailable`. Validate applet Start/Tune/station-switch actions and lock progress without pixels. |
| `pans` | — | array of all panadapter snapshots |
| `pan` | `active` (default) / `<panId>` e.g. `0x40000000` | one pan (centerMhz, bandwidthMhz, min/maxDbm, rxAntenna, rfGain, fps, `transmitInhibited`, `transmitInhibitReason`) |
| `flags` (or `vfoFlags`) | `all` (default) / `<sliceId>` | VFO flag snapshot: each flag’s slice id, expected radio pan id, attached UI pan id/index, geometry, visibility, and `attachedToExpectedPan`. State the attached spectrum presents for the slice: `splitPartnerId` (`-1` when it presents no partner, including when it has no overlay for the slice), and, when it has an overlay, `markerWidth` (0 = off, 1 or 3 px), `filterEdgesHidden`, `adaptiveEnabled` and `adaptiveActive`. A detached flag omits all five. Also reports `missingSlices`. |
| `panstats` | `<panIndex>` / `<objectName>` (default: all) | per-panadapter render-cost counters — see [`get panstats`](#get-panstats) |
| `eqstats` | Client EQ canvas objectName (default: all) | analyzer paint/cache counters — see [`get eqstats`](#get-eqstats) |
| `tracedebug` | `<panIndex>` / `<objectName>` (default: all; property `bins` needs one) | per-panadapter Flex/Kiwi FFT and 3D trace diagnostics — see [`get tracedebug`](#get-tracedebug) |
| `display` | `<panIndex>` / `<objectName>` (default: all) | per-panadapter **Display panel** settings — see [`get display`](#get-display) |
| `wavestats` | `—` / scope objectName | waveform-scope paint/append counters — see [`get wavestats`](#get-wavestats) |
| `clients` | — | connected-client roster, per-pan ownership, foreign dBm-write counters and evictions — see [`get clients`](#get-clients) |
| `dax` | — | DAX RX channel-ownership table — see [`get dax`](#get-dax) |
| `daxtx` | — (optional property) | This client's DAX TX stream identity, observed ownership, media readiness, pending operation, and live refusal reasons — see [`get daxtx`](#get-daxtx) |
| `waveforms` | — | installed legacy/Docker waveforms (each container with `environmentKeys`: its environment variable names, never their values), WFP state, local Digital Voice service/mode configuration and delivery metrics, raw radio `mode_list` values, duplicate counts, last maintenance response, and recent `waveform status` reports |
| `ntp` | — (optional property) | the radio's own NTP time sources (SmartSDR 4.3.16 or later): `available` (the radio has them), `maxSources`, `listState` (`notRequested`, `waiting`, `ready` or `failed`), and `sources`, each with `id`, `address`, `directive` (server/pool/peer), `description`, `enabled`, `selected`, `inUse` (selected, or chrony state `selected`), `prefer`, `state` (raw chrony state), `stratum` and `reach` (−1 while unknown), and `updating` (an edit's remove-and-create is in flight; `enabled` is the radio's live value). The property is one of `available`, `maxSources`, `listState` or `sources` (`get ntp listState`); anything else, or more than one, is an error and sends nothing. The list is not loaded on connect: the first `get ntp` asks the radio for it (`sub ntp_sources all`) and returns at once, so repeat it until `listState` is `ready` or `failed`. A failed request is not repeated by `get ntp`; opening Radio Setup ▸ Time again retries it. In Observe only mode `get ntp` never asks the radio and reports only what is already loaded, so `listState` stays `notRequested` until the Time page loads the list. **A radio with no internet access can take about 40 s to answer the first request after a restart, and answers no other command until then.** Nothing is sent while connecting or transmitting (`listState` stays `notRequested`), and every transmit start is refused while `listState` is `waiting`. Changes nothing on the radio; edits go through Radio Setup ▸ Time. |

Read-only Flex metadata is available as `get radio` → `iaruRegion` (1–3 or
`null`) and `get slice` / `get slices` → `chainMode` (bounded radio-reported
text or `null`). Missing, unsupported and invalid observations are unknown.
`chainMode` is separate from `mode`: a waveform can report `mode=FDVU` with
`chainMode=DIGU`. Neither observation sends commands or changes the client band
plan, RF limits or transmit permission. Partial slice reports preserve the
chain; full `info` replies replace the region observation. Both observations
reset across sessions and radio/slice replacement. The troubleshooting JSON
uses `radio.iaru_region` and `slices[].chain_mode` for the same observations.

Add a trailing **property** name to any single-object form to get just that
field: `get slice active mode` → `{"value":"LSB"}`.

`get transmit` reports `quindarPhase` as `idle`, `engaging`, `live`, or
`disengaging` when the transmit model has a Quindar generator. `quindarActive`
tracks the QUIN indicator, whose timer can finish independently of the audio
samples. The generator advances as the voice processor consumes frames. If
capture stalls, the phase can hold until processing resumes or the coordinator
clears it. Bypassed audio skips both tones. Local auditions leave the generator
and indicator alone. Use `transmitting` to read the radio's keying state.

For `get audio`, `receivePresentationOutputSignalEmitCount` counts output
chunks dispatched to Receive Presentation Sync analysis, while
`receivePresentationOutputSignalSuppressedCount` counts non-empty output chunks
that were captured for automation but skipped because no KiwiSDR audio source
was active.

`opusTxPacing` reports the active writer’s `queueDepth`. The peak
`maxQueueDepth` and totals for `packetsSent`, `catchUpPackets` and
`droppedPackets` span the audio engine’s lifetime, including retired writers.
A late audio-thread timer increments `catchUpPackets` when the pacer repays
missed 10 ms deadlines. In a healthy TX-mic run, `droppedPackets` stays at
its starting value.

The TX input endpoint also exposes in-memory capture-health evidence for TCI
handoffs: `buffer_bytes_available`, `buffer_capacity_bytes`,
`source_was_active`, `saturation_observed`, `tci_suppressed_callbacks`,
`full_buffer_during_tci_observations`, `idle_during_tci_transitions`,
`post_tci_local_tx_while_saturated`, `capture_backlog_discards`,
`capture_backlog_discarded_bytes`, and `last_mic_read_age_ms`.
Capture is drained during TCI suppression on every platform — bounded blocks on
Linux/Windows pull mode, a push-buffer clear on macOS — so a growing
`buffer_bytes_available` value or a new saturation event now indicates that the
backend has stopped making forward progress. A non-zero
`capture_backlog_discards` means pull-mode capture had to skip stale audio to
return to realtime; during a healthy soak it stays at zero.
`saturation_observed` is set when the capture buffer reaches its reported
capacity during TCI suppression. An Active-to-Idle transition with suppressed
callbacks and unread bytes remains a fallback for backends that do not expose a
useful capacity. The same evidence is written to the Audio Summary support log
only when Help → Support's **TCI / CAT / rigctld** logging toggle is enabled;
TX capture-health summaries are off by default.

### `meterwindow`

`meterwindow start [duration_ms]` observes the connected radio's meters for a
bounded window (default 5000 ms, allowed 1–60000 ms). `meterwindow status` reads
progress; `meterwindow stop` closes it early and returns the final report.
Starting a second active window is refused. This verb never changes radio
controls or keys TX. Begin it at the point whose freshness you want to measure;
TX permission and unkey checks remain separate.

The report includes `active`, `startedAtMs`, `durationMs`, `observedMs`, and one
`meters` entry per observed meter, with its index, source, name, and native unit:

- `maxAgeMs`: greatest sample age observed during the window, including the age
  just before each replacement sample. A fresh reply cannot hide the preceding
  polling gap. A cached sample's starting age is included; an unfed meter has null.
- `receivedInWindow` and `firstSampleDelayMs`: distinguish a new sample from a
  cached value or a meter that never answered.
- `peakInWindow`: maximum converted value from samples timestamped within the
  window, with fractional precision. Pre-window values are excluded; no new
  sample means null. For meters declared in dBm this remains dBm, not watts.

Observations use MeterModel arrival timestamps, plus a 20 ms timer to measure
silence, and stop at the requested deadline even if a callback arrives late.
Equal-millisecond arrivals each contribute to the peak; cached observations
cannot discard a higher arrival with the same timestamp.
These measure delivery to the application, not the radio's internal sampling
clock. Disconnect stops the observation. Meter arrival hooks and the timer run
only while an explicit window is active.

`get meters` exposes `alc: {value, unit, ageMs}` in the native meter units.
Icom's ALC percentage is not a dBFS measurement. `swAlc` remains a legacy
normalized value for compatibility; use `alc` for physical readings. The
Phone/CW gauges use the native units, including percent on Icom, and retain
dBFS on Flex/HL2. IC-7300MK2, IC-7610, IC-7760 and IC-7850/7851 compression
uses each guide's 0/15/30 dB calibration points and a 30 dB face; other radio
compression faces retain their old range.

`get meters.fwdPower` and live `get radio.txPower` follow the model's display
value in watts, before any gauge animation. The model smooths steady 20 Hz
readings. At intervals of 80 ms or longer, it passes each sample through
directly, including Icom at 200 ms and Hermes-Lite 2 at 100 ms or longer.
An established fast stream smooths one long interval and switches to direct
readings on a second consecutive long interval. A shorter interval resumes
smoothing.

Use `get meters.fwdPowerInstant` for the latest unsmoothed sample when checking
a drive change. Check `fwdPowerAgeMs` before treating either value as current
RF. Fractional watts retain the radio's native meter resolution.

### `get cwx`
CWX keyer state, including the **queue-drain watch** that the #3949 fix relies
on. Firmware never emits `cwx queue=`, so the client detects a drained CWX buffer
by capturing the `radio_index` from the final `cwx send` reply and firing
`queueEmpty()` — which releases TX — once the live `cwx sent=` counter reaches the
batch end. `radio_index` is the batch's **first-char** queue position (verified on
FLEX-6500 fw 4.2.20.41343 — a 23-char send at `sent=48` replied `radio_index=49`
and `sent=` then climbed to 71), so `cwxEndIndex` is stored as
`radio_index + nChars - 1`. None of that state has a widget, so this is the only
non-hardware-poll way to assert the mechanism (cf. [`get dsp`](#get-dsp)).

```json
→ {"cmd":"get","model":"cwx"}
← {"ok":true,"model":"cwx","cwx":{
   "active":true,"tracking":true,"cwxEndIndex":14,"sentIndex":6,
   "speed":25,"speedStep":5,"delay":5,"qsk":false,"live":false}}
```

| field | meaning |
|---|---|
| `active` | `RadioModel::cwxActive` — a `cwx send` batch is in flight (TX keyed for it) |
| `tracking` | `true` while a queue-drain watch is armed (`cwxEndIndex >= 0`) |
| `cwxEndIndex` | the batch-end index = `radio_index + nChars - 1`, the value `sentIndex` must reach to release TX (`-1` = idle) |
| `sentIndex` | the radio's live `cwx sent=` counter (last char keyed) |
| `speed` / `speedStep` / `delay` / `qsk` / `live` | keyer settings |

**The drain proof:** on a keyed macro, `cwxEndIndex` jumps to the batch-end N when
the send reply arrives, `sentIndex` climbs to N as the radio keys each char, and
the frame it reaches N `tracking` flips back to `false` and `active` clears
(queueEmpty → `xmit 0`). Watching `cwxEndIndex` hold while `sentIndex` climbs to
meet it — over the full keying duration, not after one char — is the direct
evidence the batch-end index is right (radio_index is the batch **start**, so the
end is `radio_index + nChars - 1`). ESC mid-macro ([`cwx stop`](#cwx) / `clearBuffer`) resets
`cwxEndIndex` to `-1` so an aborted macro never triggers a spurious release. A
trailing property narrows it: `get cwx cwxEndIndex` → `{"value":14}`. Fields are
zero/`-1`/idle until a radio connects.

`get waveforms localDigitalVoice` includes the local helper's lifecycle,
implemented mode descriptors, registration name/verification, exclusive active
slice, persisted service settings, nested D-STAR routing, and delivery telemetry:
`health`, `healthDetail`, `metricsMode`, `metricsValid`, `metricsAgeMs`,
`rxRateHz`, cumulative and latest-window `vitaGaps` / `inferredSourceBlocks`,
turnaround, queue depth, and metric generation/sequence. TX observations expose
`txMetricsValid`, `txMetricsAgeMs`, `txRateHz`, cumulative and latest-window
`txVitaGaps` / `txNullFrames`, PCM clip/invalid counts, send failures, queue
depth, and tail samples/time. Version 3 TX telemetry also exposes
`txPreRollFrames`, `txPreRollDelayMs`, `txAmbeQueueMax`, cumulative and latest
AMBE underflow/overflow/sequence errors, vocoder submit failures and pending
depth, plus drain frames/timeouts/discarded frames. These fields distinguish
true VITA transport loss from D-STAR source-block deficits and TX
encoder/pre-roll/drain faults.

The nested `dstar` object exposes the friendly `route` selection (direct or
repeater origin, local CQ/station/repeater-area/custom destination, callsigns,
and separate repeater module letters), detected `serialDevices`, the latest 100
timestamped RX/TX `traffic` entries, and the full persisted `trafficCount`.
These reads are passive. Use generic `invoke` against the named D-STAR tab
controls to test configuration; no D-STAR configuration control keys TX.

The complete snapshot also includes `rawModeLists` and
`maximumDstrOccurrencesPerSlice`. The latter must be `1` after a successful
registration migration; unlike the UI mode combo, these values are captured
before backend deduplication.

### `waveform` - local service and registration maintenance

These actions never key the transmitter and do not require
`AETHER_AUTOMATION_ALLOW_TX`:

```text
waveform start dstar
waveform stop
waveform resync
waveform unregister <safe-registration-name>
```

`unregister` returns as soon as the command is queued. Poll `get waveforms`
until `lastCommand.pending` is false, require `lastCommand.code == 0`, then
poll the raw mode lists after the automatic slice-status resync. The verb is
generic; the bridge does not embed or preserve an old registration name.

### `get renderstats`

Combined rendering-analysis snapshot for before/after automation. It returns
every `panstats` entry, every WAVE/strip `wavestats` entry, every Client EQ
`eqstats` entry, the shared pan scheduler, and non-overlapping headline totals. The totals cover measured
GUI-thread FFT ingest, native/Kiwi waterfall ingest, GPU frame preparation,
software fallback painting, WAVE painting, and Client EQ painting. DSS timings are reported
separately because they are a subset of FFT/waterfall ingest.

```json
→ {"cmd":"get","model":"renderstats","selector":"reset"}
← {"ok":true,"model":"renderstats",
   "totals":{"panCount":1,"visiblePanCount":1,"waveScopeCount":1,
     "fftFramesPerSec":24.9,"gpuFramesPerSec":25.1,
     "fftIngestMsPerSec":4.2,"nativeWaterfallUpdateMsPerSec":3.8,
     "gpuFrameMsPerSec":2.7,"wavePaintMsPerSec":0.0,"eqPaintMsPerSec":1.1,
     "measuredMainThreadMsPerSec":10.7,
     "hiddenWaterfallUpdatesPerSec":0.0,
     "hiddenDssHistoryRowsPerSec":0.0,
     "waterfallAllocatedBytes":583680,
     "dssAllocatedBytes":37847040},
   "pans":[...],"scopes":[...],"eqCurves":[...],"renderScheduler":{...}}
```

Use `get renderstats reset`, wait for a fixed observation interval, then read
`get renderstats reset` again. This gives disjoint samples across pan, waterfall,
3DSS, scheduler, and WAVE counters with one command. `measuredMainThreadMsPerSec`
is instrumented GUI-thread work, not whole-process CPU percentage; use it for
causal comparisons while keeping the radio/display configuration fixed. As of
v26.8.1, the total includes Client EQ paint time; captures from older builds do
not include that component and are not directly comparable.

### Window repaint scheduling

`repaintScheduling on|off` enables or bypasses display-paced delivery of
`QEvent::UpdateRequest` for existing windows containing a live pan. This is a
transient profiling control, unavailable in Observe-only mode. It changes no
radio state, meter ballistics, or stream rate. Newly participating windows start
enabled on the shared-window QRhi path on Windows, Linux and macOS, including
QRhi software drivers (WARP, llvmpipe, etc.). QPainter builds
(`AETHER_GPU_SPECTRUM=OFF`) and legacy native-pan windows start disabled.
After a `repaintScheduling` call, windows that join later (for example a pan
floated afterwards) start in the requested state instead, for the rest of the
process. Disabling delivers any pending final update immediately, or for a
minimized or hidden window once it is shown again.

`get repaintstats [reset]` reports one entry per window, including those without
a pan. These are never paced (`enabled` is false), only held while minimized or
hidden. Each entry has
`enabled`, `frameIntervalMs`, `requests`, `deferredRequests`,
`updateDeliveries`, `updateDeliveriesPerSec`, `pending`, and `sinceSeconds`.
These count QWidget update-request deliveries, not screen presentations,
backing-store copy bytes, or hardware GPU work. Reset clears counters without
discarding a pending repaint or restarting its deadline.

The window scheduler works with both `AETHER_GPU_SPECTRUM=ON` and `OFF`.
When enabled, the pan scheduler marks widgets dirty immediately and leaves
frame pacing to the window. Qt merges the dirty regions, avoiding a second
timer that could miss an already queued window update.
After disabling, the pan scheduler resumes its original coalescing interval.
Use identical screen geometry, FFT/waterfall rates and input trajectories when
comparing; retain the delivered drag-event count as part of each sample.

### `get eqstats`

Per-Client-EQ-canvas paint and cache counters. The bridge finds widgets by
`inherits("AetherSDR::ClientEqCurveWidget")`, so it includes both the base widget and the
interactive `ClientEqEditorCanvas` subclass used by the strip/editor. The
active strip canvas has a stable selector: `stripRxEqCanvas` or
`stripTxEqCanvas`. Those path-specific selectors name the same widget at
different times: before a path is selected it is `stripEqCanvas`, and switching
between RX and TX replaces its object name rather than creating another canvas.

```json
→ {"cmd":"get","model":"eqstats","selector":"stripTxEqCanvas","property":"reset"}
← {"ok":true,"model":"eqstats","curves":[{
   "name":"stripTxEqCanvas","visible":true,"widthPx":1920,"heightPx":1080,
   "dpr":2.0,"fftUpdatesPerSec":25.0,"paintsPerSec":25.0,
   "paintMsPerSec":1.1,"backgroundCacheRebuildCount":1,
   "responseCacheRebuildCount":1,"backgroundCacheHits":624,
   "responseCacheHits":624,"cacheEligible":true,
   "cacheLayerByteLimit":33554432,
   "cacheTotalByteLimit":67108864,"cacheRetainedBytes":66355200}]}
```

`get eqstats [selector] [reset]` returns then clears the selected interval
when `reset` is supplied. FFT-only paints should increase the hit counters
without increasing either rebuild count. Each retained layer is capped at
33,554,432 bytes (67,108,864 bytes across both layers); ordinary physical 4K
(3840×2160) layers remain eligible.
Above that size, the widget paints directly and releases any prior layer once,
instead of reallocating cache storage every paint.

### `get panstats`
Per-panadapter (SpectrumWidget) frame-cost counters — how much GUI-thread time
each pan spends preparing frames, split by pipeline section, for before/after
rendering-cost proofs without a profiler attach. Counters are always on and
cost a few integer adds per frame.

```json
→ {"cmd":"get","model":"panstats"}
← {"ok":true,"model":"panstats","pans":[{
   "panIndex":0,"renderMode":"2D","renderer":"GPU QRhi (Metal; Apple M1 Ultra)",
   "widthPx":2280,"heightPx":1302,"dpr":2.0,"sinceMs":60012,
   "fftFramesPerSec":29.6,"ingestMsPerSec":8.1,
   "gpuFramesPerSec":29.6,"gpuFrameMsPerSec":97.4,"avgGpuFrameUs":3290.0,
   "fftBuildMsPerSec":64.2,"fftVboBytesPerSec":42049536.0,
   "overlayRebuildsPerSec":0.1,"overlayRebuildMsPerSec":1.9,
   "overlayUploadBytesPerSec":3964928.0,"wfUploadBytesPerSec":18240.0,
   "paintsPerSec":0.0,"paintMsPerSec":0.0,
   "overlayDirtyCauses":{"smartMtr":2,"detect":1,"other":3}}],
   "renderScheduler":{"enabled":true,"requests":612,"flushes":301,
   "coalescedRequests":288,"avgWidgetsPerFlush":1.9}}
```

| field | meaning |
|---|---|
| `gpuFrameMsPerSec` | **the headline number** — main-thread ms consumed per wall-second preparing + encoding this pan's GPU frames |
| `submissionIntervalP50Ms`, `submissionIntervalP95Ms`, `submissionIntervalP99Ms`, `submissionIntervalMaxMs`, `submissionIntervalSamples`, `submissionIntervalSaturated` | first 65,536 intervals between `QRhiWidget::frameSubmitted` signals since reset (`submissionIntervalSaturated` turns true once the cap is reached and later intervals are no longer recorded); includes window compositions reusing the pan's texture, so it is distinct from fresh pan render FPS, display presentation latency, and GPU execution time |
| `ingestMsPerSec` | `updateSpectrum()` cost (EMA smoothing, noise floor, waterfall fallback pacing) |
| `fftBuildMsPerSec` / `fftVboBytesPerSec` | FFT trace resample + vertex bake cost and VBO upload volume |
| `overlayRebuilds*`, `overlayUploadBytesPerSec` | static-overlay QPainter repaints (should be ~0/s when idle) |
| `overlayFrequencyRebuildsPerSec`, `overlayFrequencyRebuildMsPerSec` | GPU frames that repainted and uploaded only the frequency-anchored layer (slice markers, off-screen indicators) for a slice retune, leaving the background and screen-space layers alone; not counted in `overlayRebuilds*` |
| `overlayDirtyCauses` | Counts the first cause recorded when each layer needs repainting. The static layer includes `squelch`, `squelchHide`, `autoSql` and `gridSpacing`. Frequency causes include `sliceFreqLayer`, `sliceAdaptive`, `spots`, `sHistory`, `bandPlan`, `kiwiDxSpots`, `tnf` and `wsjtx`. Background changes include `grid` and `background`. `dbmRange`, `dbmDrag`, `noiseFloor` and `detect` can affect several layers or only the dBm strip. `smartMtrStrip` counts partial SmartMTR uploads. One event may invalidate several layers and several changes may share a repaint, so use the rebuild and upload counters for totals. |
| `previewOverlayTransformsPerSec` | GPU-only remaps of the retained frequency-overlay texture during pan/zoom; these should not produce matching full-image rebuilds/uploads |
| `previewOverlayCommitRefreshes` | exact CPU overlay refreshes performed when pan/zoom previews commit |
| `previewScaleRefreshesPerSec`, `previewScalePaintMsPerSec`, `previewScaleUploadBytesPerSec` | narrow frequency-scale strip refreshes during preview; separates the small correctness update from full-pan overlay work |
| `wfUploadBytesPerSec` | waterfall texture upload volume |
| `nativeWaterfall*` / `kiwiWaterfall*` | source-specific ingest rate and GUI-thread cost; `HiddenUpdates` identifies background Flex/Kiwi work |
| `waterfallVisibleRows*` / `waterfallHistoryRows*` | viewport and retained compact-intensity-history write rates/cost (history is written only for the visible source) |
| `dssLiveRows*` / `dssHistoryRows*` | live surface work (96 rows, up to 384 with 3D History), counted only in 3D mode; the 3D view keeps no history, so `dssHistoryRows*` stay 0. `dssHiddenLiveRowsPerSec` exposes the hidden-Flex live-ring warming (#4081) — hidden sources retain no deep history |
| `waterfallAllocatedBytes` / `dssAllocatedBytes` | current plus cached Flex/Kiwi/profile storage; waterfall history is counted by actually allocated lazy chunks, not logical capacity |
| `paintsPerSec` / `paintMsPerSec` | software-QPainter path — always 0 in a GPU build, where `SpectrumWidget::paintEvent()` is not compiled at all (see README ▸ GPU Spectrum Rendering); non-zero only in a build configured `-DAETHER_GPU_SPECTRUM=OFF` |
| `renderScheduler` | shared panadapter repaint scheduler counters; `coalescedRequests` and `avgWidgetsPerFlush` show cross-pan request coalescing |

`selector` filters by pan index (`get panstats 0`) or objectName. The only
accepted property is `reset`; it zeroes the counters after the read so
successive reads measure disjoint intervals. `get panstats reset` resets every
pane plus the shared scheduler counters; the same unfiltered reset in JSON is
`{"cmd":"get","model":"panstats","property":"reset"}` with no selector.
Adding a selector (`get panstats 0 reset`, or JSON with `"selector":"0"` and
`"property":"reset"`) resets only the matching pane. Supplying `reset` as both
selector and property returns `ok: false` with
`panstats reset must be a selector or a property, not both`.

A non-empty selector that matches no panadapter returns `ok: false` with
`no panadapter for selector '<selector>'`; an unfiltered `get panstats` still
returns `ok: true` with an empty `pans` array when the session has no local
pans. A typo such as `get panstats 0 rest` returns `ok: false` and resets
nothing.

> **Removed field:** `leanMode` (boolean) was dropped when Lean Mode was
> removed from the app — scripts that keyed on it should stop; every pan now
> always renders the full-quality path.

### `get tracedebug`
Per-panadapter `SpectrumWidget` trace diagnostics for proving Flex/Kiwi display
source behavior without screenshots. This is intentionally diagnostic rather
than user-facing state: use it to compare the currently displayed source, hidden
background histories, separate 2D/3D trace positions, and the 3D floor anchor
used by the stacked trace renderer.

```json
→ {"cmd":"get","model":"tracedebug","selector":"0"}
← {"ok":true,"model":"tracedebug","pans":[{
   "panIndex":0,"name":"SpectrumWidget","renderMode":"3D",
   "kiwiWaterfallActive":false,
   "noiseFloorPosition":75,
   "flexNoiseFloorPosition":75,"kiwiNoiseFloorPosition":68,
   "dssFloorDepth":6,
   "flexDssFloorDepth":6,"kiwiDssFloorDepth":10,
   "dssFloorDbm":-120.5,"dssSpanDb":90.0,
   "flexDssRows":96,"kiwiDssRows":96,
   "kiwiFftTraceFloorDbm":-124.0,
   "kiwiDisplayFloorDbm":-110.0,
   "flexBins":{"count":768,"finiteCount":768},
   "kiwiBins":{"count":768,"finiteCount":768}}]}
```

**The bins themselves** (#5806). With `property` `bins` and one pan as the
selector, the reply carries that pan's last decoded frame instead of statistics:

```json
→ {"cmd":"get","model":"tracedebug","selector":"0","property":"bins"}
← {"ok":true,"model":"tracedebug","property":"bins","pan":{
   "panIndex":0,"name":"SpectrumWidget","kiwiWaterfallActive":false,
   "count":1024,"finiteCount":1024,"fftFrameSequence":5120,"ageMs":31,"settledFrames":12,
   "centerHz":3775000,"spanHz":384000,"lowHz":3583000,"binHz":375,
   "encoderRangeValid":true,"encoderMinDbm":-140,"encoderMaxDbm":-20,"encoderYPixels":700,
   "bins":[-121.4,-121.9,...]}}
```

- `bins` is the last radio frame exactly as the widget decoded it: never
  smoothed, never reprojected after a pan or zoom, never cropped. It runs from
  `lowHz` in steps of `binHz` (`spanHz` / `count`), the pan geometry the
  widget showed when the frame arrived. It is the whole computed frame: on a
  radio that declares `hasDdcPanEdgeRolloff` (ANAN) the display shows only its
  central part, over a narrower span. A non-finite bin is `null`.
- `ageMs` is the time since that frame arrived (monotonic clock).
  `fftFrameSequence` tells two reads of the same frame apart. `settledFrames`
  counts the frames received since the geometry last changed.
- A frame carries no frequency geometry of its own, so the widget only pairs it
  with the geometry it is showing once that geometry has been steady for 3
  frames. Until then the reply is a refusal, `ok:false` with the reason:

  ```json
  ← {"ok":false,"error":"tracedebug bins: geometry changed 1 frames ago; wait for 3 settled frames"}
  ```

  The refusals: `no frame decoded yet` (also after the display was cleared,
  on disconnect or a profile load); `pan animation running`; `a pan or zoom is
  in progress` (a drag, or a zoom still settling or waiting to be sent); `a
  requested pan or zoom is not yet confirmed by the radio` (on a radio that
  confirms geometry: from the request until its echo, at most 2 s);
  `geometry changed after the last frame` and `geometry changed N frames ago`
  (any change of centre or bandwidth, shown or requested); `the last frame
  was decoded across a dBm range change`; and, while Receive Sync delays the
  spectrum, `the frame was held by Receive Sync; no age or geometry can be
  established` (a held frame may arrive after the pan moved; after one, 3
  unheld frames must follow). Turn Receive Sync off to measure. A refused client retries after a
  frame interval, or up to 2 s for an unconfirmed request. A
  retune the widget has not been told about yet (made elsewhere, before its
  status arrives) cannot be seen here.
- The values are in the units the backend delivered; nothing here calibrates
  them. On Flex they are decoded from the radio's pixel encoding, so one
  amplitude step is `(encoderMaxDbm - encoderMinDbm) / (encoderYPixels - 1)`.
  These fields belong to the returned frame: `encoderMinDbm`/`encoderMaxDbm`
  are the dBm range that frame was decoded with (the stream's decode scale
  when it reports one, else the widget's encoder range as the frame arrived),
  and `encoderYPixels` is the y-pixel count the widget held as it arrived.
  On HL2 they come from a host-side FFT and are not calibrated dBm. The receive
  level calibration sets the S-meter; the bins move by the same correction but
  show a steady carrier about 6 dB above its S-meter reading.
- When `kiwiWaterfallActive` is true, the pan is showing a KiwiSDR source and
  `bins` is still the radio's frame, not the trace on screen.
- A selector is required: `bins` without one is an error, and so is a selector
  that matches no pan.

`selector` filters by pan index (`get tracedebug 0`) or objectName. Key fields:

- `kiwiWaterfallActive` — whether this pan is displaying Kiwi spectrum/waterfall
  (`false` means Flex is displayed; audio and meters are separate concerns).
- `flexNoiseFloorPosition` / `kiwiNoiseFloorPosition` — the source-specific 2D
  trace position values restored when toggling displays.
- `flexDssFloorDepth` / `kiwiDssFloorDepth` — the source-specific 3D floor-depth
  values restored when toggling displays.
- `flexDssRows` / `kiwiDssRows` — rolling 3D history row counts for both display
  sources; useful for checking that hidden histories continue updating.
- `kiwiFftTraceFloorDbm` versus `kiwiDisplayFloorDbm` — distinguishes the FFT
  trace floor used by 3D placement from the waterfall color floor.
- `encoderMinDbm`, `encoderMaxDbm`, `encoderRangeGeneration` — the locally
  applied native pixel-decoder range, separate from the display axis.
- `noiseFloorReacquiring` — whether auto floor is waiting for a settled fresh
  sequence after a native range, tuning, antenna, or RF-gain transition.
- `nativeInputBins` — native FFT values delivered to the widget, before its
  temporal display smoothing, including any active local range rebase. These
  are decoded dBm, not raw VITA pixel rows.
- `renderedTrace` — the last native 2D trace submitted by the GPU renderer (or painted
  by the software renderer), with its axis, floor, time, local FFT sequence,
  and locally applied encoder generation. `valid:false` means no trace has
  rendered, or the visible source is Kiwi/3D. These generations are local
  diagnostics, not VITA wire tags;
  this snapshot does not certify scanout or exclude old UDP frames. Use a
  native screenshot to confirm the visible result.

`get meters` additionally reports `temperature` and `voltage` observations with
`status`, `value`, `unit` and `ageMs`. `status` is one of `unsupported`,
`unreliable`, `never-fed`, `stale` or `fresh`; every status but `fresh` has a
null value, and a fresh zero is still a real reading. `unreliable` is the same
known-bad annotation `all[].reliable` carries, rejected here rather than
reported as a qualified reading. The freshness budget is 1500 ms, matching
`FRESH_MS` in `tools/tx_meter_test.py` (`MeterModel::kVitalsFreshMs`).
**The legacy `paTemp` and `supplyVolts` scalars are now nullable** — previously
they always carried a number, falling back to a `0.0f` initialiser for a sensor
the radio never reported. A consumer doing arithmetic on them must handle null. The legacy `paTemp` and `supplyVolts`
scalars carry those same qualified values, **and so does `paTemp` in
`get radio`, in the `connect wait` reply and in `radiocert persist`'s `radio`
block** — one snapshot gives one answer about one sensor. `alc` retains the
native unit and age; `swAlc` is a legacy conversion and must not be labeled
physical Icom dBFS.

`txtest twotone` is refused whenever the connected backend does not declare a
`twoToneGenerator` record. That is a capability, not a family check: only Flex has a
two-tone route (`transmit set tune_mode=two_tone`), while Icom's `setTune()` and
the HL2's built-in test tone at zero offset both produce a single carrier, so
accepting the verb there would certify two-tone RF that was never on the air.
The refusal comes before the TX gate — it is about what the evidence would
claim, so it applies even when `AETHER_AUTOMATION_ALLOW_TX=1`. Ordinary TUNE
remains available in supported modes.

### `radiocert tune`: mode map, passband tuning, squelch consistency, and protocol contracts

`radiocert tune [freqMhz]` exercises the receive controls on slice 0 without keying.
Other slices are read-only snapshots. If the initial hardware DATA level cannot
be restored by a mode request (for example D2 or D3), `tune` and `all` skip the
radio changes and still run the local mode contract audit.
They do the same when the transmitter is already keyed. If it is keyed while the
tune stages run, the run ends there with an `INCONCLUSIVE` concern, and `all`
marks `rx`, `tx` and `meters` skipped. The starting filter, mode and frequency
return once the radio has received for one second. If that does not happen within
10 seconds, the `restore` stage is skipped and names the values to set by hand.

Only one slice at a time can use digital voice (`DSTR`, `RAD2`). While another
slice holds it, `mode-map` marks those modes `skipped` and does not select them.

- `mode-map` probes advertised modes first, followed by common cross-radio
  modes and aliases. If the first advertised mode is already active, the
  sweep tries another advertised mode first when available. If an alias
  leaves the receiver on the next mode, it tries a different advertised
  baseline before measuring. A silent same-mode write on an optimistic
  receiver is inconclusive and the sweep continues. When the radio
  supplies a mode list, silence on a mode outside that list leaves its row
  inconclusive without adding a concern. The sweep checks reported passbands
  and restoration, and compares hardware DATA for
  USB/DIGU, LSB/DIGL, FM/DFM and AM/DAM. The rewrite
  uses `IRadioBackend::setSliceMode()` directly because the desktop setter
  can ignore a repeat request. A missing echo leaves the rewrite inconclusive.
  A backend report alone cannot establish how the radio demodulates a signal.
  Read each result from `measured.modes` in the `mode-map` stage. For example,
  migrate `measured.USB` to `measured.modes.USB`. FDVL passbands use signed
  lower-sideband offsets even when the receiver reports positive audio offsets.
  Narrow AM filters are valid when they straddle the carrier.
- `passband-tuning` checks sideband centres, carrier-straddling filters and
  whether DIGU kept the exact CW edges. A mode-only reply leaves the
  passband inconclusive. Both edges must arrive with or after the mode.
  The width probe skips mutable filter presets because the reported edges
  cannot recover a saved IF width and independent tuning offsets. On a
  supported continuous filter it requests narrow and wide settings, then
  compares the restored edges with the confirmed starting pair. Inspect
  `measured.widthTuning` for `skippedReason`, `requestedRestore`,
  `readbackRestore` and `restored`. Missing confirmation is inconclusive.
- `squelch-mode-consistency` audits the advertised modes and checks whether
  a voice → data/CW → voice change activates squelch. It skips this round trip
  when automatic squelch is active or the selected voice mode already has
  squelch on. Each voice sample needs a fresh on/off report with or after the
  corresponding mode report. A missing sample is inconclusive. Each `policyByMode`
  row records whether the effective restriction matches DIGU (`matchesDigu`). AM and FM
  data modes can differ from DIGU without raising a policy concern.
- `mode-contract-audit` checks filter polarity, memory storage and the rigctl,
  SmartCAT and TCI mode names. `rigctlEcho` and `tciEcho` show the modes the
  normal receive commands would select if a client sent the reported names
  back. The audit uses the receiver's mode list and filter reference to flag
  lossy conversions without sending any command.
- `tuning` and `control-plane`: verify VFO frequency tracking across bands and initial dial setup.

### `radiocert tx`: the rf stimulus and the SWR gate

The bridge refuses `radiocert tx` and `radiocert all` without TX permission.
When the backend reports it cannot transmit, the transmit block attempts no key:
it skips the transmit dial setup (`control-plane`) and `preconditions`, and
`dsp-liveness`, `rf`, `carrier-suppression`, `sideband` and `lifecycle` each
report `status: "skipped"` with the reason in `observation` and an empty
`measured`. `keyRefusals` stays 0. In `radiocert all` the tune block then files
`control-plane` itself. On a transmit-capable radio, a key the radio declines (a
band limit, an interlock, or permission revoked mid-run) is still counted in
`keyRefusals`.

The `rf` and `meter-scale` stages key with a 1 kHz test tone at −20 dBFS;
`tone=<dBFS>` (−60 to −3) sets that level for both, and every other keyed stage
keeps −20. The run never raises the level or the drive by itself, and the
`AETHER_AUTOMATION_TX_MAX_POWER` ceiling still clamps drive; the report's
`radio.txPowerCeilingPercent` is that ceiling, `rfPowerClampedFromPercent` the
operator setting it lowered. The ceiling applies to phases that can transmit on
the connected backend. Cleanup restores the previous RF power only while the
same session still holds the diagnostic's setpoint. Where a backend withholds
SWR below its own forward gate (the health keys `forwardPowerSwrGateCounts`
and `forwardPowerSwrGateClears`), `rf`
reports `swrResult: gate-not-reached` with the gate, the key's forward peak, the
tone and the drive, instead of "no SWR reading".
`meter-scale` publishes `swr` and `micPeakDbfs` only from a confirmed key and a
fresh meter. Otherwise the value is `null` and is not judged, and `swrNote`
says the SWR was not measurable.
Full drive does not establish adequate stimulus: a quiet tone can still leave
the forward reading below the gate. Check the selected tone level and
independently measured forward power before drawing conclusions about the
detector or its scaling.

The receive-only `rx-sidebands` stage judges each mode's reference tone relative
to its own background. Silent captures and non-finite measurements do not count
as recovered carriers, so muted audio cannot produce an `expected` pattern.

The `rx-sidebands`, `sideband` and `lifecycle` stages measure through the
automation audio capture, which needs `AETHER_AUTOMATION=1` at launch. Without
it each of those stages reports `INCONCLUSIVE — audio capture unavailable` with
the engine's reason, publishes no levels, and does not key. A capture that arms
but returns no audio is reported as a missing receive-audio path, not as a
quiet band, and `rx-sidebands` then reports `summary.pattern: no-audio`.
`sideband` reports a refused key as INCONCLUSIVE with `keyConfirmed: false`,
and does not key its second leg. Its probe uses at most 5% drive and respects both
the starting drive and the bridge ceiling. The DSP check needs a fresh keyed
TX:MICPEAK sample. Carrier suppression uses fresh forward watts from the silent
key. Missing readings are reported as `null`. The lifecycle stage records the
peak sample amplitude across the output channels during transmit, including
zero for a continuing stream of digital silence. Icom MONI returns transmitter
monitor audio. The sideband stage on Icom leaves MONI alone and requests
verification on a separate receiver. Receive-only backends cannot establish
TX/RX agreement and report an inconclusive result when the probe runs.

RadioCert treats the initial dial and each frequency it requests as possible
radio echoes. A radio-side return to one of those frequencies can therefore
look like a delayed reply. An independent local tuning command, an unrelated
dial report, a superseding mode change or loss of the original slice or session
blocks subsequent keys. Each key also checks the current RF power setpoint.
Above the automation ceiling the diagnostic refuses to key and reports
`diagnosticKeyRefusal`. Cleanup respects newer operator power commands,
including commands that select the ceiling again.

On Icom profiles with VFO-wide duplex, a keyed run requests simplex if
a repeater shift is active. The control-plane stage waits up to about 14
seconds for the radio to report simplex. A local request alone cannot
authorize keying. A missing confirmation or a later duplex change prevents
keying and sets `diagnosticKeyRefusal`. The report's
`radio.duplexClearedForRun` gives the direction that prompted the request
or `null` if no change was requested. Cleanup requests the original direction
only after confirmed simplex, on the original slice and session with the
original dial and mode, and without a superseding operator change. Check the
radio's duplex setting after an interrupted run.

### `radiocert meters`: control readback, interlock and the SQL line

`radiocert meters [freqMhz] [sql=<MHz>]` runs the checks below, then
`meter-scale` and `control-effect`, then the meter inventory. `meter-scale` and
the mic-gain half of `control-effect` key; the RF gain and AGC-T half of
`control-effect` only receives. When the radio is disconnected, the backend is
receive-only, or the run has no transmit authorization (bridge TX permission
off), the run skips the keyed work and the transmit dial setup and
`preconditions` stages that prepare it:

- `meter-scale` reports `status: "skipped"` with the reason in `observation` and
  an empty `measured`.
- `control-effect` still runs its RF gain probe and reports
  `micGainExercised: false` with the reason in `micGainNotExercised`. It writes
  no mic gain.
- The inventory names the reason for any transmit meter it could not judge.

A run that skips its keyed work from the start (this, or a `tx` or `all` run on
a receive-only backend) applies no RF power clamp, so
`rfPowerClampedFromPercent` is null, and `radio.frequencyMhz` and `radio.mode`
name the dial the keyed work would have used. The check repeats before
`meter-scale` and before the mic-gain half, so `radiocert all` skips them for the
same reasons, for example on a receive-only backend.

| Stage | What it does | Concern when |
|---|---|---|
| `control-domain` | Writes every published speech-processor level (enabling PROC for the sweep) and squelch level 0…100 through the operator's setters. Both ends are held 6.5 s, two IC-7300MK2 polls. The squelch sample carries the enable. | a value never reads back as written, or reads back and then moves |
| `front-end-interlock` | On a pan publishing stepped preamp and attenuator labels, runs five transitions from both-off, timing when the stage *not* written settles. Restores the front end afterwards. | the radio moved the other stage and the pan showed it after more than 500 ms |
| `squelch-scale` | Parks the dial 1.5 kHz below the `sql=` carrier (default: the RX reference carrier), finds the lowest level that drops the operator's audio by 20 dB, confirms it at ±1 level, and compares the published line there with the carrier's pan peak. If Auto SQL is published, it repeats the search on band noise 10 kHz away. | the line is more than 6 dB from the carrier, or Auto's widest margin is below the noise gate |

`squelch-scale` is `INCONCLUSIVE` for a carrier above S9 (−73 dBm), for one that
fades during the search, for a peak at the pan floor, and when there is no audio with squelch open. Both squelch
stages decline while the RX applet's SQL button reads AUTO, because Auto SQL rewrites
the slice on every pan frame; when the button can't be found, the report says the
state was not observable. `freqMhz` and `sql=` take `tune`'s validation (finite,
0.001–105000 MHz), and a malformed argument is refused before anything runs.

Together the three stages add about 1.5–2 minutes of nested event loops to every
`radiocert meters` and `radiocert all`, and longer where Auto SQL is published
and the noise gate is searched too. A two-minute `meters` run is not a hang. Use a steady
groundwave carrier below S9, or the attenuator in front of a strong one. Each stage
restores the slice, squelch, processor and front end it changed.

### Slice state during `radiocert`

The diagnostic restores frequency and mode independently on the original slice
and session. Operator changes take priority over the diagnostic's remaining
tuning and mode probes. The `restore` stage reports the controls it requested
back to their original values and gives a reason for any skipped writes.

### `radiocert persist`

`radiocert persist` returns a **read-only persistence snapshot**, also allowed in
observe-only bridge mode. It does not enter the in-process tune/RX/TX runner,
change settings, force a save, or require an audio engine. It accepts no arguments.

The version-1 snapshot includes process/GUIClientID identity, settings-directory
identity, family and declared client-settings domain mask, radio/slice/pan state,
Display-panel presentation, client ownership and VFO attachment observations.
Display rows now carry `panId` so they can be joined to the live pan after a band
or session recreates objects. Pan snapshots also expose FFT average, weighted
average (with its known flag), waterfall rate (legacy name
`waterfallLineDuration`, **1..100, not milliseconds**, -1 unknown), center-known,
WNB and available RX antennas.

For Icom, `backendDiagnostics.result` also includes the read-only `civ scheduler`
payload. Its `stateFreshness` separates `transportConnected`, CI-V `identified`,
and `trackedStateReady`. The six tracked fields are selected-VFO frequency,
mode/DATA/filter tuple (decimal wire codes), squelch percent, AGC code, RF power
percent, and PTT. Each has a last decoded value, age, semantic key and status:
`never-confirmed`, `previous-context`, `stale`, or `confirmed`, plus two
independent booleans. **`pending`** means a write is in flight — it withholds
`trackedStateReady` but does not mask `status`, which keeps describing the last
confirmed value's age. **`accepted`** says the confirming frame was an accepted
observation; it is true everywhere except the one PTT case where a stale reply
agreeing with a pending unkey intent still publishes (Constitution VI forbids
suppressing a "still keyed" report) without being proof. A consumer citing PTT
as evidence of an unkey must require `accepted` and reject `pending`.
Only validated receive publications refresh these fields, including unchanged
replies. A setter or generic ACK cannot confirm them. Frequency/mode/filter
changes and outgoing VFO select/exchange invalidate the prior context; session
changes invalidate old observations. **Context invalidation is deliberately
coarser than the physical coupling:** a frequency change also sends `agcCode`,
`rfPowerPercent` and `ptt` to `previous-context`, which a frequency change
cannot actually affect. That is conservative rather than wrong — those fields
were last observed under a context that no longer holds — but it means
`trackedStateReady` flaps while an operator is tuning, and recovers only as
`onLinkTick` re-polls each field. Any readiness timing quoted from a **no-action
window does not describe a station in use.** The diagnostic age budget is 5000 ms and
does not change polling or authorize TX.

`trackedStateReady` is the conjunction of the fields whose per-field
`gatesReadiness` is true — frequency, mode/DATA/filter, AGC, RF power and PTT,
each reconciled on its own cadence. **Squelch is reported but does not gate
readiness.** The IC-705 and IC-7300MK2 profiles enable
`pollCwSquelchAndTxBandwidth`, which queues a squelch read every three link
ticks. A profile without periodic squelch reads, such as the IC-9700, can
report `squelchPercent` as `stale` five seconds after the initial snapshot
even on a healthy link. Read `gatesReadiness` for each field.
Fields outside this list, including
filter width and AGC threshold/off level, carry no freshness claim. CI-V has no
transaction identifiers, so delayed unsolicited data cannot prove physical
intent correlation or an unobserved front-panel VFO change with identical mode
and frequency.

The snapshot explicitly identifies its evidence as **client model and
presentation**. Some model setters update optimistically. Equality here alone
is neither independent wire readback nor proof of a durable disk commit.

The external supervisor runs the first receive-only Flex scenario set:

```sh
python3 tools/radiocert_persist.py plan
python3 tools/radiocert_persist.py run --app build/AetherSDR.app \
  --profile /tmp/persist-flex-profile --output /tmp/persist-flex-evidence \
  --serial EXACT_DISCOVERY_SERIAL --rx-antennas ANT1 ANT2
```

A separate opt-in scenario exercises two slices on one panadapter:

```sh
python3 tools/radiocert_persist_multislice.py plan
python3 tools/radiocert_persist_multislice.py run --app build/AetherSDR.app \
  --profile /tmp/persist-two-slice-profile --output /tmp/persist-two-slice-evidence \
  --serial EXACT_DISCOVERY_SERIAL
```

A third runner holds the control contracts that broke on the IC-7300MK2, for
Flex, HL2 or Icom:

```sh
python3 tools/radiocert_persist_controls.py plan
python3 tools/radiocert_persist_controls.py run --app build/AetherSDR.app \
  --profile /tmp/persist-controls-profile --output /tmp/persist-controls-evidence \
  --icom-host 192.168.1.90        # or --serial EXACT_DISCOVERY_SERIAL
```

It seeds the processor level at an interior value of the published maximum
(`transmit.speechProcLevelMaximum` in the snapshot), sets manual SQL to threshold 0
and requires Manual to hold through two polls, seeds a distinctive manual SQL
level, then quits, relaunches and checks both values came back from the radio. An
Icom connects by host. **The runner never handles credentials**: complete the
Icom sign-in in the client window at each launch (twice per run). If SQL Manual
cannot be re-entered after the boundary contract, that is recorded as a concern,
not a stop. SQL at 0 across a restart is not asserted, because a radio with no
squelch enable reads threshold 0 as Off.

The two-slice runner starts with one owned USB/LSB slice and requires advertised capacity for two.
Both 14.180 and 14.160 MHz RX seeds must fit inside the original pan span. The
runner creates the additional slice, assigns distinct SQL, AGC, filter and audio
values, switches the selected slice, exercises SQL on/off isolation and independent
mode round trips, then performs a normal restart with both slices present. Radio
slice letters identify the contexts across restart; current numeric IDs, owned
slots and pan relationships are validated before mutations. The RX applet is
checked against the selected slice, while both slices' model values are sampled.

Only the test-created slice is removed/reopened. Original values are restored
only when the current state still matches the test's expected state. Production
slice reveal may move the pan center; its restoration also checks for conflicting
changes and compares MHz at Flex's six-decimal wire resolution. Any unsupported
topology or unresolved restoration stops with evidence retained. Successful runs
quit the owned client. The single-slice runner still rejects multiple slices by
default. Both persistence entry points disable TX permission; transmitting tests
use the separately authorized procedure in `docs/automation/TX_TEST_PROMPT.md`.

Use new, separate profile and output directories. The supervisor initializes
`AutoConnectToLastRadio=False` through the normal `--config` CLI before the first
GUI launch, selects the exact discovered serial, requires Available status and
one owned slice/pan with no other clients, and checks TX/ownership before every
mutation. The profile remains the same for the whole run; its deterministic
GUIClientID remains the same while the process PID and bridge endpoint change.
No settings CLI operation or forced save occurs between Quit and relaunch.
`AETHER_SETTINGS_DIR` also isolates legacy preference migration: it cannot
import native user preferences or move the ordinary profile's legacy XML.

The current plan seeds distinct 20m/40m FFT average/FPS and mode/filter tuples,
changes Grid and waterfall palette through real Display controls, checks mode
and BAND round trips, quits via the production Quit action, waits for process
exit, relaunches, and checks the entry context **before** revisiting both bands.
The optional `--rx-antennas ANT1 ANT2` explicitly authorizes receive-port changes:
seed different RX ports on each band, check retention across band/restart, and
exercise ANT1→ANT2→ANT1 on 20m. Omit it to keep RX antennas untouched. Both ports
must appear in the radio's published antenna list. TX antenna is an untouched sentinel. Slice mute has its own applet contract. A disconnected receive port is expected to be quiet; audio
liveness is not a persistence assertion. It samples 11 observations
across five seconds after readiness; any sampled mismatch remains a CONCERN even
if a later sample recovers. This is bounded evidence, not a promise that later
overwrites cannot happen.

`persist.json` is an atomic, write-ahead journal: pending actions and full
before-state are durable before sending commands, and ambiguous replies stop the
run without retrying a mutation. `persist.md` provides a scenario table. Outcomes
are ESTABLISHED at the named evidence layer, CONCERN, or INCONCLUSIVE; unfinished
scenarios remain listed as not run. The exit status reports runner completion
(0) or interruption (2), not a radio pass/fail grade.

Live Flex findings refined the supervisor: command/status logging starts before
connecting and is captured by process and sequence number alongside observations.
Any detected log gap is recorded explicitly; a gap cannot support a claim that
no intermediate write occurred. A seed model/presentation mismatch is retained
while independent transitions continue. Later matching samples remain
INCONCLUSIVE as a retention verdict until the seed/observation discrepancy is
resolved; their matching observation is recorded separately. A safety, identity,
ownership, topology or ambiguous-command failure still stops mutations.
Owned app processes run in their own process session so the shell completing a
report does not inadvertently terminate the client left open for inspection.

Cleanup restores seeded fields only when the current tested values still match
the last test intent. It restores a custom filter in the mode that was edited
before returning to the original mode. Mismatches are preserved for inspection,
not overwritten. Band-stack, frequency/span and other contextual side effects
are captured but are **not automatically undone** in v1. On interruption, inspect
`action-pending`, `band-baseline`, `mode-baseline` and the last snapshot before
manual recovery; the owned client may still be open. The runner never kills an
unresponsive client or falls back to another radio.

The expanded applet catalogue (`tools/radiocert_persist_applets.py`) exercises
40 non-keying setting contracts through scoped real widgets: RF/Tune setpoints,
slice volume/pan/mute, manual SQL intent, AGC mode/threshold, mic gain, processor,
phone monitor, AM carrier, VOX threshold/delay, downward expander, separate CW
monitor/delay/speed, and both complete eight-band radio EQ curves and enables.
Earlier seeds remain sentinels while later controls change. Band/mode/antenna
round trips, normal restart and guarded cleanup have separate observations.
A mode-specific or disabled control is an explicit coverage gap, never silently
force-enabled. VOX enable, tuning, MOX and transmitting must all be known false
before any mutation. Profile loads and keying/arming actions are excluded.

The `persist` snapshot additionally includes `transmit`, `equalizer`, `audio`
and `dsp` resources. Slice snapshots include manual SQL threshold, tuning step,
RIT/XIT and DAX channel; transmit snapshots include boost/bias and accessory/TX
delays. Observation does not imply that the corresponding UI scenario ran.
The JSON contains per-setting inventory, observability, action, widget-readback,
transition and cleanup evidence, plus explicit remaining domain gaps.

Pan snapshots distinguish dispatched FFT requests (`averageIsRequest`,
`fpsIsRequest`) from the last valid radio publications (`radioReportedAverage`,
`radioReportedFps`, -1 until published). Flex 4.2.18 can acknowledge these setters
without echoing status to the setting client. The model follows FlexLib's local
update on dispatch and always yields to subsequent radio status, including the
previous value. No timer or persistence replays the request. A dispatched value
is not a radio-confirmed value; the runner requires the radio-published FFT
values on context revisit and restart, including cleanup revisits.

A real-app, no-radio restart smoke check is available with `smoke` instead of
`run` (omit `--serial`); it uses Qt offscreen. The policy test
`radiocert_persist_policy` uses only in-process data fixtures and no radio peer.
Process supervision currently supports macOS/Linux. Icom mutation contracts beyond the controls runner,
additional antenna types, multiple slices/pans, MultiFlex, crash/power-cycle recovery,
DSP, memory banks and layout/audio-device scenarios remain explicit gaps for
subsequent iterations. The broader issue table and proposed contracts are in
[the persistence research](research/radiocert-persist-research-2026-09-07.md).

The two-slice runner also tracks `flexAgcOffLevel` independently from AGC
threshold, selects AGC Off before and after restart to check the shared RX
slider, and records each slice's FM entry/return before explicit cleanup.
Stable AGC/filter changes may be restored only after recording the original
retention result; peer changes, missing fields and unrelated drift stop the
run. The expanded FM/AGC matrix is locally policy-tested but awaits a live run.
The single- and two-slice mutation runners remain Flex-only; Icom AGC modes do
not imply support for Flex's AGC threshold/off-level controls. The controls runner
above is the Icom-capable one.

### `get display`
Per-panadapter **Display panel** settings — every value the panel's PANADAPTER
/ WATERFALL / BACKGROUND / APPEARANCE / 3D VIEW groups own, as one flat object
per pan. Where `get tracedebug` is diagnostic internals, this is the operator's
own preferences, so a display change is assertable field-by-field instead of by
comparing screenshots.

```json
→ {"cmd":"get","model":"display","selector":"1"}
← {"ok":true,"model":"display","pans":[{
   "panIndex":1,"objectName":"",
   "fftAverage":0,"fftFps":25,"fftWeightedAvg":false,
   "fftHeatMap":true,"showGrid":true,
   "fftLineWidth":1.0,"fftSmoothing":0,"fftDecombHz":0,"fftLineColor":"#00e5ff",
   "fftFillAlpha":0.7,"fftFillColor":"#00e5ff",
   "noiseFloorEnable":false,"noiseFloorPosition":75,"viewLocked":false,
   "wfBlankerEnabled":false,"wfBlankerThreshold":1.15,"wfBlankerMode":0,
   "wfBlackLevel":15,"wfAutoBlack":true,"wfAutoBlackOffset":50,
   "wfAutoBlackRadioSide":false,"effectiveWfAutoBlackRadioSide":false,
   "wfColorGain":50,"wfLineDuration":100,
   "wfScrollbackEnabled":true,"wfScrollbackMinutes":20,
   "backgroundImage":":/bg-2027.jpg","backgroundOpacity":80,
   "backgroundFillColor":"#0a0a14",
   "freqGridSpacing":0,"freqScaleFontPt":8,"wfColorScheme":0,
   "spectrumRenderMode":0,"dssFloorDepth":6,"dssGain":70,"dssRowSpan":100,"dssTilt":58,"dssHistory":100,
   "kiwiWaterfallActive":false}]}
```

`selector` filters by pan index (`get display 0`) or objectName; omit it for
every pan. A trailing **property** narrows each entry to `panIndex`,
`objectName`, and that one field — `get display "" wfColorScheme` is the
one-line way to diff a palette across pans.

Field notes:

- `wfAutoBlackRadioSide` is the operator's stored **intent**;
  `effectiveWfAutoBlackRadioSide` is that intent masked by whether this radio
  computes a black level at all (#4606). They differ legitimately — assert the
  intent when checking what a preference action copied, the effective value when
  checking what renders.
- `backgroundImage` is `""` when the background is off entirely (the "Off"
  button), `:/bg-2027.jpg` for the default, `:/bg-silk-wave.jpg` for Silk Wave,
  otherwise a file path.
- `dssFloorDepth` and `noiseFloorPosition` are stored per display source;
  `kiwiWaterfallActive` says which one these resolved from, so a Flex-vs-Kiwi
  mismatch reads as a labelled difference rather than a mystery failure.
- `viewLocked` is the pan's Lock view state (the `pan N/panViewLockBtn`
  chrome button). Toggle it with
  `invoke "pan 0/panViewLockBtn" toggle`; it reads `false` and the button is
  disabled on a radio that declares no `panViewHold` (ANAN, RTL, an Icom
  whose scope is in Center).
- `fftAverage`, `fftFps`, `fftWeightedAvg` and `wfLineDuration` are
  radio-authoritative: the values here are what the widget last saw from radio
  status, and they settle a turn or two after a command.

**Proving "Clone to all Pans"** (Display panel → SYSTEM, above Reset to
Defaults) — change something on pan 0, clone, and diff:

```json
→ {"cmd":"invoke","target":"pan 0/displayColorSchemeCombo","action":"select","value":"2"}
→ {"cmd":"invoke","target":"pan 0/displayCloneToAllPansBtn","action":"click"}
→ {"cmd":"get","model":"display"}
← {"ok":true,"model":"display","pans":[
   {"panIndex":0,"wfColorScheme":2, …},
   {"panIndex":1,"wfColorScheme":2, …}]}
```

The radio-authoritative fields settle asynchronously, so re-poll rather than
asserting them in the same write as the click.

### `get rhi`
Per-panadapter `QRhiWidget` **surface geometry, color-buffer sizing mode, and
native-widget topology** — the widget size, devicePixelRatio, whether Qt owns
the color-buffer size, full-frame overlay/background textures, the waterfall
image/texture pair, and (on macOS) native-leaf/ancestor isolation. Automation
can assert automatic sizing under a fractional `QT_SCALE_FACTOR`, the separate
full-frame texture upload invariants from #4319, and the bounded native-view
hierarchy from #4339 in the same snapshot.

```json
→ {"cmd":"get","model":"rhi"}
← {"ok":true,"model":"rhi","pans":[{
   "panIndex":0,"name":"","visible":true,"widthPx":1100,"heightPx":455,"dpr":0.85,
   "gpu":true,"renderer":"GPU QRhi (D3D11; Intel(R) HD Graphics 520)",
   "rendererFailed":false,"rendererFailureReason":"",
   "colorBufferAutoSized":true,"colorBufferW":-1,"colorBufferH":-1,
   "overlayTextureW":936,"overlayTextureH":388,
   "backgroundTextureW":936,"backgroundTextureH":388,
   "waterfallTextureW":936,"waterfallTextureH":194,
   "waterfallImageW":936,"waterfallImageH":194,
   "waterfallTextureMatchesImage":true,
   "fullFrameTexturesEvenAligned":true}]}
```

| field | meaning |
|---|---|
| `dpr` | effective device-pixel ratio (fractional when `QT_SCALE_FACTOR` ≠ integer) |
| `rendererFailed` / `rendererFailureReason` | whether this panadapter's QRhi renderer failed and its recorded reason; a failed renderer reports `QRhi failed: ...` in `renderer` too. GPU builds only — omitted alongside the buffer fields when `gpu` is `false` |
| `colorBufferAutoSized` | `true` when the widget lets QRhiWidget auto-size (`fixedColorBufferSize` unset); this is the expected value |
| `colorBufferW` / `colorBufferH` | the unset sentinel `-1,-1` when auto-sized; any positive extent means a fixed buffer is active |
| `overlayTextureW/H` / `backgroundTextureW/H` | full-frame RGBA texture extents, or `-1,-1` before GPU initialization |
| `waterfallTextureW/H` / `waterfallImageW/H` | live GPU waterfall texture and retained CPU waterfall image extents |
| `waterfallTextureMatchesImage` | the CPU waterfall image fits within its GPU texture (texture ≥ image in both dimensions), so the upload is safe; holds across pop-out initialization even when the texture is floored larger than a small retained image (#4319) |
| `fullFrameTexturesEvenAligned` | both full-frame textures have even width and height (the #4319 upload-safety invariant), independent of the auto-sized QRhi color buffer |
| `nativeWindow` | macOS only: `true` when the `SpectrumWidget` has a native child window. All supported builds default to shared composition (`false`); `AETHER_PAN_NATIVE_WINDOW=1` restores the legacy native path for diagnosis. Qt older than 6.12 is unsupported; `AETHER_PAN_NO_NATIVE_WINDOW` is obsolete because sharing is the default. |
| `nativeAncestorsBlocked` | macOS only: whether the leaf has `WA_DontCreateNativeAncestors`, preventing its native-window request from promoting the surrounding QWidget tree |
| `nativeAncestorCount` | macOS only: number of QWidget ancestors marked `WA_NativeWindow`; both shared composition and the isolated native path expect `0` |

`selector` filters by pan index (`get rhi 0`) or objectName. On non-GPU builds
each entry reports `gpu:false` and omits the buffer fields. The three native
topology fields are emitted only on macOS; other platforms omit them.

For an automation-only QRhi failure check, launch with both
`AETHER_AUTOMATION=1` and `AETHER_AUTOMATION_FORCE_RHI_FAILURE=1`. The latter
keeps the platform's production QRhi API, presents only a blank clear pass, and
exercises AetherSDR's failure-reporting path; it has no effect unless automation
is enabled. Assert the per-pan `rendererFailed` state and the
`rhi.render-failed` panadapter message, then capture the composite pan surface
to confirm the warning card remains visible over the blank renderer. Production
QRhi failures enter the same reporting path through `QRhiWidget::renderFailed()`.

### `get clients`
Multi-session forensics (#3977/#3951): every client connected to the radio,
which of them have written **our** pans' dBm range, and which stale
predecessor sessions this client has evicted. `get pans` shows the symptom
(`minDbm` drifting between polls); this shows the culprit. Pan snapshots
(`get pan`/`pans`) also carry `clientHandle` + `ownedByUs` for ownership
assertions.

```json
→ {"cmd":"get","model":"clients"}
← {"ok":true,"model":"clients","evictionEnabled":false,
   "ourHandle":"0x443a5d3c","station":"Shack",
   "clients":[
     {"handle":"0x443a5d3c","station":"Shack","program":"AetherSDR","source":"","isUs":true},
     {"handle":"0x42ffe1c4","station":"Shack","program":"AetherSDR","source":"","isUs":false}],
   "foreignPanWrites":[
     {"handle":"0x42ffe1c4","dbmWrites":3,"lastPanId":"0x40000000",
      "lastMs":1783125692000,"evicted":true}],
   "evictedHandles":["0x42ffe1c4"]}
```

| field | meaning |
|---|---|
| `clients` | radio's client roster (from `sub client all`): handle, station, program, `isUs` |
| `foreignPanWrites` | per-handle tally of `min_dbm`/`max_dbm` status writes some OTHER client made against a pan whose radio-confirmed owner is us — the #3951 zombie signature |
| `evictedHandles` | stale same-station/same-program sessions whose `client disconnect` the radio **acknowledged** (confirmed, not merely attempted), via pan-reclaim or the 3-strike foreign-write rule |
| `evictionEnabled` | whether the 3-strike eviction may act. **Off by default** — detection and forensics always run; the force-disconnect requires `AppSettings["StaleSessionDefense"]` = `{"EvictionEnabled": true}`. The pan-reclaim eviction (scoped to our own pre-reconnect handle) is always active |

Counters and eviction marks are per-connection: they reset on disconnect,
because the radio recycles handle values across sessions.

Test recipe for session-fight classes of bugs: connect a second client to the
same pan (or replay `display pan set … min_dbm=…` from a raw TCP session —
see `tools/zombie_session_sim.py`), then assert `foreignPanWrites`
increments. With `EvictionEnabled` true and the offender's station+program
matching ours (it must be a **GUI** client to appear in the roster — a
`--bind-client-id` non-GUI zombie is tallied and logged but never evicted),
`evicted` flips true once the radio acknowledges the disconnect and the
offender's connection drops.

### `get dsp`
Client-side **AetherDSP** noise-reduction state — the counterpart to the
radio-side `nr`/`nb`/`anf` in `get slice`. There is no widget that exposes which
of the seven AudioEngine NR modules is active and how it's tuned, so this is the
only non-screenshot way to assert it.

The response also carries **`backend`** — the backend-owned DSP configuration,
separate from AudioEngine's AetherDSP chain. For HL2, these DSP chains run
inside AetherSDR on the host, not in radio firmware (#5401).

```json
→ {"cmd":"get","model":"dsp"}
← {"ok":true,"model":"dsp","dsp":{
   "active":"none",
   "methods":{
     "NR2":{"enabled":false,"available":true},
     "NR4":{"enabled":false,"available":true},
     "MNR":{"enabled":false,"available":true},
     "DFNR":{"enabled":false,"available":false},
     "RN2":{"enabled":false,"available":true},
     "BNR":{"enabled":false,"available":false},
     "NNR":{"enabled":false,"available":true}},
   "tuning":{
     "nr2":{"gainMax":0.6,"gainSmooth":0.85,"qspp":0.2,"gainMethod":2,"npeMethod":0,"aeFilter":true},
     "nr4":{"reductionDb":10,"smoothing":0,"whitening":0,"maskingDepth":50,"suppression":50,"noiseMethod":0,"adaptiveNoise":true},
     "mnr":{"strength":1},
     "dfnr":{"attenLimitDb":100,"postFilterBeta":0},
     "bnr":{"intensity":1},
     "nnr":{"strength":38,"model":0,"appliedSlot":0,"rxModeCw":false,
            "alpha":1,"alphaKneeDb":10,"tauSeconds":2,"maxGainDb":12,
            "smoothAttackMs":0,"smoothReleaseMs":0}},
   "backend":{
     "family":"hl2",
     "chains":[
       {"chain":"rx-wdsp","receiver":0,"level":"channel-config",
        "inputRateHz":48000,"dspRateHz":48000,"outputRateHz":48000,
        "inputBlockSize":512,"dspBlockSize":512,"outputBlockSize":512,
        "filterLowHz":150,"filterHighHz":2850,
        "agcMode":"fast","agcMaxGainDb":90,"agcSlopeDb":0,"agcFixedGainDb":10,
        "wdspNotchCount":0,"appliedNoiseBlanker":false},
       {"chain":"rx-wdsp","receiver":1,"level":"not-configured"},
       {"chain":"hl2-tx","level":"channel-config","modulator":"wdsp-txa",
        "wdspChannelId":2,"modulatorBlocks":18432,"modulatorFaultBlocks":0,
        "inputRateHz":48000,"outputRateHz":48000,"dspBlockSize":1024,"inputBlockSize":512,"dspRateHz":48000,
        "filterLowHz":300,"filterHighHz":2700,
        "alcEnabled":true,"alcTargetPeak":0.9,
        "alcReleaseSec":0.25,
        "micGainLinear":1}]}}}
```

- `active` — the name of the **one** enabled module (the modules are mutually
  exclusive), or `"none"`. There is **no** top-level `enabled` field.
- `methods.<NAME>` — `enabled` (engine state) and `available` (whether this build
  has the backend; `available:false` reflects a compile flag such as
  `HAVE_NVIDIA_AFX` (BNR) or `HAVE_DFNR`, so the button exists but is dimmed).
- `tuning` — per-module slider params: engine getters (`mnr`/`dfnr`) and the
  persisted `bnr` intensity, merged with the AppSettings-persisted
  NR2/NR4/DFNR-beta values. (BNR is the in-process NVIDIA AFX denoiser since
  #3902 — no container, so it exposes only `intensity`.)
- `tuning.nnr` — `model` reports Standard (0) or Premium (1). `rxModeCw` is
  true when the audible slices in the radio's mixed RX stream are all CW
  (slices on their own KiwiSDR source are left out), which puts the main RX
  on the CW-trained models. `appliedSlot` reports the voice (0/1) or CW (2/3)
  slot after audio processing catches up; while NNR is off, it reports the
  slot for the next enable.
- `backend` — **the backend-owned DSP read-back**. Everything above describes
  AetherDSP's chain in `AudioEngine`; this object describes the backend's
  separate DSP chains. For HL2, both `rx-wdsp` and `hl2-tx` run on AetherSDR's
  host I/O thread, so this is host DSP configuration, not firmware read-back.
  `family` is the connected backend's family (`"hl2"` above), and `chains`
  is a list with one entry per DSP chain that backend runs. It exists because
  the recurring defect on a new backend is model/DSP divergence — a control
  moves, the model records it, nothing reaches the DSP, and the symptom is "the
  control does nothing". Reading the requested values from `get slice` alone
  cannot prove that they reached the DSP; backend read-backs such as this object
  and `get hostnb` expose that distinction.
- `backend.chains[].chain` — **which** chain the entry describes: on a
  Hermes-Lite 2, `rx-wdsp` (WDSP on receive) or `hl2-tx` (the WDSP TXA transmit
  modulator, whose config is a different struct entirely). A backend may run
  more than one chain and they need not share a vocabulary, so key off `chain`
  rather than guessing from which fields are present. `rx-wdsp` entries also
  carry `receiver` — the **DDC index**, not a slice id.
- `backend.chains[].modulator` — **which transmit modulator produced the
  signal**, on an `hl2-tx` entry: always `wdsp-txa` (WDSP's TXA chain). Builds
  before #7758 could also report `phasing`, the in-tree modulator that has
  since been removed; a transmit report that does not say which modulator
  produced the signal is not actionable.
- On TXA entries, `level` is `channel-config` and `filterLowHz` / `filterHighHz`
  are the signed passband last accepted by the channel (negative for LSB/DIGL).
  `dspBlockSize` is the channel's DSP-rate size; `inputBlockSize` is its audio-rate
  size, and `dspRateHz` names the DSP rate. Refused requests leave applied values unchanged.
- `wdspChannelId`, `modulatorBlocks`, `modulatorFaultBlocks` — present only
  when the modulator has a WDSP channel behind it (so, `wdsp-txa` only).
  `modulatorFaultBlocks` counts blocks the modulator could not place on the
  wire, and is present **even at zero**: "no blocks were dropped" and "nobody
  counted" must not look the same. Non-zero means the modulator is being fed
  faster than it can drain, or has stalled. It is logged on `aether.hl2.tx`
  at once; on the HL2 the bridge value can trail the log by up to one refresh
  (below).
- `backend.chains[].level` — **how close to the DSP the values came from**.
  "Read-back" is used loosely, and the difference decides what a mismatch
  proves:
  - `channel-config` — what the channel was **opened** with, after any clamping
    or refusal. One level below the model and one above a query into WDSP
    itself. Within this entry, `wdspNotchCount` and `appliedNoiseBlanker`
    are exceptions: they query WDSP directly.
  - `dsp-config` — the DSP's **own state**.
  - `not-configured` — a chain that **exists with nothing behind it**. Reported
    present-but-unconfigured rather than omitted, and deliberately **without**
    the configuration fields, so there are no stale or default values to
    mistake for a real setting: a receiver with no channel behind it, or a
    transmit chain that has never been configured, refused its `configure()`, or
    been torn down by a disconnect, is exactly the state worth seeing.
- **The HL2 answers from a cache** (`IRadioBackend` thread-contract rule 3),
  so `get dsp` never waits on the radio's I/O thread. A verb that changes a
  reported field schedules a publish, which is gathered on the I/O thread
  behind the verb's own DSP change and lands on the next GUI-thread turn after
  that, so the new value is one round trip through the I/O thread late. A
  disconnect or a connect failure turns the `hl2-tx` entry `not-configured` at
  once. A disconnect leaves the receivers' channels in place, so their `rx-wdsp`
  entries keep reporting them; a receiver teardown or a connect failure changes
  them with the next publish. The live readings — `wdspNotchCount`,
  `appliedNoiseBlanker`, `modulatorBlocks`, `modulatorFaultBlocks` — are
  re-gathered every second, so they are up to about 1 s old, and longer while
  the I/O thread is busy (a cold WDSP open). After a verb, **poll** until the
  field converges; a single read straight after the verb can see the value
  from before it. `wait_for` and `assert_state` compare the whole property as
  text, so for `backend` poll `get dsp backend` and compare the field itself.
- **`dsp-config` describes the DSP, not the wire.** It is not liveness and not
  keying. Normal unkeying and transient link loss retain the applied
  configuration and still report `dsp-config`; for link state read
  [`connectState`](#connectstate) on `get radio`.
- **`backend` is absent entirely when the gather is empty.** No backend
  attached and a backend that does not implement the read-back both produce
  **no `backend` key at all** — never an empty
  object and never an empty `chains` list, because an empty object would read as
  "we asked, and the answer is nothing". `get dsp backend` errors with
  `unknown property 'backend' for dsp` in exactly the cases the bare form omits
  it. The HL2 answers from its cache and always reports at least its `hl2-tx`
  entry, so on an HL2 the key is never absent. **A caller must not read the
  absence as "this radio has no chains"** — it means the question went
  unanswered, which is a different fact. Both directions
  are pinned by `tests/automation_dsp_backend_readback_test.cpp`.
- A trailing property narrows it: `get dsp active` → `{"value":"NR2"}`, and
  `get dsp backend` returns the identical object the bare form reports. The
  read-back is merged into the snapshot **before** the property branch for that
  reason: `assert_state` and `wait_for` only ever issue property reads, so a
  field reachable only from the bare form is a field no automation client can
  assert on.

### `get wavestats`
Per-scope paint/append counters from every `WaveformWidget` instance — the
sidebar WAVE applet (`waveAppletScope`) plus the Aetherial strip's TX/RX
waveform panels (`stripWaveformScope`). This is the no-profiler way to prove a
rendering-cost change: `paintMsPerSec` is the main-thread paint budget the
scope actually consumed, in milliseconds per wall-clock second.

```json
→ {"cmd":"get","model":"wavestats"}
← {"ok":true,"model":"wavestats","scopes":[{
   "name":"waveAppletScope","windowTitle":"AetherSDR","windowClass":"AetherSDR::MainWindow",
   "floating":false,"visible":true,"tx":false,"paused":false,
   "mode":"Scope","fps":60,"windowMs":1000,"sampleRate":48000,
   "widthPx":244,"heightPx":110,"nativeWindow":false,
   "nativeAncestorsBlocked":false,"nativeAncestorCount":0,"sinceMs":40012,
   "paintCount":2381,"paintsPerSec":59.5,"avgPaintUs":312.4,"maxPaintUs":1893,
   "paintMsPerSec":18.6,"appendsPerSec":124.9,"samplesPerSec":47980.1}]}
```

- `paintMsPerSec` — `avgPaintUs × paintsPerSec / 1000`; the headline number.
- `mode` uses the applet's UI names: `Scope` / `Envelope` / `History` / `Bands`.
- `floating` + `windowClass` — which top-level surface hosts the scope
  (`MainWindow` docked, `FloatingContainerWindow` popped out, or the strip).
- `nativeWindow`, `nativeAncestorsBlocked`, and `nativeAncestorCount` expose
  the same QWidget/native-surface topology as `get rhi`. On macOS, waveform
  scopes embedded in scroll areas are expected to remain composited
  (`false`, `false`, `0`) so their rendering follows QWidget resize, scroll,
  and clipping geometry.
- Counters accumulate from app start; a selector narrows to one scope
  (`get wavestats waveAppletScope`) and the pseudo-property `reset` zeroes
  the counters after the read (`get wavestats "" reset`) so successive reads
  measure disjoint intervals.
- Hidden scopes keep counting appends (the data feed stays live) but never
  paint — `paintsPerSec` 0 with a nonzero `appendsPerSec` is the expected
  hidden-widget signature, not a bug.

### `get hostnb`
The host-side impulse noise blanker, answered by the **backend** rather than by
the slice model. Only meaningful on a radio that declares
`hasHostNoiseBlanker` — currently HL2 and ANAN. Both run WDSP's ANB on
this host ahead of demodulation. The bridge asks `nb.get` in the selected
backend's extension namespace (`hl2` or `anan`); it does not infer applied
state from the slice button.

```json
→ {"cmd":"get","model":"hostnb"}
← {"ok":true,"model":"hostnb","hostnb":{"receivers":[
   {"ddc":0,"panId":"0x40000000","on":true,"level":80,"threshold":7.579,
    "requestedOn":true,"requestedLevel":80,"hasChain":true}]}}
```

- **Why it is not `get slice nb`.** That field comes from `SliceModel`, which
  is set the moment the operator clicks NB — it is true whether or not the
  intent survived the seam. A backend that ignored `setSliceNoiseBlanker`
  entirely would still report `nb: true` there and look correct.
- **`on`/`level` are read from the DSP, not from the request.** They are the
  state the WDSP stage actually holds, read across the thread boundary from
  `Hl2RxDsp` or `AnanRxDsp`. `requestedOn`/`requestedLevel` are what the backend
  was asked for. Reporting both is the point: the request is stored synchronously while
  the stage is configured through a queued call, so **a mismatch between the
  pairs is exactly the "the control moves and nothing happens" failure this
  verb exists to catch.** A readback that echoed the request would certify its
  own input.
- Because the seam is asynchronous, the pairs can differ for a few
  milliseconds right after a toggle. A driver asserts on them settling, not on
  the first read — `wait_for` rather than a bare `get`.
- On ANAN, `hasChain` is false until a channel is installed. An asynchronous
  rebuild keeps the outgoing channel, so readback continues to report its
  applied state until the swap. A disconnect retains that channel too: this
  field describes the DSP stage, not whether radio samples are arriving.
  With no chain, `on` is false and `level` is zero, regardless of the request.
- `threshold` is what WDSP got, computed from the **applied** level: the 0..100
  level runs the opposite way from WDSP's trigger (a multiple of the running
  average magnitude, so **smaller is more aggressive**). Level 0 → 100,
  level 50 → 20, level 100 → 4.
- `on`/`level` are **per receiver**, not radio-wide — unlike the notches. HL2
  can report multiple receivers; ANAN currently reports DDC 0 only. ANAN
  retains the requested NB pair across reconnects and radio identity changes,
  and publishes it to the replacement slice so its NB button agrees.
- Errors on a radio that does not declare the capability, rather than returning
  an empty success that a test could pass against.

**Proving the blanker end to end:**

```
slice dsp nb on 80          # drive the control the operator drives
get hostnb                  # DSP agrees: on=true, kind=1, level=80,
                            #   threshold≈7.6, and requested* match it
get slice active nb         # model agrees too
slice dsp nb off
get hostnb                  # on=false everywhere
```

**The second blanker (NB2):**

```
slice dsp nb2 on 80 4       # WDSP's NOB, level 80, fill 4 (interpolate)
get hostnb                  # kind=2, fill=4; `on` is still true, so a script
                            #   that only reads `on` keeps working
slice dsp nb2 on            # switch to NB2 without touching level or fill
slice dsp nb on             # back to the first blanker; at most one ever runs
```

`kind` is 0 off, 1 NB (WDSP's ANB, which silences the blanked window) and 2 NB2
(its NOB, which reconstructs it). `fill` is WDSP's own numbering for that
reconstruction — 0 zero, 1 sample-hold, 2 mean-hold, 3 hold-sample,
4 interpolate — and applies to NB2 only. Only `nb2` accepts it; `slice dsp nb on
80 4` is an error rather than a silently ignored argument.

### `tune`
Set a slice's frequency in MHz — the most fundamental control the
custom-painted `VfoWidget` couldn't expose. RX/config only; despite the name it
does **not** key (cf. `atu tune`, which does). Honors the per-slice VFO lock.

Without a slice id the **active slice** is tuned (the original verb shape).
An optional second argument (bare line) / `id` field (JSON) targets a specific
slice by id, so scripts driving a non-active slice no longer need the racy
`slice select` → `tune` → re-select flap:

```json
→ {"cmd":"tune","value":"7.175"}
← {"ok":true,"tune":7.175,"sliceId":0,"letter":"A"}

→ {"cmd":"tune","value":"14.074","id":"1"}
← {"ok":true,"tune":14.074,"sliceId":1,"letter":"B"}
```

Bare-line form: `tune 14.074 1`.

Refused with `refused: slice A is VFO-locked` when the slice is locked, with
`no slice with id N` when the id names no slice, and with `refused: slice N
belongs to another client` when another client owns it (Multi-Flex). To
recenter the *pan* (band change) rather than move the slice within it, use
[`pan center`](#pan).

**The value is MHz.** Passing Hz is refused rather than converted:

```json
→ {"cmd":"tune","value":"14200000"}
← {"ok":false,"error":"tune takes MHz, not Hz — got 14200000 (did you mean 14.200000?)"}
```

The threshold is 105000 (ten times the top of the band table), so any value a
transverter could plausibly need still passes. It is deliberately not
auto-corrected: `14200000` would have to mean 14.2 MHz here and something else
in every other frequency verb.

Four refusals guard the value, and the wording differs on purpose. The same
four — same thresholds, one shared helper, the verb's own name in the message
— also guard [`targettune`](#targettune) and [`pan center`](#pan):

| input | reply |
|---|---|
| `> 300000` | `tune takes MHz, not Hz — got 14200000 (did you mean 14.200000?)` |
| `> 105000`, `<= 300000` | `tune takes MHz — got 122250, above the 105000 MHz ceiling. If that was Hz, resend as 0.122250; if it is a millimetre-wave frequency in MHz, it is beyond what AetherSDR can tune` |
| `< 0.001` | `tune requires at least 0.001 MHz — got 1e-300` |
| `nan`, `inf`, `-inf`, `0`, negatives, unparseable | `tune requires a positive finite frequency in MHz` |

The second row exists because that window is genuinely ambiguous — an Hz
mistake, or a real millimetre-wave allocation (122.25 / 134 / 241 GHz) entered
correctly in MHz — so the reply offers both readings rather than asserting a
conversion. `nan` and `inf` get their own row because `"nan"` parses as a number
and fails every range comparison, so it would otherwise pass the guard entirely.

**kHz-for-MHz is accepted**, not refused: `tune 14200` is indistinguishable from
a 14.2 GHz transverter request, which is inside the headroom the ceiling exists
to protect. It reaches the radio and, if 14.2 GHz is out of range, becomes the
same silent no-op described below — so a client that might send kHz should
verify with [`get slices`](#get).

Note `ok:true` is an **acknowledgement, not a confirmation** — `tune` echoes the
frequency you asked for. The slice model records a tune optimistically and the
radio's own value arrives asynchronously afterwards, so a request the radio
rejects or clamps still returns `ok:true` with the requested value echoed back.
Read the frequency back with [`get slices`](#get) if you need to know where the
radio actually landed.

### `targettune`
Tune through the same absolute-target policy used by typed frequency entry and
other commanded jumps. Unlike `tune`, this can preselect a different band stack
before applying the final frequency, so it is the bridge path for testing
radio-authoritative band restores. RX/config only and honors VFO lock and SWR
sweep guards.

```json
→ {"cmd":"targettune","value":"146.520"}
← {"ok":true,"targetTune":146.52,"sliceId":0,"letter":"A"}
```

**The value is MHz.** The [four refusals listed under `tune`](#tune) apply here
unchanged — same thresholds, same shared helper, `targettune` in the message:

```json
→ {"cmd":"targettune","value":"14200000"}
← {"ok":false,"error":"targettune takes MHz, not Hz — got 14200000 (did you mean 14.200000?)"}
```

`ok:true` carries the same caveat as `tune`: it is an acknowledgement that the
request was accepted and dispatched, not a confirmation that the radio landed
there. Read the frequency back with [`get slices`](#get) if you need to know.

### `net`

Manage the operator's local reminder schedule through the same service and atomic save as
the Net Scheduler window. No radio connection is required. JSON requests carry `cmd: "net"`,
an `action` and a `params` object. Read operations and navigation work in observe-only mode.

| Action | Parameters | Result |
|---|---|---|
| `list` | none | Entries with IDs, opaque revisions, local and UTC next start, and next enabled alert |
| `get` | `id` | One entry |
| `add` | client-generated UUID `id`, `fields` | Saved entry or the existing identical entry on retry |
| `edit`, `delete` | `id`, `revision`; edit also takes `fields` | Confirmed write, or `stale_revision`, `not_found`, or `persist_failed` |
| `open` | `id`, optional ISO instant `occurrenceUtc` | Raise the scheduler and select the net and occurrence |

The CLI uses the same action with a single quoted JSON object, for example
`python3 tools/automation_probe.py net list` or
`python3 tools/automation_probe.py net get '{"id":"<id from list>"}'`.

The corresponding MCP tools are `net_reminder_list|get|add|edit|delete|open`. An add requires
`name`, `timeOfDay` (HH:MM), IANA `timezone`, `rrule`, `reminderLeadMinutes`, and a
`preset` containing receiver dial frequency `freq` in **MHz** and `mode`. Use an empty
rule with `startDate` for a one-time net. Supply an anchor date for intervals greater
than one or a weekly rule without `BYDAY`. In the latter case the anchor sets the weekday.
The editor supports intervals of 1–52 and receive filter edges from −12,000 to 12,000 Hz.
Lead and duration each accept 0–525,600 minutes. Values outside these ranges return
`invalid_field`. Optional `sourceUrl` records an HTTP(S) club schedule and `notes` records
operator details. A patch merges supplied preset fields and preserves the rest.

Each operation reads the saved schedule. Writers lock the file before checking revisions,
including edits and imports from the GUI. On `stale_revision`, fetch the entry again and
review the changes before retrying. A busy writer returns `persist_failed`. If the saved
schedule is damaged or contains duplicate IDs, the same error identifies the file to
repair. Reads and writes resume on the next request after repair.

For example, after the operator selects a weekly net, an agent can call
`net_reminder_add` with the following arguments (illustrative club and schedule).

```json
{
  "id": "5245e49b-3362-43a0-afce-41f23ff3287d",
  "fields": {
    "name": "Tuesday club net",
    "rrule": "FREQ=WEEKLY;BYDAY=TU",
    "timeOfDay": "19:30",
    "timezone": "America/Los_Angeles",
    "reminderLeadMinutes": 15,
    "preset": {"freq": 146.94, "mode": "FM"},
    "sourceUrl": "https://example.org/club/nets"
  }
}
```

Retain the UUID across retries. A changed payload on the same UUID returns
`id_conflict`. On a stale edit, get the latest entry and review the changed
fields before retrying. Read `entry.nextOccurrenceLocal` for the next net
start, and `entry.nextReminderUtc` for the next enabled alert. Either may be
null when no future event is scheduled. `open` selects the reminder and
returns `no_gui` when navigation is unavailable. The operator can use **Tune
Now** in the scheduler.

### `memory`
Recall a radio memory through `MainWindow::activateMemorySpot()`, including its
cross-band preselection and delayed reveal behavior. The optional `panId`
selects the target pan; omit it to use the active/preferred slice. RX/config
only.

```json
→ {"cmd":"memory","action":"activate","value":"12 0x40000000"}
← {"ok":true,"memory":"activate","index":12,"panId":"0x40000000"}
```

Works the same whether the slots live in the radio (Flex) or in the host-side
memory bank (`LocalMemoryBank`, used by HL2/Kiwi/demo and whenever no radio is
connected). On the local bank there is no radio-side `memory apply`, so
`RadioModel::recallLocalMemory()` applies the stored channel to the active slice
through SliceModel's operator-issue setters — the same path the panel controls
use, so the write reaches the radio through the backend seam.

Use the structured MCP tools or send `{"cmd":"memory","action":"list","params":{}}`
to work with saved channels without recalling them. Each result includes the
destination store. A Flex store belongs to that radio. The shared local bank
belongs to AetherSDR, including entries imported from an Icom radio. Editing a
local copy writes only the local bank.

| MCP tool / bridge action | Parameters |
|---|---|
| `memory_list` / `list` | Optional exact `group`, integer `minHz` and `maxHz`, and original `store` ID |
| `memory_get` / `get` | Opaque entry `id` |
| `memory_create` / `create` | `store` from the list, a unique `requestId`, and `fields` with `name`, `group`, `frequencyHz` and `mode` |
| `memory_update` / `update` | Entry `id`, observed `revision`, and the `fields` to patch |
| `memory_delete` / `delete` | Entry `id` and observed `revision` |

The CLI uses the same actions and parameters. Pass one quoted JSON object so
channel and group names retain their spaces. For example:

```sh
python3 tools/automation_probe.py memory list '{"group":"Portland Metro"}'
python3 tools/automation_probe.py memory update '{"id":"<entry-id>","revision":"<revision>","fields":{"group":"Beaverton Repeaters"}}'
```

Frequency and repeater offset are integer Hz. Give a nonnegative offset
magnitude and choose its direction with `offsetDir`. A tone must be a multiple
of 0.1 Hz. Use `off` or `ctcss_tx` for `toneMode` on Flex. Each store reports
its `writableFields`. List and get work in Observe only.

A create starts with the following defaults. An update changes only the supplied
fields. If you give just one filter edge, it must leave the low edge strictly
below the high edge after applying the default or retaining the existing edge.

| Omitted field on create | Value |
|---|---|
| `owner` | Empty string |
| `step` | 100 Hz |
| `offsetDir`, `offsetHz` | `simplex`, 0 Hz |
| `toneMode`, `toneValue` | `off`, 0 Hz |
| `squelch`, `squelchLevel` | `false`, 0 |
| `rttyMark`, `rttyShift` | 2125 Hz, 170 Hz |
| `diglOffset`, `diguOffset` | 2210 Hz, 1500 Hz |
| `rxFilterLow`, `rxFilterHigh` | Mode passband below |

| Mode | Low / high (Hz) |
|---|---|
| FM, NFM, FMN, DFM | −8000 / 8000 |
| WFM, WBFM | −40000 / 40000 |
| USB, FDVU, FDV, DV, DSTR, DSTAR | 100 / 2900 |
| LSB, FDVL | −2900 / −100 |
| DIGU, NT | 150 / 3000 |
| RAD2 | 800 / 2200 |
| DIGL | −3000 / −150 |
| RTTY | −285 / 115 |
| CW, CWU, CWL, CWR | −250 / 250 |
| AM, SAM, AME | −4000 / 4000 |
| DSB | −3000 / 3000 |
| DRM | −5000 / 5000 |

The Flex subscription has no end-of-list marker. Its snapshot reports
`complete: false` and a lost link also sets `stale`. A local bank reports
`complete: false` during a radio import. Wait for sync to finish before
deciding which channels are missing.

A write holds the reply for up to five seconds. A confirmed radio write has
matching status for the requested fields or a removal observation. A local
write commits before it appears in the list. A `persist_failed` edit leaves
the previous entry and revision intact. Stale revisions and changed
destinations stop the edit. Data operations leave tuning and PTT alone.

A timeout or permission change after dispatch can return `unverified` with
`reconcile_original_store`. List the **original destination** and check any
`candidateIndex` against the name, group, frequency and other requested fields.
The bridge never deletes an uncertain slot. Within one store session, reuse
the same create request ID and identical fields to retrieve the recorded
outcome. A different payload returns `id_conflict`.

Some radios, including a FLEX-6700 on 4.3.16.42034, acknowledge a write
without sending the changed fields to the writer. The bridge marks that
snapshot `stale`. Even a new list or get can show the initial allocation or
the previous name. Updates and deletes of that slot return `stale_revision`
until a new session. Reconnect to the same radio when it is safe to do so
and check the fields in its fresh memory list.

A reconnect changes the store and entry IDs and clears request history.
Verify the original radio serial or the original local settings bank, list it
again and reconcile any partial entry before deciding whether a new create is
needed. Use fresh IDs and revisions for subsequent edits. Replaying the old
request ID against a new store ID can create a duplicate.

### `slice`
Slice lifecycle, mode, diversity, Center Lock, Slice Link, TX assignment,
antennas, and receive source. All actions are RX/config — none keys the
transmitter. `add`/`remove`/`tx`/`diversity` are async (radio-authoritative);
re-poll `get slices`.

```json
→ {"cmd":"slice","action":"add","value":"14.074"}
← {"ok":true,"slice":"add","freq":14.074,"requested":true,"sliceCount":2}

→ {"cmd":"slice","action":"tx","value":"1"}
← {"ok":true,"slice":"tx","id":1,"requested":true}

→ {"cmd":"slice","action":"mode","value":"DSTR"}
← {"ok":true,"slice":"mode","id":0,"mode":"DSTR","requested":true}
```

| `action` | `value` | effect |
|---|---|---|
| `add` | optional `<mhz>` | request a slice through RadioModel (radio-wide slot capacity is pre-checked; refused at the slice limit, naming any foreign occupant). Omit the value for default placement; an explicit value follows the same parse and tunable-range rule as `tune`, so a malformed, non-finite, non-positive or out-of-band value is an error, never a default-frequency fallback |
| `remove` | `<sliceId>` | remove a slice (refuses the last one) |
| `select` | `<sliceId>` | make a slice the active slice (`slice set <id> active=1`) |
| `tx` | `<sliceId>` | make a slice the TX slice — the external-split transition; radio enforces single-TX |
| `mode` | `<name>` e.g. `DSTR` | set the active slice mode through `SliceModel`; validated against the radio-advertised mode list |
| `filter` | `<lowHz> <highHz>` e.g. `-3000 -150` | set the active slice passband through `SliceModel::setFilterWidth`, which emits a typed `receiveFilterRequested` with Operator origin and reaches `IRadioBackend::requestSliceFilter`. Mode normalization emits a separately tagged request: host DSP applies it, while Flex preserves its radio-owned mode-filter memory. Assert the passband before measuring the audio path. Returns requested edges and post-normalization `filterLow`/`filterHigh`; desktop model readback alone does not prove hardware application. Use `-4000 4000` for a carrier-straddling AM passband |
| `filterpreset` | `<FIL1\|FIL2\|FIL3>` | select a stable radio-owned RX filter slot without conflating it with a passband-width edit. Returns the requested slot; re-poll `get slice active filterPreset` and the filter edges for radio-authoritative readback |
| `agc` | `<off\|slow\|med\|fast> [threshold 0..100]` | set receive AGC through `SliceModel` operator setters and typed `receiveAgcRequested` requests. Applies threshold before mode; each changed field dispatches independently. Flex writes only that field; the default backend adapter passes the current mode/threshold pair to host DSP for either edit. HL2 maps this to WDSP RXA AGC mode and ceiling in dB. This is not an atomic paired command. Use `off` with a low threshold for a linear measurement path |
| `dsp` | `<nr\|nb\|nb2\|anf\|squelch> <on\|off> [level] [fill]` | drive the receive DSP controls an operator drives — noise blanker, noise reduction, auto-notch, and squelch (with an optional 0..100 level). `nb2` selects WDSP's second impulse blanker and takes an optional fill mode 0..4; at most one blanker runs, so `nb2 on` replaces `nb`. An explicit ANF level is forwarded like the NR level. Mode-dependent receive DSP rejects unsupported `on` requests but still accepts `off` intents for cleanup; command success is not a confirmed DSP readback. `slice dsp squelch` is the squelch path; there is deliberately no separate squelch verb (#5102) |
| `tone` | `<off\|ctcss_tx> [freq]` | set the FM CTCSS encode mode and tone. The value is applied before the mode, so enabling CTCSS never keys on the previous tone for a round trip. The mode pair is what a FlexRadio slice carries |
| `offset` | `<simplex\|up\|down> [mhz]` | set repeater duplex. The magnitude is unsigned (0..100 MHz — the GUI spinboxes' own bound); the direction carries the sign. Writes all three radio fields — `repeater_offset_dir`, `fm_repeater_offset_freq` **and** the signed `tx_offset_freq` that actually moves the transmitter — then reports `txOffsetFreq` so the applied split can be asserted rather than assumed |
| `diversity` | `<sliceId> <on\|off>` | enable or disable diversity through the slice model; re-poll `get slices` for parent/child state |
| `centerlock` | `<sliceId> <on\|off>` | enable or disable Center Lock for that exact slice through the same per-pan path as the context menu; an explicit id permits testing either diversity member |
| `link` | `<sliceIdA> <sliceIdB> <on\|off>` | engage or dissolve one cross-panadapter Slice Link pair through the same MainWindow handler as the context menu; multiple independent pairs are supported, but each owned non-diversity slice may belong to only one pair — assert each pair via the reciprocal `linkedTo` snapshot fields |
| `txant` / `rxant` | `<port>` e.g. `ANT2` | set the TX/RX antenna of the TX (else active) slice; validated against the slice's antenna list — establish the dummy-load antenna before any TX-safety gate, then read back with `get slice tx txAntenna` |
| `rxsource` (alias `source`) | see below | select the slice's receive source (Flex / virtual-Kiwi) |
| `fixture` | `<sliceId> [A-H]` | disconnected-only test fixture: synthesize an owned slice through the normal slice-status path, optionally with a single radio `index_letter`, so `dumpTree` can assert UI without a radio |
| `clearfixture` | `<sliceId>` | remove a slice created by `fixture`; when the final fixture is removed, restores the pre-fixture disconnected model/max-slice state |

Ordinary `add`/`remove` requests report acceptance, not completion. An accepted
request can still be pending; re-poll `get slices` for authoritative ownership.
Explicit invalid `add` values are refused after the capacity pre-check with
the shared MHz wording (`"slice add requires a positive finite frequency in
MHz"`, or the `tune`-style range message). A RadioModel refusal returns
`"refused: radio did not accept slice creation"` or
`"refused: radio did not accept slice removal"`; this includes unsupported
backend operations and does not imply that a wire command was sent. The latter
replaces the earlier non-Flex `"not supported on this radio (no Flex command
plane)"` response, so scripts matching that text must update. Removal retains
`"refused: cannot remove the last slice"` and `"no slice with id <sliceId>"`
for the local last-slice and unknown-ID checks, respectively.

For a manual SQL band/profile-restore check, compare `get slice`'s
`squelch`/`squelchLevel` with `dumpTree`'s **RX applet → Squelch threshold**
and the VFO SQL control immediately after the transition. A radio-driven
Off → Manual transition must adopt the incoming threshold before refreshing
the controls (#5501). Use distinct thresholds on the two bands and retain
each checkpoint: a later mode change can conceal a stale slider by causing
another status update. In Auto, the slider is the margin, so it is not
expected to equal the radio's computed threshold. Passive command suppression
is covered by the socket-free `rx_applet_squelch_reconciliation_test`; a live
snapshot alone cannot prove that no command was sent.

A full SQL-on report after leaving Auto is adopted as current radio state,
even when its threshold matches an earlier Auto calculation. The report
does not identify whether it is a delayed echo or a restore. A later Off
acknowledgement supersedes it; neither passive report triggers a SQL write.
The socket-free regression pins both operator-driven and radio-driven Off
sequences. It does not establish their occurrence on particular firmware.

### `notch`

Manual notch filters — a Flex TNF, or the WDSP null that stands in for one on a
radio with no DSP of its own (HL2). All actions are RX/config; none keys the
transmitter.

Driven through `TnfModel`'s operator setters, so the intent reaches
`IRadioBackend`'s notch verbs and not just the model. Notch **ids are assigned
by the backend** — a Flex mints them in the radio, a host-DSP backend in this
process — so `add` cannot tell you the id it created. Re-poll `notch list`.

```json
→ {"cmd":"notch","action":"list"}
← {"ok":true,"notch":"list","enabled":true,"maxNotchFilters":1024,
   "minWidthHz":50,"hasDepth":false,"notches":[]}

→ {"cmd":"notch","action":"add","value":"7.041"}
← {"ok":true,"notch":"add","freqMhz":7.041,"notches":[{"id":1,"freqMhz":7.041,"widthHz":100,…}]}

→ {"cmd":"notch","action":"set","value":"1 width=200"}
← {"ok":true,"notch":"set","id":1,"notches":[{"id":1,"freqMhz":7.041,"widthHz":200,…}]}
```

| `action` | `value` | effect |
|---|---|---|
| `list` | — | every notch the model holds, plus the radio's declared `maxNotchFilters`, `minWidthHz` and `hasDepth`. **Report the capabilities alongside the list deliberately:** an empty list on a radio that cannot notch is indistinguishable from a notch that was placed and silently dropped, and only `maxNotchFilters` tells the two apart |
| `add` | `<freqMhz> [widthHz]` | place a notch at an absolute RF frequency. The width comes from the model's create default, and a Flex assigns its own regardless — so a width passed here is validated and echoed as `requestedWidthHz`, NOT honoured. The width in `notches` is the one the notch actually got; use `set … width=` to resize. Async on Flex (the radio assigns the id) — re-poll `list` |
| `set` | `<id> [freq=<mhz>] [width=<hz>] [depth=<1-3>]` | move, resize, or re-depth an existing notch. Each key is applied as its own delta, in the order given — the seam accepts a combined centre+width delta but no caller builds one yet, so a two-key call costs two filter-mask rebuilds. `depth` is Flex-only — a WDSP notch is a full null, and `hasDepth` in `list` says which you have |
| `remove` | `<id>` | remove a notch. Removal is optimistic in the model, so `list` reflects it immediately |
| `enable` | `0` / `1` | the global notch bypass (`tnf_enabled` on a Flex). Individual notches keep their own state underneath |

**Proving a notch actually works, not just that it was accepted.** `list` shows
model state, which is populated optimistically — it will happily report a notch
that never reached the DSP. To prove the null exists, park a notch on a real
carrier and measure through the audio path: `capture_audio` with the notch
disabled, then enabled, and compare. On a host-DSP backend also check the
**width** you read back against `minWidthHz`: WDSP widens a too-narrow notch
without reporting it, so a notch can be real, audible, and four times wider than
the one drawn on screen.

### `gps`

Inject a disconnected-only GPS report through `RadioModel::applyGpsChanges`,
the same typed-delta path used by live `FlexBackend` status. This is safe for
deterministic dashboard and model testing: it is refused while connected and
never sends a radio command.

```json
→ {"cmd":"gps","action":"fixture","value":"6000"}
← {"ok":true,"gps":"fixture","profile":"6000","snapshot":{"status":"Locked","latitude":"N 34 13.464",…}}

→ {"cmd":"gps","action":"fixture","value":"8000"}
← {"ok":true,"gps":"fixture","profile":"8000","snapshot":{"status":"Locked","latitude":"34.224400000","ntpServerAddress":"192.0.2.80",…}}

→ {"cmd":"gps","action":"fixfixture","value":"TIME_ONLY"}
← {"ok":true,"gps":"fixfixture","snapshot":{"fixState":"TIME_ONLY","positionValid":false,…}}

→ {"cmd":"gps","action":"clearfixture"}
← {"ok":true,"gps":"clearfixture"}
```

Both profiles use the public Mount Wilson Observatory location so screenshots
are safe to share. The `6000` profile exercises the hemisphere/degrees/decimal-
minutes form seen from a FLEX-6700 GPSDO. The `8000` profile exercises decimal
degrees and the `track` (course-over-ground) field captured from FLEX-8600
firmware 4.2.18, plus the reserved TEST-NET-1 address `192.0.2.80` for testing
the 8000-series NTP tip. Use `get gps` or `dumpTree` after injecting to assert
model or widget state. Both location profiles initialize fix state to Unknown,
matching firmware without the field. `gps fixfixture <3D|2D|TIME_ONLY|NO_FIX|UNKNOWN>`
injects only the normalized fix-state field, preserving receiver status,
coordinates and oscillator lock. It never establishes position validity or lock.
`clearfixture` clears fix state, position validity, source, UTC date and the location report.
These fixtures prove presentation and propagation, not physical GPS acquisition.
Run `python3 tools/automation_gps_fix_probe.py --socket <socket> --output <directory>`
against an isolated disconnected app with the default UTC, 24-hour clock and
seconds visible. The probe checks all five states in the AetherGPS readout,
independent lock/time/position validity, clock advancement and recovery after
a lost fix. It saves screenshots and JSON evidence and clears the fixture.

#### `slice rxsource`
Selects the receive source for a slice through the same virtual-Kiwi path as
the GUI RX antenna menus. The source selector is not a static list: it resolves
against the operator's saved Kiwi receiver profiles by configured name, display
name, profile id, virtual antenna token, or endpoint. Use `flex`, `none`, or
`clear` to return the slice to Flex audio.

```json
→ {"cmd":"slice","action":"rxsource","value":"7 K4JK"}
← {"ok":true,"slice":"rxsource","id":7,"source":"kiwi",
   "profileName":"K4JK","requested":true}

→ {"cmd":"slice","action":"rxsource","value":"7 flex"}
← {"ok":true,"slice":"rxsource","id":7,"source":"flex","requested":true}
```

### `close`
Close the target's **top-level window**. Resolves `target` like `grab`, then
closes `target->window()` — so a child control closes its dialog. This reaches
the custom frameless title-bar close (a clickable `QLabel`, accessibleName
*Close window*) that `invoke … click` can't target, and works for any window.

```json
→ {"cmd":"close","target":"Theme actions"}
← {"ok":true,"target":"Theme actions","class":"ThemeEditorDialog",
   "title":"Theme Editor — Default Dark","deferred":true}
```

`deferred:true`: the close runs on the next main-loop turn (a `closeEvent` may
pop a confirm dialog), so re-read `dumpTree` to confirm the window is gone.

### `drag` (alias `mouse`)
Synthesize a `press → move → release` gesture so a resize grip or slider handle
is provable end-to-end, not just via seed + read-back.

```json
→ {"cmd":"drag","target":"QSizeGrip","value":"140 90"}
← {"ok":true,"target":"QSizeGrip","class":"QSizeGrip","dx":140,"dy":90}
```

`value` is `"<dx> <dy>"` in pixels from the widget centre. Global coordinates are
computed once from the press point (a `QSizeGrip` moves as the window resizes, so
re-mapping mid-drag would overshoot) — a `140 90` grip drag grows the window by
exactly 140×90.

### `dragAt`
Synthesize a drag from an exact target-local point. Optional modifiers are a
comma- or plus-separated combination of `control`, `meta`, `shift`, and `alt`
(`cmd`/`command` and `option` are accepted aliases). This reaches custom-widget
gestures whose behavior depends on both position and a held modifier. As with
`clickAt`, the drag is refused when the target or an ancestor is marked as a
TX-keying control unless transmit automation is explicitly enabled.

```json
→ {"cmd":"dragAt","target":"SpectrumWidget","value":"1564 100 0 300 meta"}
← {"ok":true,"target":"SpectrumWidget","class":"SpectrumWidget",
   "x":1564,"y":100,"dx":0,"dy":300,"modifiers":268435456}
```

`drag` remains the backward-compatible one-shot form. It now enforces the same
disabled-control, TX-keying, and `AETHER_AUTOMATION_TX_MAX_POWER` pointer rails
as `clickAt`; it cannot be used to bypass those guards.

### `gesture`
Keep a real left-button gesture open across multiple main-loop requests. This is
the phaseful counterpart to atomic [`drag`](#drag-alias-mouse), intended for
testing behavior such as a delayed model/radio update arriving while
`QAbstractSlider::isSliderDown()` is genuinely true.

```json
→ {"cmd":"gesture","action":"begin","target":"RF power"}
← {"ok":true,"active":true,"sliderDown":true,"value":50,"leaseMs":60000}

→ {"cmd":"gesture","action":"move","value":"0 -30"}
← {"ok":true,"active":true,"sliderDown":true,"dx":0,"dy":-30}

→ {"cmd":"gesture","action":"end"}
← {"ok":true,"active":false,"target":"RF power","dx":0,"dy":-30}
```

Phases:

- `begin <target> [x y]` presses at the widget center, or at optional local
  coordinates. Only one phaseful gesture may exist in the app at once.
- `move <dx> <dy>` sends a move at fixed-base offsets from the original press.
- `status` is read-only and reports `active`, ownership, offsets, and
  `sliderDown`/`value` for a slider.
- `end [dx dy]` optionally moves to a final offset, then releases.
- `cancel` releases at the current offset.

The owning bridge connection must remain open between phases. The typed MCP
`gesture` tool does this automatically while ordinary tools keep using separate
connections, which is what lets an independent `invoke`, `dump_tree`, or delayed
app event interleave. Raw clients must reuse one socket themselves.

Safety is fail-closed: auth and observe-only checks apply to every phase; begin
uses the same disabled-control, TX-keying, and power-ceiling rails as pointer
clicks. End, cancel, malformed continuation, target destruction, client
disconnect, bridge stop, or 60 seconds without a move all synthesize the release
and clear ownership.

### `hover`
Synthesize a pointer **hover** over a widget (no button pressed, unlike `drag`)
so hover-driven UI is provable end-to-end. The bare form fires a `QEnterEvent`
plus a no-button `QMouseMove` at the widget centre; the `leave` form fires a
`QEvent::Leave` so a driver can watch a fade-after-exit timer.

```json
→ {"cmd":"hover","target":"Forward power gauge"}
← {"ok":true,"target":"Forward power gauge","class":"QWidget","action":"enter","x":1572,"y":993}
→ {"cmd":"hover","target":"Forward power gauge","action":"leave"}
← {"ok":true,"target":"Forward power gauge","class":"QWidget","action":"leave", ...}
```

Used to prove the TX meter mouse-over value readout: the SWR / forward-power /
ALC / mic-level / compression `HGauge`s pop a `DragValuePopup` badge (the same
one the sliders flash) showing the live numeric value while hovered, which fades
`DragValuePopup::kDefaultLingerMs` (450 ms) after the pointer leaves.

**At most one badge is visible app-wide.** Entering a second gauge closes the
first one's badge, so a traverse across the stacked TX meters can never leave
two overlapping. A driver asserting the hand-off should `hover` the second
gauge and check the first's badge within that 450 ms window — a `leave` on the
first is *not* required, and waiting out the linger between hovers proves
nothing.

Grab the badge with `grab DragValuePopup`. Widget resolution ranks visible and
enabled matches ahead of hidden ones, and the hand-off above guarantees at most
one badge is visible, so the name resolves to whichever gauge's badge is
actually on screen — no per-instance disambiguation needed.

`grab` on the *gauge* does not help: `grab` ends in `QWidget::grab()`, which
renders only that widget's own subtree, and the badge is a separate top-level
`Qt::ToolTip` window anchored 16 px *above* the gauge rect — so the capture
comes back as a bare bar. To assert *which* badge is up and where, read the
`DragValuePopup` nodes out of `dumpTree` (each carries `visible` plus
geometry). The badge is itself a window, so per the `dumpTree` section above it
appears exactly **once, as a root**, never nested under the gauge that owns it.
Walk `roots` to find it; do not look for it under `TxApplet`.

An injected hover holds the badge until an explicit `hover <target> leave`:
the recovery watchdog that bounds a dropped physical leave is gated on the real
cursor position, and `hover` does not move the cursor, so a driver's badge is
never torn down underneath it by a live meter frame.

### `tooltip`
Force-show a widget's native Qt tooltip, using the widget's current
`toolTip()` text unless an override string is supplied. This is for screenshots
and assertions where injected hover should prove the target state but the
platform does not run Qt's built-in tooltip timer under automation.

```text
→ {"cmd":"tooltip","target":"E"}
← {"ok":true,"target":"E","class":"QToolButton",
   "text":"Slice E (global slot 5)","grabHint":"QTipLabel", ...}
→ tooltip E Screenshot override text
← {"ok":true,"target":"E","text":"Screenshot override text", ...}
→ {"cmd":"grab","target":"QTipLabel","path":"/tmp/slice-tooltip.png"}
← {"ok":true,"class":"QTipLabel","path":"/tmp/slice-tooltip.png", ...}
```

Use `{"cmd":"tooltip","target":"E","action":"hide"}` to dismiss it.

Item views keep their tips on the items, not the widget, so the form above
answers `target has no tooltip` when the table has no widget-level tip. The
cell form sends the same help event at one cell's rectangle, to the view's viewport, which is what a
real hover does:

```text
→ tooltip networkDiagnosticsTciClients cell 0 0
← {"ok":true,"target":"networkDiagnosticsTciClients","class":"QTableWidget",
   "row":0,"col":0,"text":"Your own label for this client (saved locally, keyed by IP)",
   "accepted":true,"grabHint":"QTipLabel", ...}
→ {"cmd":"tooltip","target":"networkDiagnosticsTciClients","action":"cell","value":"0 0"}
```

The row is scrolled into view first; the help event targets the visible part
of the cell, including when the cell is wider than the viewport. A cell whose
`Qt::ToolTipRole` is empty
answers `cell has no tooltip`; a row or column the view hides (a search
filter, `setColumnHidden`) answers
`cell is not visible (hidden or outside viewport)`; a target that is not a
`QAbstractItemView` answers `target is not an item view`; the text form with anything other than exactly `<row> <col>`
after `cell` answers `tooltip cell takes exactly <row> <col>` (an override
that literally starts with "cell" goes through the JSON `value` field, as
for `hide`). This reserves `cell` as a keyword in the text form; existing
widget tooltip overrides otherwise keep their behavior. A model reset or view
replacement during scrolling answers `cell changed while scrolling`.
Rows address the first level below the view's current root, as with `cell`.

### `cell`
Read one item-view cell as data — no hover, no timing. Works for any
`QAbstractItemView` (`QTableWidget`, `QTreeWidget`, `QListWidget`, model
views) because it reads the model's roles rather than `QTableWidget::item()`.
`toolTip` is the item's `Qt::ToolTipRole`, the same text a hover would raise,
so a per-cell tip is assertable in one round trip. `cell` is a pure read and
is allowed in observe-only mode; the `tooltip ... cell` form is not.

```text
→ cell networkDiagnosticsTciClients 0 1
← {"ok":true,"target":"networkDiagnosticsTciClients","class":"QTableWidget",
   "row":0,"col":1,"text":"127.0.0.1:56564","toolTip":"","accessibleText":"",
   "selected":false,"rows":1,"cols":7}
→ {"cmd":"cell","target":"networkDiagnosticsTciClients","value":"0 1"}
```

`rows`/`cols` report the model's extent under the view's current root, and
indices address that same level. With the default root these are top-level
rows; descendants below the displayed root's first level are not addressable.
Sorted/proxy views use their displayed model's row order.

Both cell forms share these errors: `view has no model`,
`cell needs integer row and column indices` (missing, extra, noninteger, or
overflowing operands), `row N out of range [0,R)`,
`column N out of range [0,C)`, `cell has no valid model index`, and
`target is not an item view`. A missing target answers
`widget or window not found`; the bare `cell` command without a target
answers `cell requires a target item view`. Hidden views can be read with
`cell`, but `tooltip` refuses them as `refused: '<target>' is not visible`.

### `scrollTo` (alias `ensureVisible`)
Scroll the target's nearest `QScrollArea` ancestor so the widget sits in the
viewport. Widgets parked below the fold of a scroll area receive **no paint
events at all** until scrolled into view (macOS clips paint delivery to the
exposed area), so a driver must bring them on screen before measuring,
hovering, or grabbing live content — e.g. the Aetherial strip's waveform
panel at the bottom of the strip's scroll column.

```json
→ {"cmd":"scrollTo","target":"stripWaveformScope"}
← {"ok":true,"target":"stripWaveformScope","class":"WaveformWidget",
   "scrollArea":"QScrollArea","vScroll":812,"hScroll":0,"inViewport":true}
```

`vScroll`/`hScroll` echo the resulting scrollbar positions and `inViewport`
confirms the widget's rect now intersects the viewport — assert on it before
trusting a follow-up measurement.

Related targeting change: when several widgets match a class, accessibleName,
or objectName target, resolution now prefers a **visible** match (every scroll
area owns hidden `QScrollBar`s next to the visible one; the strip owns a
hidden TX scope next to the visible RX one). Hidden widgets remain addressable
when they're the only match, so hidden-container grabs keep working.

### `showMenu` (alias `openMenu`)
Pop a `QToolButton`/`QPushButton` drop-down menu. The show is posted onto the GUI
event loop with the owning window raised + activated first — showing the native
popup from inside the socket-read callback, or while the app is backgrounded,
re-enters Cocoa and segfaults. Returns `deferred:true`; `dumpTree` to read the
opened menu. A button with no menu returns an error.

```json
→ {"cmd":"showMenu","target":"Theme actions"}
← {"ok":true,"target":"Theme actions","class":"QPushButton","deferred":true}
```

### `contextMenu`
Trigger a widget's **custom right-click context menu** — the kind built on demand
in a `customContextMenuRequested` handler (`Qt::CustomContextMenu`) or an
overridden `contextMenuEvent` (`Qt::DefaultContextMenu`), which `showMenu` can't
reach because it only follows `QToolButton`/`QPushButton::menu()`. We synthesize a
`QContextMenuEvent` at the widget center (or an optional `x y` local offset) and
route it through the widget's `event()`, so Qt dispatches by the widget's context
policy automatically — `CustomContextMenu` emits `customContextMenuRequested`,
`DefaultContextMenu` calls the overridden `contextMenuEvent`. Like `showMenu`, the
trigger is posted onto the GUI event loop with the owning window raised first (the
handler pops a `QMenu` that runs its own event loop). Returns `deferred:true`;
`dumpTree` to read the opened menu, then `invoke` an item by text/path.

```json
→ {"cmd":"contextMenu","target":"CrossNeedleMeterWidget"}
← {"ok":true,"target":"CrossNeedleMeterWidget","class":"CrossNeedleMeterWidget","x":40,"y":12,"deferred":true}

→ {"cmd":"contextMenu","target":"CrossNeedleMeterWidget","value":"40 12"}
← {"ok":true,"target":"CrossNeedleMeterWidget","class":"CrossNeedleMeterWidget","x":40,"y":12,"deferred":true}
```

### `rightClick`
Trigger a widget path that handles right-clicks directly in `mousePressEvent`,
rather than through Qt's `contextMenuEvent`/`customContextMenuRequested` policy.
The panadapter's `SpectrumWidget` menu is the main use case: it is position
sensitive and built from a real right-button press, so [`contextMenu`](#contextmenu)
cannot reach it.

```json
→ {"cmd":"rightClick","target":"Panadapter spectrum display"}
← {"ok":true,"target":"Panadapter spectrum display","class":"SpectrumWidget",
   "x":939,"y":735,"deferred":true}

→ {"cmd":"rightClick","target":"Panadapter spectrum display","value":"940 730"}
← {"ok":true,"target":"Panadapter spectrum display","class":"SpectrumWidget",
   "x":940,"y":730,"deferred":true}
```

The verb posts a right-button `MouseButtonPress` onto the GUI event loop with the
owning window raised, then returns immediately. Follow with `dumpTree` to inspect
the visible `QMenu`, and `invoke <menu item text> trigger` to choose an action.

Section-title rows (a disabled `QWidgetAction` + `QLabel`, the app's idiom for
menu headers since `QMenu::addSection` text doesn't render under the app styling)
serialize with `"type":"header"` and the label's text, so titles are assertable
instead of blank rows.

### `text`
Full plain text of one `QTextEdit` / `QPlainTextEdit` view (alias `getText`). Read-only; refused in
observe-only mode like every non-allow-listed verb is — except that `text` *is* allow-listed, since it
sets nothing and keys nothing.

```json
→ {"cmd":"text","target":"cwDecodeText"}
← {"ok":true,"target":"cwDecodeText","class":"QPlainTextEdit",
   "length":5102,"lines":48,"text":"CQ CQ DE ..."}
```

- `dump_tree` carries only a 2048-character prefix of these views (see the `value` table above; the
  node also carries `valueTruncated: true` when cut); this verb returns the whole document, so a
  transcript assertion is not truncated. The response is unbounded — a long console goes into one
  JSON line; whether it should take a newest-`n`/`path` form like `log tail` / `grab` is an open
  design question.
- `lines` counts lines as the pane shows them: a trailing newline ends the last line rather than
  starting another.
- `length` is UTF-16 code units (`QString::size()`), not Unicode code points: a driver comparing it
  to Python's `len(resp["text"])` will disagree on any document containing astral characters
  (emoji in a chat or cluster pane is the realistic case).
- A non-text target answers `not a text view: <target> (<class>)`.
- The view is read through its `plainText` property (Qt's `QTextEdit`/`QPlainTextEdit` both export it),
  so `QTextBrowser` and read-only views are covered; `QLineEdit` has no such property and keeps its
  echo-mode `<hidden>` guard.

### `hitTest`
Read-only Qt hit-test probe for overlay/input-mask regressions. The point is
target-local; omit `x y` to test the target center. `childAt` is the target's
child owner at that local point, while `widgetAt` is Qt's global topmost widget
owner at the same screen point.

```json
→ {"cmd":"hitTest","target":"SpectrumWidget","value":"80 80"}
← {"ok":true,"target":"SpectrumWidget","x":80,"y":80,
   "childAt":{"class":"VfoWidget",...},
   "widgetAt":{"class":"VfoWidget",...}}
```

### `clickAt`
Synthesize a real left-click (`press`→`release`) at a **point** rather than at a
named widget. This is the escape hatch for when `invoke`/name matching can't reach
the control you want — most commonly because several widgets share the same
`accessibleName` (every side-panel tile's close button is `containerClose`, its
float toggle `containerFloatToggle`, etc.), so `invoke` can only ever hit the
**first** match. `dumpTree` reports widget `geometry` in **global (screen)**
coordinates, so clicking the centre of a tile's dumpTree rect clicks exactly that
tile's control.

Two forms:
- **`clickAt <x> <y>`** — `x y` are **global** screen coordinates. The bridge
  clicks whatever `QApplication::widgetAt(x, y)` resolves (the topmost widget at
  that point).
- **`clickAt <target> <x> <y>`** — `x y` are **local** to `<target>` (like
  `hitTest`); the point must lie inside the target's rect, and the click is
  routed to the deepest `childAt` that point.

The click is **TX-guarded** like `invoke`, but stricter: the guard walks the
**whole ancestor chain** of the widget under the point (Qt propagates an
unaccepted press to parents, so a click on a passive child of a keying control
must be refused too) and is refused unless `AETHER_AUTOMATION_ALLOW_TX=1` — a
coordinate click is never a hole around the keying gate. Clicks on a TX setpoint
(`markTxSetpoint()`: the RF/Tune power sliders, the per-band power edits) are
refused while `AETHER_AUTOMATION_TX_MAX_POWER` is armed (a groove click can't be
clamped — use `invoke … setValue`, which is). A disabled
widget under the point is refused (`"disabled":true`), same as `invoke`.

Delivery is deferred one main-loop turn (`"deferred":true`), so any popup/dialog
it raises runs on a clean stack; follow with `dumpTree`/`grab` to read the
result. Because the reply is sent **before** delivery, anything already queued
(a relayout, a pan re-center) can change what that pixel means by the time the
press lands — re-`dumpTree` right before `clickAt` and don't interleave other
mutating verbs in between.

In the reply, `localX`/`localY` are local to the widget the click was **routed
to** (`clicked`) — the deepest child — not to the named `<target>`, so for the
target-local form they generally differ from the `x y` you sent.

```json
→ {"cmd":"clickAt","x":1420,"y":210}          // global point (or "value":"1420 210")
← {"ok":true,"clicked":{"class":"QPushButton","accessibleName":"containerClose",…},
   "globalX":1420,"globalY":210,"localX":7,"localY":6,"deferred":true}

→ {"cmd":"clickAt","target":"AppletPanel","value":"12 34"}   // point local to a widget
← {"ok":true,"clicked":{"class":"…"},"globalX":1318,"globalY":97,
   "localX":5,"localY":3,"deferred":true}     // local to `clicked`, not to AppletPanel
```

The JSON `x`/`y` fields must both be present and JSON-numeric; a missing or
string-typed coordinate is rejected rather than coerced to 0 (which would click
the screen edge).

Recipe — close a **specific** side-panel tile (not just the first `containerClose`):
read the target tile's `containerClose` rect from `dumpTree`, compute its centre in
global coordinates, and `clickAt` that point.

### `doubleClick`
Double-click a **named** widget. Two `clickAt` calls are not a substitute: Qt does
not promote a pair of synthetic press/release sequences into a double-click, so a
widget that overrides `mouseDoubleClickEvent` — the VFO DIG offset inline editor,
the TX filter cut readouts — never hears one. The delivered sequence is Qt's own
(`Press` → `Release` → `DblClick` → `Release`; the window system sends the
`DblClick` *instead of* the second press).

`x y` are **local** to `<target>` and optional — omitted, the widget's rect centre
is used, which is the point a person would hit. Guards, TX refusals and deferred
delivery are inherited wholesale from [`clickAt`](#clickat), which does the actual
delivery.

```json
→ {"cmd":"doubleClick","target":"txFilterHighCut"}          // centre of the widget
← {"ok":true,"clicked":{"class":"ScrollableLabel",…},"deferred":true}

→ {"cmd":"doubleClick","target":"txFilterHighCut","x":10,"y":12}   // target-local point
← {"ok":true,"clicked":{"class":"ScrollableLabel",…},"deferred":true}
```

Aliases: `doubleclick`, `dblClick`.

### `doubleClickAt`
The double-click twin of [`clickAt`](#clickat), with the same two forms and the
same overload rule (a numeric first token means the global form):

- **`doubleClickAt <x> <y>`** — `x y` are **global** screen coordinates.
- **`doubleClickAt <target> <x> <y>`** — `x y` are **local** to `<target>`.

```json
→ {"cmd":"doubleClickAt","x":1420,"y":210}                        // global point
→ {"cmd":"doubleClickAt","target":"AppletPanel","x":12,"y":34}    // target-local point
→ {"cmd":"doubleClickAt","target":"AppletPanel","value":"12 34"}  // equivalent
```

As with `clickAt`, the JSON `x`/`y` fields must both be present and JSON-numeric;
a missing or string-typed coordinate is rejected rather than coerced to 0. An
explicit `value` wins over `x`/`y`. The same normalization applies to every alias
spelling (`doubleclickat`, `dblClickAt`) and to `doubleClick`'s optional
coordinates, so `bridge_command` reaches all three request forms identically.

Aliases: `doubleclickat`, `dblClickAt`.

### `menu`
Enumerate or pop a **menu-bar** menu. On macOS the native menu bar reparents its
menus to top-level `QMenu`s, so `dumpTree` finds them but `menuBar()->actions()`
is empty — this verb walks the real menu set either way.

```json
→ {"cmd":"menu","action":"list"}
← {"ok":true,"menus":[{"title":"View","actions":[
     {"text":"Default Dark","checkable":true,"checked":true,"enabled":true}, …]}, …]}

→ {"cmd":"menu","action":"open","value":"Settings"}
← {"ok":true,"menu":"open","title":"Settings"}
```

`menu open <name>` pops the menu (non-blocking `popup()`, so it can't deadlock the
socket handler); follow with `dumpTree` to read it and `invoke <label> trigger` to
choose an item. To drive a menu item whose menu is **closed**, you don't even need
`menu open` — `invoke "<label>" trigger` resolves a menu-bar `QAction` anywhere,
opening dialogs (AetherControl…, Network…, Radio Setup…) headlessly.

### `resize`
Resize a top-level window so the panadapter `x_pixels` (== `SpectrumWidget` width)
reaches a realistic value for headless render-size fidelity. Without a `target`,
the main window is resized. `full`/`default` → 1920×1080.

```json
→ {"cmd":"resize","value":"1600 900"}
← {"ok":true,"requested":{"w":1600,"h":900},"actual":{"w":1600,"h":900},"spectrumWidth":1340}
```

Returns `spectrumWidth` (the panadapter width that becomes `x_pixels` after the
~300 ms `dimensionsChanged` debounce re-pushes it to the radio). It resizes the
**window**, not `x_pixels` directly, so the local FFT decoder and the radio stay
in sync.

### `window`
Drive a top-level window's state. `resize` only ever sets explicit geometry, so an
un-maximize was previously unprovable; `window restore` does it, and `dumpTree`
carries `windowState` (`normal`/`maximized`/`minimized`/`fullscreen`) on every
window node so the result is assertable (#3918). Without a `target`, the main
window is used.

```json
→ {"cmd":"window","action":"maximize"}
← {"ok":true,"action":"maximize","windowState":"maximized","geometry":{"w":1400,"h":800}}
```

| `action` | aliases | effect |
|---|---|---|
| `maximize` | `max` | `showMaximized()` |
| `restore` | `normal`, `unmaximize` | `showNormal()` (un-maximize / un-fullscreen) |
| `minimize` | `min` | `showMinimized()` |
| `fullscreen` | `full` | `showFullScreen()` |

State changes are synchronous (no nested event loop), so the reply's
`windowState` is authoritative. `resize` and `window` share window-target
resolution (`topLevelWindowForTarget`): a child `target` resolves to its
`window()`.

Replies also include `screenName`, `screenDpr`, `screenRefreshRate`, and
`screenAvailableGeometry` (logical coordinates). Use these to verify the
intended monitor and scale before a render benchmark. Geometry can settle
after the action; re-query once the window has settled before sampling.

### `shortcut`
Fire a registered `ShortcutManager` action by id — the **exact** path a MIDI
controller mapping takes (`fireShortcut` → `action(id)->handler()` in
`MainWindow_Controllers.cpp`). Many actions carry no default key sequence **and**
no menu entry — Band Zoom, Segment Zoom, and every MIDI-only trigger — so they're
otherwise unreachable by `invoke` (no widget), a key event (no `QKeySequence`), or
`menu` (no menu item). This verb drives them directly. The id is the shortcut's
registration id (as in the Configure Shortcuts list / MIDI mapping short id), e.g.
`band_zoom`, `segment_zoom`, `split_toggle`, `filter_widen`.

```json
→ {"cmd":"shortcut","target":"band_zoom"}
← {"ok":true,"shortcut":"band_zoom","fired":true}
```

(JSON form: the id rides the `target` field; a `target` present alongside other
fields wins.) The handler runs synchronously on the GUI thread. An unknown id
replies `{"ok":false,"error":"unknown shortcut action id: …"}`.

**`fired:true` means the handler ran, not that anything happened.** Handlers
validate their own preconditions exactly like a physical MIDI press — no radio
connection, no active slice, or no resolvable pan is a silent no-op. Assert
effects through `get`/`dumpTree` (e.g. `get pans` for the zoom actions), not
from the reply.

**Momentary key actions can't be fired by id.** `ptt_hold` and the CW
straight-key/paddle ids appear in the Configure Shortcuts list but register
null handlers on purpose — they're driven by the app-level event filter, which
needs key **release** edges. The bridge replies with a distinct
`event-filter-driven` error for these, not `unknown id`.

**TX-safety:** actions registered as transmit-keying (`keysTx` at their
`registerAction` site — `mox_toggle`, `tune_toggle`, `two_tone_tune`,
`atu_start`, `ptt_hold`, and the CW key ids) are refused unless
`AETHER_AUTOMATION_ALLOW_TX=1`, mirroring the [`invoke`](#invoke) /
[`key`](#key) TX guard. The gate reads the registration flag — one source of
truth, no bridge-side id list to drift. RX-only actions (the zoom shortcuts
included) need no flag.

Actions that set transmit drive without keying (`setsTxDrive`, declared with
`transmitDrive()` in the control-action registry: `rf_power_up` and
`rf_power_down`) need no TX permission (#5851). While
`AETHER_AUTOMATION_TX_MAX_POWER` is armed they are refused, up and down alike,
as is a `keyevent` press of their key: a step's size is unknown to the bridge.
The operator's own keyboard is never gated.

### `midi`
Inject one MIDI Control Change value through the same learned VFO Tune Knob
relative decoder used by physical controllers. This focused automation surface
does not create or persist a binding and is RX-only.

```json
→ {"cmd":"midi","action":"cc","value":"65"}
← {"ok":true,"midi":"cc","value":65,"paramId":"rx.tuneKnob","accepted":true}
```

Bare form: `midi cc 65`. Use `get slice active` before and after the injection
to assert that center-64 values 65 and 63 move exactly one configured tuning
step in opposite directions. The controller manager coalesces events for 20 ms,
so callers should wait briefly before reading the resulting slice frequency.

### `pan`
Panadapter lifecycle — create or tear down a pan regardless of how it was opened.

```json
→ {"cmd":"pan","action":"add"}
← {"ok":true,"pan":"add","requested":true,"panCountBefore":1}

→ {"cmd":"pan","action":"close","value":"1"}
← {"ok":true,"pan":"close","requested":true,
   "closed":[{"panId":"0x40000001","waterfallId":"0x42000001","resolved":true,"requested":true}]}
```

| `action` | `value` | effect |
|---|---|---|
| `create` (alias `add`) | — | request a new panadapter through the backend's declared lifecycle control. |
| `center` | `<mhz>` | recenter the active pan — the band-change lever (a plain `tune` only moves the slice and clamps to the pan's RF range, #292). **MHz, not Hz**: the [four refusals listed under `tune`](#tune) apply here too, with `pan center` in the message. Optimistic receive controls also clamp to a declared pan-centre range, where present; confirmed receive controls retain backend validation. The low edge of the display stays at or above 0 Hz. Without a declared range, an unguarded out-of-range centre can still be stored and advertised over TCI (`dds:`) even though the radio rejects it. |
| `range` | `<panId\|index\|active> <center MHz> <width MHz>` | request an atomic native center/width change through the normal model geometry path. Re-poll radio-reported geometry; admission is not confirmation. |
| `close` (alias `remove`) | `<panId>` (`0x…`) / `<index>` (panIndex) / `active` / `all` | request removal of owned pan(s). Flex requests cleanup of the original paired waterfall too. A single target preserves the last pan; `all` allows requesting its removal but never overrides a native refusal or foreign ownership. |

Replies describe request admission, not observed completion — re-poll `get pans`.
Creation correlates the returned ID with the original session's new owned pan;
its waterfall may appear later. Unknown outcomes are not automatically retried.
Each close entry reports `requested`; the compatibility field `closed` names the
request list, not confirmed removals. An aggregate `ok:true` means at least one
close request was dispatched, so inspect every entry after a partial refusal.
A refused entry also carries `reason`: `transmitting` (the pan hosts the TX
slice while keyed, on a backend that refuses that close, such as the HL2),
`not-owned`, `remove-not-supported`, `inventory-uncertain`,
`not-connected`, `stale-session`, `no-such-pan`, `pan-replaced`, or
`backend-refused` (declined after the model's up-front checks: by the
backend, or by the model's own re-check once `panAboutToRemove` has run).
A single-target close of the last pan is refused for the whole request with
`refused: cannot close the last panadapter`, not as an entry `reason`.

```json
→ {"cmd":"pan","action":"close","value":"all"}
← {"ok":true,"pan":"close","requested":true,
   "closed":[{"panId":"0x40000000","resolved":true,"requested":true},
             {"panId":"0x40000001","resolved":true,"requested":false,"reason":"transmitting"}]}
```
Every `pan` action is RX/config only; none keys the transmitter.

Floating and docking use the production pan title-bar control rather than a
radio lifecycle command. Target its stable object name through the pan scope;
the same toggle works in both states:

```json
→ {"cmd":"invoke","target":"pan 1/panFloatToggle","action":"click"}
← {"ok":true,"target":"pan 1/panFloatToggle","action":"click"}
```

Re-poll `layout get` and assert `floatingCount` / `dockedCount` after each
transition. The control's accessible name also changes between
`Pop out panadapter` and `Dock panadapter` for semantic snapshots.

### `layout`
Drive the panadapter **splitter layout** directly, decoupled from how many
panadapters the radio has granted.

```json
→ {"cmd":"layout","action":"rearrange","value":"2v"}
← {"ok":true,"layout":"rearrange","requested":"2v","applied":true,
   "fellBack":false,"effectiveLayout":"2v","settlesNextTurn":true,
   "panCount":2,"dockedCount":2,"floatingCount":0,"savedLayout":"1"}

→ {"cmd":"layout","action":"get"}
← {"ok":true,"layout":"get","requested":"","applied":false,
   "panCount":1,"dockedCount":1,"floatingCount":0,"savedLayout":"1"}
```

| `action` | `value` | effect |
|---|---|---|
| `rearrange` | layout id (`1`/`2v`/`2h`/`2h1`/`12h`/`3v`/`2x2`/`4v`/`3h2`/`2x3`/`4h3`/`2x4`) | rebuild the splitter for that id via the production `PanadapterStack::rearrangeLayout`, exercising the full teardown/reparent/GPU-surface path on whatever pans exist. |
| `get` | — | report the saved `PanadapterLayout` + live pan/docked/floating counts without changing anything. |

Why it exists: on a shared radio, MultiFlex caps how many panadapters a client
can open, so the add-2nd-pan resize path (the #4091 crash) can be unreachable
from the bridge. `layout rearrange` forces the splitter machinery to run
regardless. It is a **transient exerciser** — it does *not* persist
`PanadapterLayout`. RX/config only; never keys TX.

Honesty of the reply: an **unknown id is rejected** (`ok:false`) rather than
silently building the trivial fallback; an id needing **more applets than
exist** runs the production vertical-stack fallback and reports
`fellBack:true` + `effectiveLayout:"vstack"` — a test that meant to exercise a
*nested* layout (the #4091 reparent path) must assert `fellBack:false`, or the
green result proves nothing. Geometry **settles on the next event-loop turn**
(`settlesNextTurn:true` — ex-floating pans re-show and sizes equalize
deferred), so don't pipeline `get rhi`/`grab` in the same write; re-poll after.

### `scale`
Report — and optionally persist — the UI scale factor, so scale-dependent
rendering bugs (fractional `QT_SCALE_FACTOR`, e.g. #4091) are reproducible and
assertable.

```json
→ {"cmd":"scale"}
← {"ok":true,"scale":true,"qtScaleFactorEnv":"0.85",
   "uiScalePercentSaved":85,"primaryScreenDpr":2.0}

→ {"cmd":"scale","value":"85"}
← {"ok":true,"scale":true,"qtScaleFactorEnv":null,"uiScalePercentSaved":100,
   "primaryScreenDpr":2.0,"uiScalePercentSet":85,"appliesOnNextLaunch":true}
```

Bare `scale` reports only. `scale <pct>` (one of `75|85|100|110|125|150|175|200`,
matching the **View → UI Scale** menu) persists `UiScalePercent`. Because
`QT_SCALE_FACTOR` must be set before `QApplication` (see `main.cpp`), a scale
change **only applies on the next launch** — this verb never mutates the running
process. To actually run under a fractional scale in one shot, launch with the
env directly: `QT_SCALE_FACTOR=0.85 AETHER_AUTOMATION=1 …`. Pair with `get rhi`
to assert the resulting swapchain dimensions. Never keys TX.

Note: the running session's **View → UI Scale menu checkmark is built once at
startup and will not reflect a bridge write** — the persisted value is applied
(and the menu re-seeded) on the next launch.

### `panmessage`
Manual test hook for panadapter overlay popup messages. This is UI-only: it
does not send radio commands and never keys the transmitter.

```json
→ {"cmd":"panmessage","action":"add","target":"0","id":"kiwi",
   "title":"Waiting for KiwiSDR receiver slot",
   "detail":"Receiver channels are full; AetherSDR will reconnect automatically.",
   "timeoutMs":0}
← {"ok":true,"panmessage":"add","target":"0","id":"kiwi","accepted":true,
   "messages":[{"id":"kiwi","title":"Waiting for KiwiSDR receiver slot",...}]}

→ {"cmd":"panmessage","action":"add","target":"0","id":"tx","timeoutMs":2500,
   "tone":"warning",
   "title":"Transmit disabled",
   "detail":"Transmit is disabled because this panadapter is displaying a KiwiSDR receiver."}
← {"ok":true,"panmessage":"add","target":"0","id":"tx","accepted":true,...}

→ {"cmd":"panmessage","action":"list","target":"0"}
← {"ok":true,"panmessage":"list",
   "messages":[{"id":"tx","remainingMs":1840,"countdown":"2s","tone":"warning",...}]}

→ {"cmd":"panmessage","action":"remove","target":"0","id":"kiwi"}
← {"ok":true,"panmessage":"remove","removed":true,...}
```

Bare-line forms are accepted for quick screenshot setup. For `add`, an optional
`tone=info|warning` may follow `<timeoutMs>`, and the text after that is split
at the first `|` into title and detail:

```text
panmessage add 0 kiwi 0 Waiting for KiwiSDR receiver slot|Receiver channels are full; AetherSDR will reconnect automatically.
panmessage add 0 tx 2500 tone=warning Transmit disabled|Transmit is disabled because this panadapter is displaying a KiwiSDR receiver.
panmessage list 0
panmessage remove 0 kiwi
panmessage clear 0
```

Targets are a `panIndex` from `dumpTree`, `active`, a `SpectrumWidget`
`objectName`, or a radio pan id (`0x...`). Use `grab pan-visible <index>` to
capture the operator-visible stack, including the close buttons.

Messages with `timeoutMs > 0` render a small countdown badge on the card and
report the same value in the `countdown` snapshot field.

> ⚠️ **This verb shares the production overlay.** The same overlay carries
> owner-managed cards — the KiwiSDR `kiwi.connection` status card and the
> `interlock.active` "Transmit disabled" warning. Consequences for tests:
> - `panmessage clear` deletes **live** status cards too. Their producers only
>   re-post on the next state transition, so a quiet pan can be left with no
>   disconnected/interlock indicator until something changes. Prefer
>   `panmessage remove <id>` scoped to an id your test created.
> - `add` can upsert those production ids directly (e.g. forge a
>   `Transmit disabled` card, or overwrite `kiwi.connection`), indistinguishable
>   from the real path. Namespace injected ids (e.g. a `test.` prefix) so a
>   teardown `clear`/`remove` can't touch operator-facing status.

### `connect` / `disconnect`
Connect through the same dialog and model path as the visible **Connect to
Radio** workflow. Requests are scheduled onto the next Qt event-loop turn so
the bridge does not run modal connection-conflict UI inside the local-socket
read callback.

```json
→ {"cmd":"connect","action":"list"}
← {"ok":true,"count":1,"radios":[{"serial":"1234-5678","model":"FLEX-8600",
   "address":"192.168.1.50","port":4992,"status":"Available"}]}

→ {"cmd":"connect","action":"show"}
← {"ok":true,"connect":"show","requested":true,"deferred":true,"wasVisible":false}

→ {"cmd":"connect","action":"local","value":"serial 1234-5678"}
← {"ok":true,"connect":"local","selector":"serial","serial":"1234-5678",
   "requested":true,"deferred":true}

→ {"cmd":"connect","action":"ip","value":"10.0.0.25"}
← {"ok":true,"connect":"ip","target":"10.0.0.25","requested":true,"deferred":true}

→ {"cmd":"connect","action":"wait","value":30000}
← {"ok":true,"connected":true,"elapsedMs":4210,"radio":{"connected":true,...}}

→ {"cmd":"disconnect"}
← {"ok":true,"disconnect":true,"requested":true,"deferred":true}
```

For an IC-705, IC-7300MK2 or IC-9700 with **Enter standby on Disconnect** enabled in the connection dialog, `disconnect` follows the same standby checks as the visible Disconnect action. The bridge response acknowledges scheduling. Read the radio's connection state and the UI status message for the outcome. **Wake Icom on connect** is independent of standby.

Bare-line forms are also accepted:

```text
connect list
connect profiles
connect profile stations <station-id>
connect profile operators <operator-id>
connect show
connect hide
connect local first
connect local serial 1234-5678
connect ip 10.0.0.25
connect ip 192.168.1.21 hl2
connect wait 30000
disconnect
```

`connect profiles` returns the credential-free, versioned connection workspace: saved locations and
their connection paths, operator audio/layout preferences, account labels and
references, and the selected IDs. The API retains the `stations` collection name
for compatibility with saved documents; the UI calls these **Locations**.
It never contains passwords or refresh tokens.
It is available in Observe-only mode. `connect profile stations|operators <id>`
persists a selection, including while a radio is live. Location selection does
not connect or change audio. Explicitly switching operators recalls the saved
computer audio/layout preferences, without changing radio-owned state, and is refused while transmitting. This mutation is refused
in Observe-only mode. Profile creation and editing are exercised through the
normal `connectionProfileEditor` widgets with `invoke`. In an Observe-only session the
`connect profiles` reply shows every email and user name field as `[REDACTED]`.

`connect show` and `connect hide` idempotently show/raise or hide the
modeless **Connect to Radio** dialog for visual debugging; they do not toggle,
so `connect show` is safe when the dialog is already open. `connect local first`
captures the first currently discovered local radio's serial before scheduling
the request, so the response and deferred connect target stay consistent.
`connect local serial <serial>` selects by discovery serial. `connect ip
<host-or-ip> [flex|hl2|anan|icom|rtl]` uses the manual **Connect by IP** probe path; if the
probe finds a radio, the panel emits its normal `connectRequested` signal and
`MainWindow` performs the standard Multi-Flex/client-slot checks before
`RadioModel` connects.

The optional radio type selects which wire protocol to probe, matching the
dialog's **Radio type** dropdown: `flex` opens the TCP/4992 command plane, `hl2`
sends a directed HPSDR Protocol 1 discovery datagram to the UDP port saved with
that address, or UDP/1024 when none is saved, `anan` sends a directed Protocol 2
discovery datagram to UDP/1024, and `icom` uses the CI-V backend. `rtl` connects to an
`rtl_tcp` server at the port and sample rate last used with that address, or port
1234 at 1 MS/s; it is refused by a build without the RTL-SDR backend. They are disjoint — a Hermes-Lite 2 never answers the
Flex probe and vice versa — so an address is only reached with the right type.
A directed HL2 probe is the only way to reach a Hermes-Lite 2 that discovery
broadcasts cannot see (VPN, routed subnet), and it is bounded at ~600 ms.

For a headless Icom login with a fresh profile (`AETHER_SETTINGS_DIR`), set
`AETHER_ICOM_USERNAME` and `AETHER_ICOM_PASSWORD` in the app's environment.
Keep passwords out of bridge commands because the app logs those commands.

An existing user name takes precedence over `AETHER_ICOM_USERNAME`. An entered
password or a keychain credential bound to the selected connection takes
precedence over `AETHER_ICOM_PASSWORD`, even while the keychain read is pending.
For a connection without a bound credential, AetherSDR uses a matching legacy
password if already loaded, then the environment, then a legacy keychain lookup
if applicable. AetherSDR never saves the environment password to the keychain
or reuses it as a cached legacy password.

**Omit the type and discovery decides.** If the address appears in `connect
list`, that entry's `family` is used, so `connect ip <addr>` reaches an HL2
without the caller having to know it is one. Only an address nothing has
advertised falls back to the connect dialog's current selection — which is what
every pre-existing `connect ip <addr>` script relied on, and still does for
routed/off-subnet radios. The response carries both `"family"` (the type
actually used, or `"dialog"` when it was left to the selector) and
`"familySource"`: `"argument"`, `"discovery"` or `"dialog"`. Read
`familySource`, not `family` — `"family":"flex"` alone cannot tell a resolved
answer from a default.

**An explicit type always wins, including against discovery** — it is you saying you know
what is at that address, which is the whole point of being able to pass it. When the two
disagree the reply carries `"discoveryFamily"` (present whenever discovery had an opinion
at all), so a caller that wants strictness compares it against `"family"` and decides for
itself, while a caller working around a wrong discovery entry still gets through. The
mismatch is also logged.

<a id="connectstate"></a>
**`radio.connectState`** — `"idle"`, `"connecting"` or `"connected"`. The
`connected` bool is unchanged and existing scripts need no edit; this is a third
value beside it, because the bool cannot express the middle state. A caller that
issues `connect ip` and then reads `connected: false` gets the same answer
whether the connect is still working or nothing is happening at all, which is
the whole of #5413 item 3.

It is derived from the same model lifecycle as `connect wait`'s `phase`
below — set when RadioModel starts a connection attempt (for example, in
`connectToRadio()`), cleared when it lands, fails or is abandoned. `connected` wins whenever the link is up,
whatever order the underlying edges arrive in.

The field describes the model's current attempt, not every part of an accepted
connect command: address probing before `connectToRadio()` may still report
`idle`. Retry backoff after a failed attempt also reports `idle`; the flag is
re-armed when the retry starts. An `idle` reading therefore does not by itself
prove that the deferred command has failed or that no retry is scheduled.

This is the polling form of what `connect wait` blocks for: use `wait` when you
can hold a request open, and `assert_state` / `wait_for` on
`radio.connectState` when you cannot.

`connect wait <timeout_ms>` holds that request's response until the radio
connects, the connect fails, or the timeout expires — the preferred unattended
"request then assert" flow.

A reply that is not `connected` carries `"phase"`: `"connecting"` means an
attempt is still in flight and waiting again is the right move; `"idle"` means
no model attempt is currently active, including the probing and retry-backoff
windows described above. **This matters on the HL2**, which queues a connect
behind its DSP open and re-drives it later, so
a wait can legitimately expire on a connect that then succeeds. A connect that
fails outright returns immediately with the backend's own message instead of
running out the clock.

Because every connect verb answers `{"ok":true,"deferred":true}` before its real
work runs, a failure afterwards used to be visible only in the log. The wait
reply now also carries `"lastError"` and `"lastErrorAgeMs"` — the last deferred
connect/disconnect failure and how long ago it happened. It is **scoped to the current
attempt**: a connect that lands retires it, and so does scheduling a fresh one, so its
presence means this attempt has a failure behind it rather than "something went wrong at
some point since the process started". A failed `disconnect` is recorded there too, but
never completes an in-flight `connect wait` — its message belongs to the disconnect.

### `streams`
Radio-side display-stream inventory + leak detector (#3856). `get pans` can never
show a radio-side leak — the client tears down its own view on the radio's
`removed` echo, so it always looks clean. This verb reports two **independent
radio-authoritative** views, plus a reset:

**`streams` — Layer A (VITA-49 UDP truth).** Streams the radio is *still
transmitting* for an id the client no longer owns: a stream we once registered
and let go of that keeps arriving (e.g. a panafall closed without `display
panafall remove`, on firmware that keeps streaming — the #268 class).

```json
→ {"cmd":"streams"}
← {"ok":true,"scope":"udp",
   "registeredPanStreams":["0x40000000"],
   "registeredWfStreams":["0x42000000"],
   "orphanStreams":[{"streamId":"0x42000001","kind":"waterfall","packets":214,"age_ms":48}],
   "orphanCount":1}
```
An orphan whose `packets` climbs across reads with small `age_ms` is a **live
leak**; one that stops growing was a brief in-flight tail. (Keyed off
*ever-registered ∧ not-now-registered*, so it stays detectable after `pan close
all` and never mis-flags a freshly-created stream's registration lag.)

**`streams radio` — Layer B (status-bookkeeping truth).** The radio's full
display-object set (every pan + waterfall it reports, accumulated from status and
pruned on `removed`), classified `ours` / `foreign` / `orphan`, with **leaked
waterfalls** = those whose parent panadapter no longer exists. This catches the
resource-level lingering Layer A *can't* see — a waterfall the radio keeps
allocated but no longer streams (the #3843 case on firmware that stops the UDP on
pan-removal).

```json
→ {"cmd":"streams","action":"radio"}
← {"ok":true,"scope":"radio",
   "pans":[{"panId":"0x40000000","clientHandle":"0x5a3","ownership":"ours"}],
   "waterfalls":[
     {"waterfallId":"0x42000000","clientHandle":"0x5a3","ownership":"ours","parentPanId":"0x40000000","parentMissing":false},
     {"waterfallId":"0x42000001","clientHandle":"0x5a3","ownership":"orphan","parentPanId":"0x40000001","parentMissing":true}],
   "radioPanCount":1,"radioWaterfallCount":2,
   "orphanPanCount":0,"orphanWaterfallCount":1,"foreignPanCount":0,"foreignWaterfallCount":0,
   "leakedWaterfalls":["0x42000001"],"leakCount":1}
```

**`streams reset`** — clear the Layer-A orphan tally to re-baseline a before/after
measurement.

| `action` | layer | effect |
|---|---|---|
| — (default) | A | UDP-orphan inventory: registered streams + orphan streams (`streamId`, `kind`, `packets`, `age_ms`) |
| `radio` (alias `inventory`) | B | radio-authoritative display-object set: pans + waterfalls classified ours/foreign/orphan, plus `leakedWaterfalls` |
| `resync` (alias `refresh`) | B | re-subscribe (`sub pan all`) to force the radio to re-dump every display object, then re-poll `streams radio` |
| `reset` | A | clear the orphan tally |

**`streams resync`** closes the one gap Layer B can't see on its own: a waterfall
the radio keeps allocated as a resource but no longer streams, *and* whose
client-side view was already torn down (so both layers looked clean). It
re-subscribes so the radio re-dumps its present-tense set; the response is just a
trigger — re-poll `streams radio` after it settles to read the refreshed
inventory.

```json
→ {"cmd":"streams","action":"resync"}
← {"ok":true,"scope":"radio","resync":"requested",
   "hint":"re-poll 'streams radio' after ~500ms for the refreshed set"}
```

The `~500ms` is a **best-effort hint, not a contract** — the re-dump is async; if
`streams radio` still looks stale, poll again. Returns
`not connected — cannot resync display inventory` with no radio.

None of the `streams` actions keys the transmitter. In **Observe only** mode,
the default Layer-A inventory and `radio`/`inventory` reads remain available;
`reset`, `resync`, and `refresh` are blocked. `reset` changes the local orphan
tally, while `resync`/`refresh` send the `sub pan all` subscription command to
the radio.

### `devices`
External-device diagnostics and bounded lifecycle control. `devices list`
reports the available diagnostic names; `devices ulanzi` probes the exact
macOS HID match used by the Ulanzi backend and joins that inventory with the
backend's access and system-event suppression state. The inventory is limited
to devices selected by the production VID/PID dictionary.

```json
→ {"cmd":"devices","action":"ulanzi"}
← {"ok":true,"diagnostic":"ulanzi","platform":"macos","supported":true,
   "enabled":true,
   "productionMatch":{"vendorId":65521,"productId":130},
   "matchedCount":1,
   "matchedDevices":[{"product":"Ulanzi Dial","vendorId":65521,
                      "productId":130,"primaryUsagePage":1,
                      "primaryUsage":6}],
   "inventoryAvailable":true,"accessMode":"shared",
   "exclusiveOpenStatus":"notPrivileged","sharedOpenStatus":"success",
   "systemEventsSuppressed":true,"suppressionStatus":"active",
   "previousMappingPreserved":true,"eventSystemClientRetained":true,
   "connected":true,"deviceName":"Ulanzi Dial"}
```

`matchedCount` is the number of devices currently inside the production match
dictionary; `matchedDevices` exposes the selected devices' identity and primary
usage for audit. `inventoryAvailable` describes the temporary read-only
inventory query, while `exclusiveOpen*`, `sharedOpen*`, and `accessMode`
describe the real backend's access attempts. If macOS rejects an exclusive
claim for the Bluetooth keyboard-class dial, the backend opens only the exact
matched device in shared mode and applies a device-scoped system key mapping.
`systemEventsSuppressed` and `suppressionStatus` report that state;
`previousMappingPreserved` and `eventSystemClientRetained` are the restoration
ownership guards.

`devices ulanzi-stop` restores the prior mapping and closes the backend;
`devices ulanzi-start` starts it again. These lifecycle actions are blocked in
Observe only mode. A successful stop reports `restorationStatus:"success"`,
`systemEventsSuppressed:false`, and `eventSystemClientRetained:false`.

The read-only diagnostic is available in **Observe only** mode; none of these
actions keys the transmitter.

On **Linux and Windows** the snapshot and the lifecycle actions answer
differently, because only the snapshot is macOS-specific:

- A bare `devices ulanzi` query returns `ok:false` with `supported:false` and
  an `error` naming what is available instead. Those backends have no
  `diagnostics()`, so the question cannot be answered here -- it is reported as
  a refusal rather than as a success carrying no data.
- `devices ulanzi-start` and `devices ulanzi-stop` **do** run on these
  platforms and return `ok:true` with `operation`, `enabled`, and `queued`.
  No `supported` field appears on a lifecycle reply: no snapshot was asked
  for, so there is nothing for it to describe.

`queued` is present on every platform and reports whether the call was posted
to another thread rather than run inline. It is `true` on Linux and Windows,
where the backend lives on the ExtControllers thread, so the reply is an
acknowledgement that the request was accepted -- not a statement that it has
completed. On macOS the backend stays on the main thread alongside the bridge
handler, so the call runs inline, `queued` is `false`, and the returned
snapshot reflects the state *after* it. A lifecycle request is refused with
`ok:false` and `queued:false` when the backend thread is absent or stopped.
A build without a concrete backend (for example Windows without HIDAPI) also
refuses lifecycle requests with `ok:false` and `supported:false`. A queued
acknowledgement does not guarantee delivery if the thread subsequently exits.

### `memprofile`
Cross-platform process and subsystem memory profiling for long-running leak
investigations. An instant snapshot combines the operating system's native
process counters with explicitly sized application buffers and lightweight
QObject lifecycle inventories:

```json
→ {"cmd":"memprofile","action":"snapshot"}
← {"ok":true,"schemaVersion":1,
   "process":{"residentMetric":"physicalFootprint","residentBytes":412876800,
              "privateBytes":355205120,"allocatorInUseBytes":287309824,
              "trackedSubsystemBytes":94781440,"unattributedResidentBytes":318095360},
   "subsystems":{
     "panadapter":{"trackedBytes":89128960,"estimatedGpuBytes":7549747,
                   "objectCount":143,"classes":{"SpectrumWidget":1},"details":{"panCount":1}},
     "audio":{"trackedBytes":65536,"objectCount":42},
     "radioModels":{"trackedBytes":0,"objectCount":71},
     "gui":{"trackedBytes":0,"objectCount":2610},
     "automation":{"trackedBytes":5586944,"objectCount":12}}}
```

`residentMetric` deliberately follows the number operators see in the native
task monitor: Working Set on Windows, physical footprint on macOS, and VmRSS on
Linux. `privateBytes`, allocator counters, virtual size, thread count, and
handle count appear where that OS exposes them. They are useful within one OS;
they are not byte-for-byte comparable across operating systems.

The sampler is bounded and off until explicitly started:

```text
memprofile start 5000 10000   # sample every 5 s, retain at most 10,000 points
memprofile status             # current snapshot + compact trend report
memprofile sample             # force an extra point now
memprofile report             # compact report, no raw points
memprofile samples            # compact report + retained raw points
memprofile stop               # final point + compact report
memprofile reset              # stop and release the retained series
```

JSON requests use `action` and, for `start`, `value: "<intervalMs>
<maxSamples>"`. The interval is bounded to 250–3,600,000 ms and retention to
2–10,000 samples so the profiler cannot become the leak. Five-second sampling
holds about 13.8 hours; use 30–60 seconds for multi-day runs.

Each byte/count trend reports `first`, `last`, `delta`, `min`, `max`, a linear
per-hour slope, and `rSquared`. `sustainedGrowth` is a triage heuristic only: at
least six samples over at least one minute, ≥4 MiB net byte growth, positive
slope, and R² ≥0.5. `growthSuspects` collects metrics meeting that bar;
`classCountGrowth` shows retained or released QObject classes by subsystem.
Correlate the two:

- rising `subsystem.panadapter.trackedBytes` identifies retained waterfall/3DSS
  buffers;
- a growing `SpectrumWidget`/panadapter class count identifies lifecycle leaks;
- rising process resident/private bytes with flat tracked subsystems points to
  an uninstrumented native, allocator, Qt, driver, or GPU allocation;
- a positive slope with low R² is usually warm-up/cache/noise, not proof of a
  leak. Extend the run and reproduce the same slope before fixing anything.

Tracked subsystem bytes are deliberately honest lower bounds. They do not claim
to attribute every heap allocation, and GPU surface estimates are excluded from
resident attribution. GUI object counts include panadapter objects, so object
counts are scoped diagnostics and are not additive.

Use the companion driver for unattended runs; it writes the final report and
raw series atomically, records the bridge identity, and warns when the process
has the independent TX-automation rail armed (the soak never invokes TX):

```bash
python3 tools/memory_soak.py --duration 300 --interval 5 \
  --output /tmp/aethersdr-memory-5m.json
```

For a repeatable cross-band soak, the driver can also cycle the active slice
and panadapter through RX frequencies. The first frequency is applied
immediately, each change is marked in the bridge log, and the tune responses
are retained in the output JSON alongside the memory series:

```bash
python3 tools/memory_soak.py --duration 3600 --interval 5 \
  --tune-interval 600 \
  --tune-frequencies 3.573,7.074,14.074,21.074,28.074,50.313 \
  --output aethersdr-memory-1h.json
```

`tune` and `pan center` are RX/config-only bridge actions; this cycle never
keys the transmitter. A refused VFO lock or pan-center request is printed as a
failure and preserved in `tuneEvents` rather than being silently ignored.

The MCP server exposes the same surface as `memory_profile`.

### `txwaterfall`
Toggle **Show TX in Waterfall**, which lets keyed-up TX render FFT-derived rows
where spectrum frames are available. It is off by default. This display toggle
does **not** key the transmitter.

```json
→ {"cmd":"txwaterfall","value":"on"}
← {"ok":true,"txwaterfall":true,"note":"radio echoes status; re-read with get transmit showTxInWaterfall"}
```

Accepts `on`/`off` (also `1`/`0`, `true`/`false`, `enable`/`disable`). The radio
echoes the change asynchronously — re-read with `get transmit showTxInWaterfall`.

Where the backend declares the client the owner of the flag
(`RadioCapabilities::txWaterfallClientFlag`: the **Hermes-Lite 2 only**) there
is no radio-side display engine and no echo. The verb applies the flag at once
through `RadioModel::requestLocalShowTxInWaterfall`, remembers it per radio,
and the note says so:

```json
← {"ok":true,"txwaterfall":true,"note":"client-side flag on this radio, applied now; get transmit showTxInWaterfall reads it"}
```

Flex owns the flag in the radio. ANAN, Icom, RTL-SDR and the **demo simulator**
declare no owner: the verb refuses without writing or storing a value. A
`true` flag only says keyed rows are allowed: the demo,
ANAN and RTL-SDR cannot key, and on a Hermes-Lite 2 what those rows show while
keyed has not been measured.

### `get dax`
Read the centralized DAX RX channel-ownership table (#3305): which consumers
(`bridge` / `tci` / the decoders) hold each channel, the radio-side stream id, and
whether a `stream create` is in flight — plus each slice's `dax=` assignment.
This is the assertion surface for DAX/TCI lifecycle tests: storm regressions
(#4009), co-hold survival across a bridge or TCI teardown (#3363), and
grace-window stream removal, all without log-grepping.

```json
→ {"cmd":"get","model":"dax"}
← {"ok":true,"model":"dax",
   "channels":[{"channel":1,"streamId":"0x4000008","createPending":false,
                "holders":["bridge","tci"]}],
   "slices":[{"sliceId":0,"daxChannel":1}]}
```

A channel with holders, `streamId=0x0` and `createPending=true` is waiting
for creation. Only managed streams enter the 1.5 second removal grace period
after their final holder leaves. A passively observed stream can remain
listed indefinitely with no holders.

The response also includes `iqChannels` with `channel`, `streamId`, `sampleRate`,
`panId`, `active` and `createPending`. Compare `pcmBlocks` and `iqBlocks` across
reads to check receive activity. `deliveryDrops` counts queue drops across
subscribers. Without a receive endpoint the error is
`no DAX receive source available`.

### `get daxtx`

Read this client's DAX TX stream selection separately from the radio-global
DAX input flag in `get transmit` and from TX-slice/keying authority. The
snapshot is read-only on every backend; unsupported or disconnected sessions
report an unavailable state and explicit guard reasons.

```json
→ {"cmd":"get","model":"daxtx"}
← {"ok":true,"model":"daxtx","daxtx":{
     "available":true,"streamId":"0x84000000","clientHandle":"0x12345678",
     "txKnown":true,"uncertain":false,"owned":false,"ready":false,"pending":false,
     "state":"released","error":"","canTake":true,"canRelease":true,
     "takeReason":"","releaseReason":""}}

→ {"cmd":"get","model":"daxtx","property":"owned"}
← {"ok":true,"model":"daxtx","property":"owned","value":false}
```

Every field supports the same `property` narrowing, including booleans,
identity strings and reasons. Bare lines use `get daxtx [property]`; there is
no stream selector.

The reply also carries `txChain`, beside `daxtx` and not inside it (`daxtx` is
unchanged, and the `txChain` property returns the block alone). `txChain` is the
DAX TX chain's own verdict, the same block the Help → Slice Troubleshooting…
report carries as `audio_devices.tx_chain`. It answers "audio is being sent and there
is no RF" by naming the first stage that is missing:

| Stage | True when |
|---|---|
| `stream_created` | this client has a `dax_tx` stream |
| `stream_selected` | the radio reports that stream as this client's and selected |
| `dax_source_on` | while transmitting: the radio has reported `transmit dax=1`, or the active producer uses the low-latency route. WSPR and other producers holding the DAX source require the radio's flag even when the engine default is low latency. The detail identifies pending changes and missing radio status. In receive it is not judged (`judged` is false): TCI and AetherSDR's own sources set the flag at key-up, and a CAT, footswitch or MOX over uses it as it stands |
| `radio_transmitting` | the interlock reports transmit |
| `audio_reaching_radio` | since the last key-up (`feed.keyed_seq`), the most recent block on the DAX path went out (`feed.last_outcome` is `sent`), and the TCI layer has not dropped a frame after it for a reason other than `not_tx_client`. `last_outcome_seq` orders the two layers and the key-up; an outcome older than the key-up belongs to an earlier over and is not counted |

`first_missing` is the first stage that is false, `verdict` says it in a
sentence, and `foreign_owner` is the handle of another client that holds a
selected `dax_tx` stream, when there is one. The stream and key stages describe
the moment of the read. The counters run from app start, so the audio stage is
judged on the most recent engine outcome and the transmit owner's latest TCI drop
(`last_owner_drop` and `last_owner_drop_seq`) since the key-up. Traffic from other
clients leaves that owner's fault visible until newer engine output. Neither a good over earlier
in the session nor a block dropped in receive speaks for the over in progress.
It is not judged on age: one good block followed by silence still reads as
present until the next key-up.

When this client has no stream and another client holds the selected one, the
`stream_created` detail names that client instead of advising a new stream.

`feed` holds those counters: blocks in on the DAX path, packets sent
(FlexRadio), blocks handed to the host modulator (Hermes-Lite 2), and blocks
dropped inside the audio engine by reason (`wspr_active`, `rade_active`, `dax_tx_mode_off`, `tci_active`,
`stream_not_selected`, `no_tx_context`, `radio_not_transmitting`,
`mic_voice_active`, `input_rejected`). Final stream-permit refusals count packets
in `packets_dropped` and `dropped.packet_not_permitted`. Only whole input-block
refusals enter `blocks_dropped`. The snapshot includes
`blocks_dropped`, `last_drop`, `last_outcome` (`none`, `sent` or `dropped`),
`last_outcome_seq` and `keyed_seq` (stamped on the radio's rising transmit edge). `blocks_in` also counts audio AetherSDR sends on that path itself: the WSPR
beacon, the AX.25 modem, the voice keyer and TX Playback. `packets_sent`
means the packet left the audio engine: one refused at the very end of an over
is still counted. On Linux and macOS, AetherSDR checks the DAX bridge when
a block arrives and again when the audio engine handles it. If RAD2 owns audio
at either check, the block counts as `rade_active`. Otherwise, DAX TX mode off
at either check counts as `dax_tx_mode_off`. These drops are ordered by arrival.
A queued drop from before key-up still increments the totals but cannot set
the current verdict or replace a newer outcome. The engine's DAX TX mode is reported as
`audio_devices.dax_tx_mode` in the Slice Troubleshooting report. A `rade_active` drop does not set
`last_drop` or `last_outcome`: RAD2's own modem audio decides the over, so a
program left playing into the bridge does not fail it. A `tci_active` drop
(DAX audio while a TCI client has fed this over within the last 200 ms) is the
same: the TCI client's audio decides the over. `feed.tci` is the TCI layer's count
of frames that never got that far (`not_tx_client`, `tx_context_closed`,
`malformed`, with its own `last_outcome`: `none`, `forwarded` or `dropped`); it
is null only when the app has no TCI server object. A new drop reason is
logged once per episode under `aether.dax` or `aether.cat`, not once per block.

| Field | Meaning |
|---|---|
| `available` | The current session supports DAX TX stream ownership. |
| `streamId`, `clientHandle` | Current stream and confirmed client identity, as hex strings; zero means no confirmed identity. They are output only. |
| `txKnown`, `owned` | Whether selection is known, and whether the latest radio observation selects this client's stream. Read `owned` only with `txKnown` and `uncertain=false`. |
| `uncertain` | A request was interrupted or timed out without confirmation. The last observation is retained, but the applet shows **Unknown** until fresh radio status arrives. |
| `ready` | The distinct, revocable DAX audio permission. An owned stream can still have audio blocked after a timeout or uncertain operation. This grants no keying permission. |
| `pending` | Creation or a selection/yield request is awaiting completion. |
| `state` | `unavailable`, `no-stream`, `creating`, `unknown`, `released`, `taking`, `owned`, `releasing`, `refused`, or `timed-out`. |
| `error` | The latest refusal/timeout reason; it does not replace the last radio observation. |
| `canTake`, `canRelease` | Whether each explicit operation can currently be admitted. These are live guard verdicts, not a future reservation. |
| `takeReason`, `releaseReason` | The current reason an operation cannot be admitted, or an empty string. |

### `daxTx`

`daxTx take`, `daxTx release`, and `daxTx status` address only this client's
DAX TX stream. JSON uses `{"cmd":"daxTx","action":"take"}`; `daxtx` is a
verb alias. The typed MCP tool is `dax_tx` with the same action enum.

```json
→ {"cmd":"daxTx","action":"take"}
← {"ok":true,"action":"take","pending":true,
   "daxtx":{"state":"taking","txKnown":true,"owned":false,
            "ready":false,"pending":true, …}}
```

`ok:true` means the model admitted the request, including an idempotent
request whose desired state is already confirmed. It does **not** confirm
radio selection. Read `pending`, `state`, `error` and the radio-observed
`txKnown`/`owned` fields, then re-poll `get daxtx`; an accepted command reply
alone never changes the ownership indicator. A refused request returns
`ok:false`, its actual `error`, and the current `daxtx` snapshot.

Take may create this client's stream before requesting its selection.
Release yields only its confirmed local stream. The model refuses unsupported,
disconnected, foreign/unknown, busy, or profile-load-held operations. Take
also requires this client's confirmed TX slice. Only one ownership operation
can be pending; an identical request is idempotent and a conflicting request
is refused. No stream ID, raw command or status-injection parameter is accepted.

Neither action keys the radio, changes the global DAX input flag, moves the
TX slice, starts an audio producer, persists a selection, or resumes a failed
transmit request. Ownership is not taken on connect, status, mode change or
settings restore. The operator must initiate any later transmission separately.
`status` is allowed in observe-only mode; take/release require writable bridge
access but do not require `AETHER_AUTOMATION_ALLOW_TX` because they never key.

### `get txtimer`
Read the status-bar transmit timer's state. The timer sits just left of the
**PC Audio** button and runs **only** for operator-driven phone/data transmits
— MOX, local/hardware PTT, footswitch, VOX — and deliberately **not** for
TUNE/two-tone carriers, internal ATU tuning, TCI-hardware or DAX transmits
(external-app keying paths), **nor CW** (break-in/QSK toggles the interlock per
element, which would thrash a wall-clock timer). These exclusions are gated in
`RadioModel::operatorTransmitChanged`. It is hidden when idle; on unkey it
holds the final elapsed reading for 15 s, then fades out.

```json
→ {"cmd":"get","model":"txtimer"}
← {"ok":true,"model":"txtimer","visible":true,"running":true,"holding":false,
   "fading":false,"elapsedMs":4210,"text":"0:04","opacity":1.0}
```

Fields: `visible` (label shown at all), `running` (keyed, counting up),
`holding` (the 15 s post-unkey hold is armed), `fading` (fade-out animation in
flight), `elapsedMs` / `text` (live while running, frozen at unkey), `opacity`
(1.0 while shown/holding, ramps to 0 during fade). A trailing property narrows
it: `get txtimer running` → `{"value":true}`. Assertion shapes: after a 1 W
dummy-load MOX key, `running=true` + `elapsedMs` climbing; after unkey,
`running=false`, `holding=true`, `text` frozen; ~15 s later `fading=true` then
`visible=false`. A TUNE, two-tone, ATU, DAX, TCI, or CW transmit must leave
`visible=false` throughout.

### `get serial`
Read the serial PTT/CW port (**Radio Setup → Serial & Controllers**) as the
controller last reported it — not the saved Open request. Works with no radio
connected and never keys.

```json
→ {"cmd":"get","model":"serial"}
← {"ok":true,"model":"serial","available":true,"open":false,
   "device":"/dev/ttyUSB0","error":"Permission denied: Can't open /dev/ttyUSB0 (errno 13)",
   "errorCode":13,"failureKind":1,"group":"dialout","errorDialogVisible":true,
   "openRequested":false,"autoOpen":false}
```

Fields: `open` (the port is actually open), `device` (full system path of the
last open/close), `error` (summary of a failed open, or of a device lost while
open, which reads `<device> was disconnected: <OS error> (errno N)`; empty after
a successful open or normal close), `errorCode` (errno, or the Win32 error; 0
when not known), `failureKind` (0 none, 1 permission, 2 not found, 3 in use, 4
other), `group` (the group whose membership would grant access; set only for a
Linux permission failure where that is the remedy), `errorDialogVisible` (the
"Serial Port Open Failed" dialog, or "Serial Device Disconnected" after a loss,
is showing), `openRequested` (the session's `SerialPortOpen` request; a failed
open or a device loss withdraws it), `autoOpen` (the startup preference).
`available` is false in builds without Qt SerialPort. A trailing property
narrows it: `get serial open` → `{"value":false}`. To prove the failure path
without transmitting, select a port the user cannot open (or one that is not
present), run `invoke serialOpenButton click`, then assert `open=false`, `error`
non-empty and `errorDialogVisible=true`. Use `serialCloseButton` for the serial
PTT/CW **Close** control.

### `get titlebar`
Read the unified 52 px title bar — the single strip that owns the brand mark,
the radio tabs, the audio cluster, and the window controls on every platform.

```json
→ {"cmd":"get","model":"titlebar"}
← {"ok":true,"model":"titlebar","present":true,"height":52,"expectedHeight":52,
   "offsetInWindow":0,"screenRect":[103,40,1402,52],"minimalMode":false,
   "brand":{"wordmark":"AetherSDR","logoLoaded":true,"visible":true},
   "update":{"version":"","staged":"","visible":false},
   "radios":{"activeId":"DEMO-0001","width":291,"maximumWidth":16777215,
             "contentWidth":257,"overflowing":false,
             "popoverVisible":false,"pulseEnabled":true,
             "tabs":[{"id":"DEMO-0001","name":"Simulator (not on the air)",
                      "model":"FLEX-6600","status":"connected",
                      "statusLine":"FLEX-6600 · Connected · DEMO",
                      "transport":"127.0.0.1","active":true,"linkCarrier":true,
                      "screenRect":[233,48,257,36],
                      "accessibleName":"Radio Simulator (not on the air), Connected"}],
             "discovered":[…]},
   "audio":{"pcAudioEnabled":true,"pcAudioLocked":true,"lineoutMuted":false,
            "headphoneMuted":false,"masterVolume":100,"headphoneVolume":50,
            "masterText":"100","headphoneText":"50","sliderWidth":64},
   "chrome":{"frameless":false,"nativeCaption":true,
             "expandedClientArea":true,"qtVersion":"6.12.0",
             "captionButtons":{"style":"shared","close":{…},
                               "minimize":{…},"maximize":{…}}},
   "txTimer":{…}}
```

`offsetInWindow` is the distance from the top of the window to the top of the
bar and **must be 0** — anything else means something is reserving a strip above
the unified bar, which is the wasted top row this design exists to remove.
`chrome.nativeCaption` identifies a system-decorated window. With expanded
client-area support (Cocoa/Windows), Qt owns native window controls and the
shared fallback caption widgets report `visible:false`. The fallback style
is `shared`; Linux uses it when custom chrome is enabled. `qtVersion` is the
actual runtime version, not the build-machine SDK version.
`brand.rect` is `[x, y, width, height]` in title-bar coordinates.
`update.version` is the newer release the UPDATE badge announces (empty when
none, or when the operator skipped it); `update.staged` is the release
downloaded and ready to install, when the badge reads RESTART TO UPDATE
(empty otherwise); `update.visible` is false in minimal mode even when a
version is set.
On macOS, `chrome.nativeCaptionRect` is the union of visible native caption
buttons in window-content coordinates (empty outside Cocoa or in fullscreen).
With expanded chrome, check that the brand begins 16 logical pixels after the
native rectangle's right edge, unless a larger safe-area inset is required.
The native controls and brand should share the 52-pixel bar's vertical center.
`radios.linkPulse` (0–1, the heartbeat glow's current level — it swells on each
discovery beat and decays in ~850 ms), `radios.linkAlarm` (link lost: three
missed beats) and `radios.linkOverrideColor` (the colour speaking over the
active tab's status dot: amber while discovering, red on loss, empty when the
link is healthy) are the heartbeat as data — assert on these rather than on
the dot's pixels. `radios.linkQuality` / `radios.linkQualityColor` are the
network grade and resolved theme color (empty when off or disconnected), which the session's dot shows
only while the AT chip does;
`radios.adaptiveThrottle` (the throttle is armed for this client: ticked, or a
cap still in force after it was unticked, which lasts until disconnect; it
stays `true` with nothing connected) and `radios.adaptiveFpsCap` (0 = no cap
in force) drive the "AT" chip, and `radios.tabs[].throttleChip` says whether a
tab is actually showing it. `radios.discovered[].canRename` says whether the switcher
offers Rename… for that radio (client-owned nickname) or routes to Radio
Setup instead.
`radios.overflowing` reports whether the bounded tab viewport is
currently clipping configured shortcuts. The app supplies up to two recent radio
shortcuts plus independent workspace tabs. `radios.discovered` retains the full
saved/discovered drawer list; its `visibleInTabs` identifies current shortcuts.
`radios.tabs[].visible` is widget visibility (which can also change in minimal mode). `radios.tabs[].linkCarrier` identifies
the one tab carrying discovery/heartbeat state. `radios.tabs[].status` is one of `connected`, `available`,
`in use`, `saved`, `unavailable`, `sign-in required`, `connecting`, `disconnecting`, or `failed` — a lower-case,
untranslated token. `serial` identifies the hardware separately from the stable workspace tab `id`;
`location` names its saved Location. `canConnect`, `connectReason`, and `canCancel` describe connection
availability. `radios.contextMenuVisible` reports an open per-tab menu. `radios.reordering` is true during a tab reorder drag.
The `radios.tabs` array is in visual order; inspect it after `drag radioTab_<id> <dx> 0`, then restart
the same isolated settings profile and compare the order. A drag changes neither `activeId` nor the session.
`kind` distinguishes radio tabs from workspace tabs. AetherLab has `status: "workspace"`
and never carries the radio-link indicator.
The text the tab *renders* is sentence case and translated (`Connected`,
`Available`, `In use`, and `Link lost` while the link alarm is up), so
`statusLine` and `accessibleName` deliberately disagree with `status` on
casing; assert the token, not the prose. `statusLine` is the second line the tab actually renders —
`[model ·] status [· detail]`, with the model shown only when a nickname hides
it and the name (line one) never repeated. Assert against it rather than the
dot colour, since [status is never encoded by colour alone](a11y.md); the
tab's accessible description and tooltip prefix the name. Tabs are 36 px tall,
inset 8 px from the bar's top and bottom so they stay clear of the window's
resize band. `screenRect` (on the bar and on each tab) is `[x, y, w, h]` in
screen coordinates, so a driver can aim a real click at a control instead of
guessing from a screenshot. A trailing property narrows the reply:
`get titlebar height` → `{"value":52}`.

### `titlebar`
Drive the title bar's controls. Native-caption minimize/maximize/close actions
use QWidget window operations; they do **not** prove a native traffic-light
click, native hover menu, or Windows Snap Layouts. Those require native UI
testing on the target OS.

Open a tab's real context menu with `titlebar showRadioMenu <id>`, then use generic `invoke` on
`radioSwitcher_connect_<id>`, `radioSwitcher_disconnect_<id>`, `radioSwitcher_cancel_<id>`,
`radioSwitcher_rename_<id>`, `radioSwitcher_settings_<id>`, or `radioSwitcher_remove_<id>`.
Inspect enabled states and status tips before invoking. Opening a menu never activates its radio.
`radioSwitchConfirm` accepts a replacement; `radioSwitchRetry` and `radioSwitchReconnectPrevious`
exercise failure recovery. Rename uses `connectionProfileName` and the existing profile editor.

`titlebar showDiscovery` retains the searchable saved/discovered picker for inspection and restoration;
its menus use the same actions. The title-bar **⋯ More radios** opens this drawer.
`connectManuallyRow` opens Locations, preserving the browsed context. In the connection dialog, `connectionRadioRestoreTab`
restores a saved tab and `connectionBackToStation` returns from IP recovery to Locations.

```json
→ {"cmd":"titlebar","action":"selectRadio","target":"1234-5678-9012-3456"}
← {"ok":true,"action":"selectRadio","target":"1234-5678-9012-3456",
   "deferred":true,"titlebar":{…}}
```

| Action | Effect |
|---|---|
| `selectRadio <id>` | Clicks the visible tab matching its workspace ID (or hardware serial). Requests connect/switch; the active highlight follows successful connection. |
| `showRadioMenu <id>` | Opens the visible tab’s context menu without selecting or connecting it. |
| `showDiscovery` | Opens the searchable saved/discovered radio picker. |
| `minimize` / `maximize` / `close` | Activates the matching caption control. |

Every action is validated synchronously — an unknown action or a missing tab
still comes back `ok:false` — and then **runs on the next main-loop turn**
(`"deferred":true`), never inside the bridge's socket callback: a tab click can
raise the Connect window, `showDiscovery` builds a popup, and `close` runs the
window's `closeEvent` (#3646, the same rule as `invoke click` and `close`).
The echoed `titlebar` is therefore the state **before** the action; re-read
`get titlebar` (or `wait_for` a field) to confirm the result.

### `applet`
Drive the applet panel's layout. Floating, dock side and visibility are three
fields of one state, and every action routes through the same entry point the
title-bar icons use (`MainWindow::applyAppletPanelState`), so a passing call
proves the operator's own path rather than a parallel one.

```json
→ {"cmd":"applet","action":"dock","value":"left"}
← {"ok":true,"action":"dock","value":"left","deferred":true,
   "applet":{"present":true,"floating":false,"side":"right","visible":true,
             "geometry":{"x":1140,"y":83,"w":260,"h":773},
             "splitterIndex":1,"panIndex":0}}
→ {"cmd":"applet","action":"state"}
← {"ok":true,"action":"state",
   "applet":{"present":true,"floating":false,"side":"left","visible":true,
             "geometry":{"x":0,"y":83,"w":260,"h":773},
             "splitterIndex":0,"panIndex":1}}
```

Actions are validated synchronously and applied on the next main-loop turn
(`"deferred":true`) — floating creates and destroys a top-level window, which
must not happen inside the socket callback (#3646). The `applet` echoed with an
action is the state **before** it; follow with `applet state` to confirm.

| Action | Effect |
|---|---|
| `dock <left\|right>` | Docks the panel to that wall and shows it, un-floating first if needed. |
| `float <on\|off>` | Floats the panel into its own window, or docks it back to its last wall. |
| `show` / `hide` | Shows or hides the panel. `hide` always docks first — see below. |
| `state` | Read-only; returns the snapshot with no side effects. |

Two combinations are deliberately not representable, because both strand the
panel where no title-bar click can recover it:

- **Floating and hidden.** An empty float window has no affordance to bring the
  contents back. `float on` always shows; `hide` always docks first.
- **Docked, visible, but off-wall.** `dock` sets side and visibility together
  rather than letting a caller set one and leave the other stale.

`geometry` and `splitterIndex`/`panIndex` are what prove the panel actually
landed where the flags claim — `splitterIndex < panIndex` is the left dock.
Assert on those, not just on `side`, or a zero-width panel reads as a pass.

### `tci`
In-process TCI **client** simulator. Connects to this app's own TCI server
over loopback and offers two profiles after draining the init burst through
`ready;`:

- Default/WSJT-X: sends `audio_samplerate:48000;` + `audio_start:0;` and counts
  binary RX-audio frames.
- SDC: sends `iq_samplerate:96000;`, `audio_samplerate:24000;`, and
  `iq_start:0;`, then separately counts type-0 IQ frames. This reproduces the
  CW-skimmer initialization path and proves the DAX IQ stream is live.

Removes the external-WebSocket dependency for TCI/DAX lifecycle testing.
Requires the TCI server to be running (toggle via `invoke tciEnable click` if
needed).

A payload that sets drive (`drive:<trx>,<value>` or `tune_drive:<trx>,<value>`)
needs no TX permission (#5851). While `AETHER_AUTOMATION_TX_MAX_POWER` is armed,
a SET above the ceiling (or one whose value cannot be read as `trx,power`) is
refused; at or below it, it is sent. The read forms (`drive:0;`) stay open.
External TCI clients are not affected.

```json
→ {"cmd":"tci","action":"start"}            // optional value = port
← {"ok":true,"action":"start","profile":"wsjtx","port":50001}

→ {"cmd":"tci","action":"start","value":"sdc"} // optional: "sdc 50001"
← {"ok":true,"action":"start","profile":"sdc","port":50001}

→ {"cmd":"tci","action":"status"}
← {"ok":true,"running":true,"connected":true,"ready":true,"profile":"sdc",
   "iqStarted":true,"iqFrames":412,"binaryFrames":412,"binaryBytes":3375104,
   "textMessages":37,"msSinceLastFrame":18}

→ {"cmd":"tci","action":"send","value":"split_enable:0,false;vfo:0,1,14076000;"}
← {"ok":true,"action":"send",
   "command":"split_enable:0,false;vfo:0,1,14076000;","traceSeq":17}

→ {"cmd":"tci","action":"trace","value":"status 50"}
← {"ok":true,"capturing":true,"count":19,"lastSeq":19,
   "entries":[
     {"seq":16,"elapsedMs":43,"direction":"client->server",
      "text":"split_enable:0,false;"},
     {"seq":17,"elapsedMs":43,"direction":"client->server",
      "text":"vfo:0,1,14076000;"},
     {"seq":18,"elapsedMs":51,"direction":"server->client",
      "text":"split_enable:0,false;"}
   ]}

→ {"cmd":"tci","action":"routes"}
← {"ok":true,"contractVersion":1,"routeOwner":"external",
   "splitRequested":false,"rxSliceId":4,"txSliceId":7,"ownsRoute":false,
   "routeTransitionInFlight":false,"pendingRoutes":[],
   "ptt":{"owned":false,"requestedOn":false,"confirmedOn":false,
          "unkeySettling":false,
          "requestCount":84,"onRequestCount":42,"offRequestCount":42,
          "acceptedOnCount":42,"confirmedOnCount":41,
          "confirmationTimeoutCount":1,"lastRequestedOn":true,
          "unkeySettleCount":6,"suppressedRekeyCount":2,
          "unkeySettleTimeoutCount":0,
          "lastRequestAgeMs":1270,"lastAcceptedAgeMs":1268,
          "lastConfirmedAgeMs":16243,"lastOutcome":"confirmation-timeout",
          "lastOutcomeAgeMs":20},
   "lastDisconnect":{"contractVersion":1,"ageMs":520,
      "closeCode":1006,"socketState":0,
      "socketError":1,"socketErrorString":"The remote host closed the connection",
      "connectionAgeMs":2577940,"lastTextRxAgeMs":53,"lastTextTxAgeMs":28,
      "lastSocketErrorAgeMs":0,"lastRxCommand":"trx","lastTxCommand":"trx",
      "ptt":{"owned":true,"requestedOn":false,"confirmedOn":true,
             "unkeySettling":true,"generation":141,
             "lastOutcome":"icom-unkey-transient-keyed"}},
   "endpoints":[
     {"trx":0,"sliceId":4,"panId":"0x40000000","frequencyHz":14074000,"tx":false},
     {"trx":1,"sliceId":7,"panId":"0x40000001","frequencyHz":14076000,"tx":true}
   ]}

→ {"cmd":"tci","action":"stop","value":"abrupt"}   // omit value for graceful audio_stop + close
← {"ok":true,"action":"stop","abrupt":true,"binaryFrames":412, …}
```

The same commands have bare forms:

```text
tci send split_enable:0,false;vfo:0,1,14076000;
tci trace start
tci trace status 50
tci trace stop
tci trace clear
tci trace export /tmp/tci-trace.json
tci routes
```

Use `tci monitor` to diagnose a TCI client connected to AetherSDR's WebSocket
listener. It captures admitted incoming commands and outgoing text accepted
by the WebSocket, including the initial handshake and replies to one peer.
The capture starts only on request. Each entry has a sequence number,
monotonic elapsed time, direction and the peer's address and port. The listener
capture has its own buffer alongside the simulator's `tci trace`.

```text
tci monitor start
tci monitor status 50
tci monitor stop
tci monitor export /tmp/tci-monitor.json
tci monitor clear
```

The listener keeps the most recent 512 commands, including up to 1,024 UTF-16
code units per command plus its terminator. A shortened command includes
`"truncated":true`. `stop` keeps the captured entries available for export.
Closing the bridge, rotating its token or switching it to observe-only mode
clears the listener capture. Exports contain peer addresses and protocol text.
On Linux and macOS the export uses owner-only file permissions.

The `ptt` counters and ages are payload-free and remain available without TCI
wire tracing. If `onRequestCount` advances but `acceptedOnCount` does not, the
request stopped in TCI routing or transmit preflight. If both advance but
`confirmedOnCount` does not and `confirmationTimeoutCount` advances, TCI handed
the request to the radio path but radio-authoritative keyed state never returned.
Read that snapshot beside `civ incident`: together they distinguish WebSocket
ingress, TCI routing, CI-V scheduling, the serial data pipe, the RS-BA1 lease,
and broad UDP/socket loss.

`txAudio` in the same snapshot counts TX audio frames from TCI clients:
`frames_in`, `frames_forwarded` to the audio engine, and `dropped` by reason
(`not_tx_client`: the sender does not hold transmit, which includes a refused
key-up; `tx_context_closed`; `malformed`), with `last_drop`. The same counts
are `feed.tci` in [`get daxtx`](#get-daxtx)'s `txChain`, beside what the audio
engine then did with the forwarded frames. A client whose audio shows only as
`not_tx_client` never reached the radio. Every forwarded frame is one
`blocks_in` there, including one dropped as `wspr_active` while the built-in
WSPR beacon is sending.

For Icom, `unkeySettleCount` counts the bounded TCI presentation barriers used
after an owned unkey. A growing `suppressedRekeyCount` means delayed CI-V
readback briefly said the radio was still keyed; AetherSDR kept that truth in
the model/UI while withholding the transient TCI re-key. If no accepted CI-V
PTT-off readback arrives within 500 ms, `unkeySettleTimeoutCount` advances,
ownership is retained, and `trx:true` is published again. The optimistic local
unkey edge never counts as radio confirmation.

`lastDisconnect` survives after `clientCount` reaches zero. It retains the
WebSocket close code/reason, socket error, session age, last text-message ages,
and command names only (arguments and binary payloads are not retained). The
nested PTT snapshot is taken before fail-closed disconnect cleanup, preserving
whether the departing client owned a pending or confirmed transmit session.

### Multiple simulated clients

Several simulators can run at once, so a test can stand up the two-WSJT-X
shape #4547 is about: two instances, one per slice, each declaring its own
receiver. `@id` names a client and `rx=N` sets the receiver it declares in
`audio_start` (and `iq_start` on the `sdc` profile). Both are optional —
every single-client spelling above behaves exactly as before, under the
default id `a`.

```text
tci start @a rx=0            # WSJT-X instance on receiver 0
tci start @b rx=1            # WSJT-X instance on receiver 1
tci send @b trx:0,true,tci   # key from B — B's declared receiver decides the slice
tci status                   # clientCount + a per-client array
tci status @b                # one client
tci stop @a abrupt           # tear down one; the other keeps running
tci stop all                 # tear down every client
```

`@id` must be 1–32 alphanumerics (`-` and `_` allowed) and must be unique
among running clients; starting a duplicate is refused rather than leaking a
socket. TCI commands never begin with `@`, so the prefix cannot collide with
a payload. Trace entries carry a `client` field, so a two-client transcript
stays readable.

The receiver each client declares is not cosmetic: it is the only per-client
signal the TCI wire carries, and it is what decides which slice that client's
PTT keys (see [TCI Receiver Index Policy](architecture/tci-receivers.md)).
Every WSJT-X instance addresses `trx:0` regardless, so a two-client test that
does not set distinct `rx=` values is not testing routing at all.

**A two-slice radio is required to exercise this end to end.** The demo
(`SimBackend`) advertises a single slice, so it can host two TCI clients but
cannot show them keying different slices; that half needs real hardware or a
multi-slice backend.

`send` writes one raw client WebSocket frame, adding a final semicolon when
needed. Embedded CR/LF and commands over 4096 characters are rejected.
`trace start` resets sequence numbering and captures every semicolon-delimited
command in both directions in a bounded 512-entry buffer. `trace export`
atomically writes the complete retained transcript as JSON.

`routes` is a read-only snapshot of the server's stable Flex slice routing,
including route ownership (`external` or `tci-created`),
transition/deferred-command state, PTT ownership, and the current contiguous
TCI receiver projection. `lastRouteError` records the latest route allocation
or TX-selection failure; when no VFO-B slice can be created, the server also
returns the authoritative channel-1 projection so a client does not wait for a
missing acknowledgement. `tci status` and `tci routes` remain available when
the bridge is in observe-only mode; `send`, trace control/export, start, and
stop are blocked.

`stop abrupt` closes the socket without `audio_stop` or `iq_stop`; graceful
stop sends the command matching the selected profile. This lets tests assert
the relevant DAX cleanup. For the SDC profile, `iqFrames` climbing is the
"skimmer IQ is actually flowing" assertion. For the default profile,
`binaryFrames` climbing at a steady rate (~47/s at 48 kHz) proves RX audio is
flowing. `msSinceLastFrame` spiking while the selected stream is started means
that stream went silent.

### `get sync`
Read the Receive Sync state used by the spectrum overlay and Auto Assist
(`sync`, alias `receiveSync`).

```json
→ {"cmd":"get","model":"sync"}
← {"ok":true,"model":"sync","status":"locked",
   "effectiveOffsetMs":470,"candidateResidualMs":0,
   "candidateConfidence":0.54,"candidatePeakCorrelation":0.77}
```

Useful fields:

| field | meaning |
|---|---|
| `status` / `statusText` | `searching`, `locked`, `coasting`, etc. |
| `effectiveOffsetMs` | Applied presentation offset; positive delays Flex relative to Kiwi |
| `candidateResidualMs` | Latest measured residual at the output-stage estimator point |
| `candidateAbsoluteOffsetMs` | Current applied offset plus residual candidate |
| `candidateConfidence` / `candidatePeakCorrelation` | Matcher quality for the latest estimate |
| `stableEstimateCount` | Count of consecutive near-equal candidate offsets |
| `lastAcceptedLock` | Whether the latest estimator pass changed/confirmed the applied lock |
| `flex*BufferMs`, `kiwi*BufferMs`, `playbackQueuedMs` | Current live-to-ear staging counters |

### `get clock`
Read the AetherClock time-signal decode snapshot (engine + voter state for the
WWV/WWVH/WWVB decoders). Served before the radio guard, so it answers even
while disconnected; until the GUI wires a model it replies
`"no clock model available"`.

```json
→ {"cmd":"get","model":"clock"}
← {"ok":true,"model":"clock","state":2,"stateName":"Locked",
   "station":1,"stationName":"WWV","decodedUtc":"2026-07-20T22:52:59.000Z",
   "offsetMs":-129.7,"lockQuality":75,"sliceId":0,"gpsTimeAvailable":false}
```

Useful fields:

| field | meaning |
|---|---|
| `state` / `stateName` | `NoSignal`, `Acquiring`, `Locked` — the authoritative currency signal |
| `station` / `stationName` | Auto-tagged station: WWV / WWVH / WWVB |
| `decodedUtc` | Last voted broadcast time (ISO-8601; empty until a first decode). Retained after demotion so age-since-decode stays computable — always read it beside `stateName` |
| `offsetMs` | decoded − host at the second edge; positive = host behind broadcast |
| `lockQuality` | Voter lock confidence 0–100 (weakest-voted-bit semantics) |
| `sliceId` | Bound slice while running, −1 when stopped |
| `gpsTimeAvailable` | Whether the connected radio reports GPS time (context for the offset) |

Acquisition telemetry (additive; mirrors the engine's ~1 Hz `ClockDiagnostics`
snapshot — every value is a real measurement or a real gate verdict, updated
while the engine runs):

| field | meaning |
|---|---|
| `toneSnrDb` | Stage 1 carrier readout: WWVB tone-search peak/median in dB; WWV/WWVH folded tick-band peak-to-mean in dB |
| `pwmContrast` | WWVB envelope p90/p10 contrast (0 when n/a); ≥ ~1.4 means a real AM drop exists |
| `toneDetected` | Carrier gate result (WWVB tone gate / WWV tick-fold lock) |
| `phaseLocked` | Second-edge timing sync (WWV tick lock / WWVB envelope phase) |
| `delayEstMs` | WWV tracked matched-filter delay estimate; `null` when the decoder has none |
| `anchored` | Minute frame anchored (marker sync) |
| `badFrameStreak` | Consecutive broken-marker-skeleton frames (WWV; 3 triggers resync) |
| `classifiedPct` | % of the last 60 s that classified into a symbol |
| `framesInWindow` / `windowSize` | Voter sliding-window occupancy |
| `voteQuality` | Raw voter lock confidence 0–1 (pre-scale; `lockQuality` is the 0–100 post-lock mirror) |
| `refusalReason` / `refusalName` | Which lock gate is currently refusing: `None`, `QualityFloor`, `Plausibility`, `Staleness`, `Contested` (`None` = locked or still collecting frames) |

### `audioCapture`
Bounded, automation-only PCM capture for receive-sync diagnostics. It is active
only inside an `AETHER_AUTOMATION=1` process, is read-only, and does not change
audio routing or playback buffers.

```json
→ {"cmd":"audioCapture","action":"start","value":"5000 raw,post,output,final"}
← {"ok":true,"active":true,"durationMs":5000,
   "raw":true,"post":true,"output":true,"final":true}

→ {"cmd":"audioCapture","action":"read","path":"/tmp/aether-audio-capture.json"}
← {"ok":true,"path":"/tmp/aether-audio-capture.json","chunkCount":812,"capturedBytes":4874240}
```

Capture points:

| point | contents |
|---|---|
| `raw` | Flex/Kiwi float32 stereo PCM as it enters AudioEngine, useful for arrival-timing diagnostics |
| `post` | Source-tagged Flex/Kiwi float32 stereo after client DSP/resampling, just before each source output FIFO |
| `output` | Source-tagged Flex/Kiwi float32 stereo as the final mixer consumes each source FIFO; this is the Auto Assist estimator timing point |
| `final` | Final float32 stereo mix, for the frames the RX audio sink accepted. On a mono RX device (`channel_count` 1 in `get audio`) the sink is written their (L+R)/2 downmix, and the capture keeps the stereo mix (`channels: 2`) |

The JSON file contains chunks with `point`, `source`, optional `sourceId`,
`sampleRate`, `channels`, `format: "float32le"`, `startNs`, `frames`, and
base64 `pcmBase64`. Use `audioCapture status` for metadata only and
`audioCapture stop` to stop early.

#### DSP stereo probe: NR2, NR4, MNR, DFNR, BNR, NNR

`audioCapture probeDspStereo <mode>` (or `all`, optionally with `strict`) runs
the same deterministic three-second stereo signal through three fresh filters
of that method: once as generated, once with the right channel replaced by
unrelated tones, and once with the left replaced. Every client NR method
denoises L and R independently, as RN2 does, so `ok` means each side's output
is bit-identical whatever the other side carries (`leftIndependent`,
`rightIndependent`, `channelsIndependent`) and both sides stay `audible`.

The RMS `input`/`output`, `ratioError`, and level-ratio fields are reported
but not judged: independent, level-dependent suppression treats the louder
and quieter copies of one off-centre signal differently, so the L/R balance
is not held (see the RX DSP ordering in `docs/architecture/audio-pipeline.md`). These modes no longer
return `preserved`, the old L/R-ratio verdict; read `channelsIndependent` and
`ok` instead (RN2 keeps `preserved`). `leftIndependenceMaxError` and
`rightIndependenceMaxError` give the largest per-sample difference behind each
verdict, or `-1` when the runs differ in length or produced no output. The NR2 run disables post2, whose per-instance random comfort noise
would otherwise make the three runs differ, and says so with
`post2Disabled: true`. A method that removes the probe's
steady tones entirely (BNR does) reports `audible: false`.

#### RN2 deterministic stereo probe

`audioCapture probeDspStereo RN2` is an automation-only, synthetic RX proof
surface for RN2. It creates a deterministic three-second stereo float32 signal
inside `AudioEngine`; it neither connects to a radio nor changes RX routing,
playback, TX permission, or TX state. It may take up to 120 seconds through the
automation bridge because it deliberately runs a selected filter and a fresh,
aligned reference filter.

The two temporary filters use `probeDryMix=1.0`, reported in the response. That
keeps the proof independent of a user's RN2 strength and of whether RNNoise
classifies the synthetic tones as speech: RNNoise still executes its frame,
resampler, accumulator, channel-mode, and FIFO paths, while this probe measures
those transport contracts rather than denoising quality. Production RX/TX RN2
settings and DSP behavior are untouched.

The legacy no-option form remains unchanged, including its 24 kHz / 960-frame
RX-compatible defaults. `probeNr2Stereo` is the older SpectralNR/`NR2` alias;
it is not an RN2 spelling and still takes no RN2 options.

```text
# Legacy RX-compatible run with an irregular cyclic partition sequence.
python tools/automation_probe.py audioCapture probeDspStereo RN2 blocks=73,211,17,604,91

# Native 48 kHz, stereo-preserving RN2.
python tools/automation_probe.py audioCapture probeDspStereo RN2 rate=Native48k output=PreserveRxStereo blocks=73,211,17,604,91

# Native 48 kHz, intentional mono/downmix path duplicated to L/R.
python tools/automation_probe.py audioCapture probeDspStereo RN2 rate=Native48k output=ProcessedMono blocks=73,211,17,604,91
```

The same request is available through JSON; the CLI driver preserves all
key/value tokens in `value`:

```json
→ {"cmd":"audioCapture","action":"probeDspStereo",
   "value":"RN2 rate=Native48k output=ProcessedMono blocks=480,960"}
```

Only `probeDspStereo RN2` accepts case-insensitive `rate`, `output`, and
`blocks` tokens. `rate` is `Legacy24k` (default) or `Native48k`; `output` is
`PreserveRxStereo` (default) or `ProcessedMono`; `blocks` is a bounded,
positive comma-separated cyclic list of input-frame counts (default `960`).
Unknown, repeated, non-positive, oversized, or excessive-count options fail
before running a filter. These options are rejected for `all` and every
non-RN2 mode. The legacy comma form `RN2,strict` remains valid.

Every RN2 response retains the established `frames`, `discardFrames`, RMS
`input`/`output`, `ratioError`, level-ratio, `audible`, and `preserved` fields.
It additionally reports canonical `rateDomain`, `sampleRate`, `outputMode`,
and `blockPartitions`; input/output frame and byte totals; `inputCoverage`,
`outputCoverage`, per-block `blockOutput`, and `outputSizeExact`; and the
selected/reference `firstAudibleFrame` and millisecond positions. No fixed
latency limit is asserted: those positions are evidence for the caller to
inspect. `startupLatencyDeltaFrames`/`Ms` and `startupLatencyEquivalent` make
partition-dependent leading silence explicit. `sequenceComparisonFrames`,
`sequenceMaxError`, `sequenceEquivalent`, and `sequenceOrder` compare a
substantial first-audible-aligned deterministic window against the fresh
reference run. `fifoOrderPreserved` means that aligned payload stayed in
reference order; `fifoSequenceEquivalent` is stricter and is true only when
both that payload and its startup position match the reference.
`firstOutputSizeMismatchBlock` and `sequenceFirstMismatchFrame`/`Channel` are
`-1` on a clean run and identify the first failing location otherwise.

For `PreserveRxStereo`, `ratioPreserved` is the explicit ratio-preservation
result (and `preserved` keeps its historical meaning). For `ProcessedMono`,
`leftRightMaxDelta` and `duplicated` prove that the intentional mono result was
copied to both output channels; `ok` requires audibility, exact output sizing,
duplication, and sequence equivalence. In preserve mode, `ok` also requires
the legacy stereo-ratio check.

This probe cannot expose RN2's internal one-time resampler divergence warning
latch: it is not surfaced by the public filter API, and two matched resamplers
cannot be induced to diverge through public inputs without invasive fault
injection. The output-size and aligned-reference evidence above therefore
proves the public contract, not that hidden warning-latch path.

### `floors`
Per-pan **measured FFT noise floor** and the **display floor** (dBm), read off the
live spectrum without a screenshot — the numeric way to assert post-TX floor
recovery (#3804) or that the waterfall auto-range settled.

```json
→ {"cmd":"floors"}
← {"ok":true,"floors":[{"panIndex":0,"noiseFloorDbm":-99.68,"displayFloorDbm":-99.17,"visible":true}]}
```

One entry per `SpectrumWidget` that has a real measurement; the same numbers
appear per-node in `dumpTree` (`noiseFloorDbm`/`displayFloorDbm`/`panIndex`).

### `dss`
Automation-only 3D stacked-trace / waterfall scrollback proof surface. It finds
a `SpectrumWidget` by `panIndex`, injects synthetic RX rows through the normal
SpectrumWidget waterfall paths, and returns compact counters/peak-bin snapshots.
It is RX-only: no radio commands and no transmit keying.

```json
→ {"cmd":"dss","action":"reset","target":"0","value":"native"}
← {"ok":true,"panIndex":0,"live":true,"waterfallRows":96,
   "centerMhz":14.1,"bandwidthMhz":0.192,"dssHistoryRows":0,...}

→ {"cmd":"dss","action":"inject","target":"0","value":"99 100 1 native"}
← {"ok":true,"dssHistoryRows":0,"waterfallHistoryRows":99,
   "maxHistoryOffsetRows":3,
   "dssHistoryRowsAdded":0,"waterfallHistoryRowsAdded":99,...}

→ {"cmd":"dss","action":"scrollback","target":"0","value":"1"}
← {"ok":true,"live":false,"historyOffsetRows":1,
   "maxHistoryOffsetRows":3,...}

→ {"cmd":"dss","action":"inject","target":"0","value":"3 420 0 native"}
← {"ok":true,"live":false,"dssHistoryRows":0,
   "waterfallHistoryRows":102,"historyOffsetRows":4,
   "dssHistoryRowsAdded":0,"waterfallHistoryRowsAdded":3,
   ...}

→ {"cmd":"dss","action":"scrollback","target":"0","value":"0"}
← {"ok":true,"live":false,"historyOffsetRows":0,"dssVisiblePeakBin":420,...}
```

This example assumes the reset response reports `waterfallRows:96`; for a
different widget height, inject at least `waterfallRows + 3` rows before asking
for `scrollback 1`.

Actions:

| action | value | effect |
|---|---|---|
| `snapshot` | optional pan target | Read `live`, current center/bandwidth MHz, waterfall/DSS history row counts, visible DSS row count, the current front-row peak bin/min/max/span, localized plateau metrics (`dssVisibleFrontMinValueBins`, `dssVisibleFrontLongestFlatRunBins`, and visible maxima), flat/non-flat visible-row counts, and the waterfall time-marker state (`waterfallTimeMarkerSeconds`, `waterfallTimeMarkers`). |
| `reset` | `native` or `kiwi` | Clear the selected stream's current/history rows and make that stream active for subsequent injection. |
| `inject` | `<count> <firstPeakBin> <stepBin> [native\|kiwi [rowLowMhz rowHighMhz]]` | Add synthetic rows with one strong peak per row. `count` is rejected if it exceeds the retained waterfall history capacity. Native injection adds one fallback-style waterfall/DSS row per input row; Kiwi injection drives `updateKiwiSdrWaterfallRow()`. Kiwi frame arguments override the source row's frequency span, so tests can cover partial-overlap rows. |
| `scrollback` | `<offsetRows>` | Enter waterfall history mode at that offset. The 3D surface keeps no history and stays live. Fails with `waterfall scrollback is off` when Display → **Scrollback** is off. |
| `live` | none | Return to live mode. |

The paused/live-history assertion is: enter `scrollback`, inject more rows,
confirm `waterfallHistoryRowsAdded` matches the injected count while
`historyOffsetRows` advances, then set `scrollback 0` and confirm the waterfall
is live again. The 3D view keeps no history (#8077): `dssHistoryRows` stays 0,
and `dssVisiblePeakBin` follows the newest rows while the waterfall is paused. The total row counts are still returned, but the
`*RowsAdded` fields are the deterministic assertion surface if live data is also
arriving between bridge requests.

### Waterfall scrollback state

`dss snapshot` also reports the Display → **Scrollback** row (#8077), which is
driven with `invoke displayWfScrollbackBtn click` and
`invoke displayWfScrollbackSlider setValue <minutes>`:

| field | meaning |
|---|---|
| `waterfallScrollbackEnabled` / `waterfallScrollbackMinutes` | The saved setting for this pan. |
| `waterfallSampleBits` | `8` with scrollback on, `16` with it off. |
| `waterfallHistorySpanMs` | Time between the newest and oldest kept rows. |
| `waterfallValuePipeline` | `true` when the shader maps 16-bit rows. `false` with scrollback off means the CPU does. |
| `waterfallValueFallbackReason` | Why the shader path is unavailable; empty otherwise. |

### Waterfall time markers

`dss snapshot` reports the clock-aligned waterfall time markers (#5537):

| field | meaning |
|---|---|
| `waterfallTimeMarkerSeconds` | Selected interval for this pan slot, in seconds. `0` means Off (the default). Only `0`, `15`, `30`, `60`, `300`, `600` and `900` are valid; anything else fails closed to `0`. |
| `waterfallTimeMarkers` | Markers currently inside the waterfall viewport, newest first. Each entry is `{"timestampMs", "y"}`: `timestampMs` is the **clock boundary** the marker labels (always an exact multiple of the interval, never the packet arrival time), and `y` is its offset in pixels from the top of the waterfall rect. |

The interval is set from the panadapter context menu (**Waterfall Time
Markers**) and persists per pan slot in the `Display` settings document. It is
not settable over the bridge; seed `DisplaySettings` or use the menu.

Markers are attached to the signal row that was captured when the boundary was
crossed, so they scroll with the waterfall rather than with wall-clock time.
Two useful assertions:

- Every `timestampMs` is divisible by `waterfallTimeMarkerSeconds * 1000`.
- A marker's `y` advances at `1000 / waterfallTimeScaleMsPerRow` pixels per
  second while live, and holds still under `dss scrollback`.

An empty array is normal: a screenful of waterfall is only
`waterfallRows * waterfallTimeScaleMsPerRow` milliseconds deep (typically
11-19 s), so intervals longer than that window have no marker on screen most
of the time.

To reproduce a low-coverage Kiwi row, read `centerMhz` and `bandwidthMhz` from
`dss snapshot`, then inject a Kiwi source row whose span overlaps less than 5%
of the current view. For example, with `viewHigh = centerMhz + bandwidthMhz/2`,
`dss inject 3 120 0 kiwi <viewHigh - 0.03*bandwidthMhz> <viewHigh + 0.97*bandwidthMhz>`
proves the live 3D surface stores the partial row content instead of a flat
fallback row.

### `whoami`
Identify **this** bridge instance among concurrent bridges (each app process gets
its own per-pid socket + discovery entry).

```json
→ {"cmd":"whoami"}
← {"ok":true,"pid":34758,"name":"aethersdr-automation-34758",
   "socket":"/var/folders/…/aethersdr-automation-34758",
   "label":"","station":"Automation","agentName":"Automation",
   "txAllowed":false,"version":"26.6.5"}
```

`txAllowed` reports whether `AETHER_AUTOMATION_ALLOW_TX` is set for this process —
check it before assuming a keying verb will work. `label` is
`AETHER_AUTOMATION_LABEL` (a human tag for the instance).

### `health`
The **radio's** view of itself — the same rows the Radio Health dialog shows,
which until now reached nothing else and so were unavailable to a script or a
regression test. Read-only: it keys nothing and sets nothing.

Two sources, merged when both are in play: the connected backend, and (for a
family that has one) a **stream-free source** that keeps answering when the
backend has stopped talking to the radio — see `telemetry` below. The **backend
wins every key collision**, because an in-band reading arrives on our own
cadence and an out-of-band probe does not; the stream-free source fills the gaps
and owns the rows that say which path spoke. A key the winner declares but
leaves out of its values means "not reported" and does **not** erase a value the
other side has.

```json
→ {"cmd":"health"}
← {"ok":true,"connected":true,"rows":[
     {"key":"micLevel","section":"Transmit voice chain",
      "label":"Mic slider (0-100 %, client PC mic gain, 100 = unity)","value":80},
     {"key":"micGainAppliedLinear",
      "label":"Mic gain at the modulator (linear)","value":1.0},
     {"key":"rfPowerPercent","label":"Drive requested (0-100)","value":60},
     {"key":"txDriveRegister","label":"Drive written (raw 0-255)","value":153},
     {"key":"txDriveGated","label":"Drive held at 0 by the TX gate","value":false},
     {"key":"forwardPowerPeakW",
      "label":"Forward (W, approx — peak HOLD, display only)","value":4.56}]}
```

**`spectrumGapDiscards<n>` counts discarded FFT windows, not packet loss.**
On HL2 there is one row per active receiver. It increments when a transport
sequence discontinuity discards a nonempty spectrum accumulator, including
accepted rewinds and duplicate packets. `droppedPackets` counts forward packet
loss only. The two can differ in either direction: a discontinuity at an empty
accumulator costs no window, while a rewind can discard a window without
increasing the loss count. The reset prevents a transform across discontinuous
samples; the counter records that prevention, not a corrupted frame rendered.
Repeated discontinuities can prevent a full FFT window from forming and leave
the last trace displayed, so use frame liveness as well as counter deltas when
assessing a measurement run.

`spectrumGapDiscards<n>` is monotonic for the receiver DSP object's lifetime.
A sample-rate change reconfigures that object in place and does not reset the
count. Only destroying and rebuilding the receiver DSP starts it at zero.
Compare deltas across a run; do not switch geometry to zero the counter. A
receiver without a DSP reports `null`, meaning unavailable rather than clean.
ANAN has the same DSP counter but does not publish health rows yet.

**Assert on `forwardPowerW`, never on `forwardPowerPeakW`.** The peak row is a
meter's display hold: a single key-edge ADC sample decays over seconds, so a
script that asserts on it reads a transient from the start of the over as
though it were the power now. It is reset at each key edge, which is right for
a needle and wrong for a test.

**`forwardPowerSkippedTotal` counts HL2 forward-power responses left out of the
peak window** because their temperature word is 0, which no working sensor
reads. It is a total since connect and absent until a forward-power response
arrived, so `0` is a reading. A few per key-on is normal on gateware 74.2. A
count that rises all the time means the radio's temperature word reads 0: the
peak hold then runs on the last value alone and reads low on speech.

On the HL2, `rfPowerPercent` / `txDriveRegister` / `txDriveGated` are the
requested-versus-applied pair for transmit drive. `txDriveRegister` is the raw
value last written to the radio and is **absent until the first write** — a `0`
there means the radio was commanded to zero drive, not that nothing has
happened yet. `txDriveGated` is true when the transmit gate
(`AETHER_AUTOMATION_ALLOW_TX` unset, or a TX-blocked session) forced the
register to 0 while the requested percent stayed where the operator left it;
without it that divergence is invisible. Note the gateware decodes only the
drive byte's top nibble, so the raw scale moves in steps of 16 — a percent
alone does not tell you which of the 16 drives the radio actually got.

**Assert on `dspFaultCountN`, not on `dspProcessFaultsN`.** The HL2 publishes
both for each receiver. `dspProcessFaultsN` is PROSE meant for the dialog —
`"none"`, or `"3 - WDSP engine error 3"` — and its format is a presentation
choice that may change; a script matching on it is matching on wording.
`dspFaultCountN` is the same fact as an integer, and is what a threshold or a
soak test wants. Both are `null` until the receiver has processed a block, which
is distinct from zero: "no faults" and "no DSP yet" are different answers.

The companion rows are `dspBlocksN` (blocks WDSP turned into audio) and
`dspUnderrunsN` (the pipeline had no input ready). **Underruns are not faults**
and are counted separately on purpose — an underrun is the normal shape of a
starved pipeline, while a fault is WDSP refusing data it was given. Summing them
turns a healthy idle radio into a broken one. `dspHeldDropsN` counts input
blocks discarded because the WDSP worker fell more than 50 ms behind; the
receiver waits for output instead of underrunning, so this row, not
`dspUnderrunsN`, is where a lagging worker shows. `N` is the zero-based receiver
index, so a single-receiver radio publishes `dspBlocks0` and no suffix appears
in the label.

**This is deliberately not assembled from the models, and that is the whole
point.** `get` already reports those, and a model reports what the operator
**asked for** — so a control whose command was dropped on the way to the radio
reads back as though it worked. Every row here comes from the backend instead,
so the two can be compared and the comparison is the diagnosis. The HL2's mic
gain was exactly that failure: the slider moved, every readback agreed, and the
modulator never heard about it.

`rows` is ordered as the dialog renders it; `section` appears on the first row
of each group and is absent on the rest. A `value` of `null` means **the radio
is not reporting this** — either it never did, or what it last reported has
expired and is no longer being measured. Either way it is distinct from a zero:
"the FIFO is empty" and "we were never told" are different answers, and
collapsing them is what makes a readout unable to detect its own failure. An
empty `rows` array with `"ok":true` is a real state too: nothing connected and
no stream-free source aimed, or a family that publishes no health rows. Check
`connected` to tell those apart.

**Where a row can expire, a companion age row tells you which silence it is.**
The HL2's six converter rows — `adcPeakDbfs`, `adcRmsDbfs`, `adcDcDbfs`,
`adcDcCodes`, `adcCrestDb` and `adcClippedPerBlock` — come from a gated sensor,
and they go `null` once the newest block has stopped describing now, which
includes the whole of any transmission longer than about three seconds. They
are not all in one unit: `adcDcCodes` is the block's mean in signed converter
codes, not dB, and `adcClippedPerBlock` is a count. `adcDcDbfs` is the same
mean as a magnitude in dBFS, and it reads `-72.25` (`kEp4FloorDbfs`) for a mean
of exactly zero, while a tiny non-zero mean computes *below* that rather than
being clamped to it. Because a mean of about half a code also prints `-72.25`,
read `adcDcCodes` (`0.00` against `0.50`) to tell a zero mean from a sub-code
one. `adcObservedAgoMs` is deliberately **not** expired with them: a `null`
beside an age of `46810` means *reported, then expired*, while a `null` beside a
`null` age means *never reported*. A script that reads these must treat `null`
as a refusal to answer rather than as a number it can coerce.

**Reading `health` is itself a demand signal.** A stream-free source polls only
while something is watching, so each read renews a 5 s demand window and keeps
the probe running. A script that polls `health` in a loop against an aimed radio
is asking for one datagram a second; `telemetry target off` stops it.

### `telemetry`
Aim a **stream-free health source** at a radio **without connecting to it** —
the one way to ask "is anyone else using this radio", "is it powered and
reachable", or "what is its PA temperature" about a radio you are *not* holding
a session on. Read-only: it never connects, never writes to the radio, and never
takes a session.

```json
→ {"cmd":"telemetry","action":"target","value":"192.168.8.2"}
← {"ok":true,"telemetry":"target","target":"192.168.8.2","family":"hl2",
   "connected":false,"readOnly":true}

→ {"cmd":"telemetry","action":"target","value":"off"}
← {"ok":true,"telemetry":"target","target":null}
```

`target` is the only action. The rows it produces arrive through `health`, not
through this verb.

**Which families have one is a declaration, not a list here.** A family declares
a stream-free source from its own backend directory; everything above the radio
seam asks the registry. Today only `hl2` declares one — a Hermes-Lite 2 answers
discovery probes on its alternate control port whether or not anybody holds its
IQ stream. Every other family refuses the verb and its `health` is unchanged.

**The address must be a radio `connect list` can see.** The family to build is
taken from discovery rather than from whatever this session last connected to;
an address that is not a discovered radio is refused rather than probed on a
guess, because guessing is how one family's rows end up on another family's
snapshot.

Refused, each with a reason that says which: a non-literal address; IPv6 (the
poller binds an IPv4 socket, so it would count unanswered polls for datagrams
that never left); multicast, broadcast, a local segment's directed broadcast
(`192.168.50.255`), and the unspecified addresses — this sends one datagram a
second and must name a single radio; a family that declares no source; and a
session that is **already connected**, because there is one instrument and
aiming it would repoint the one the live session is reading. A connected session
is already aimed at its own radio, so nothing is lost — just read `health`.

**What it costs, stated plainly.** While aimed and while something is reading
`health`, this sends a ~60-byte UDP datagram to the named address once a second.
A mistyped address that happens to host an HPSDR-speaking device gets its first
answer believed and rendered as that radio's health; a MAC latch stops the
responder *changing* afterwards, but it cannot vet the first one. A stranger at
a mistyped address receives an unsolicited probe. Aim it at a radio you meant.

### `mark`
Drop a **sequenced timeline marker** into the log ring, then bracket a sequence
with `log tail since=<seq>` to capture exactly the events between two marks.

```json
→ {"cmd":"mark","value":"pre-tune"}
← {"ok":true,"seq":4992,"mono_us":34216461,"text":"pre-tune"}
```

Use the returned `seq` as the `since=` anchor for a later `log tail`.

### `log`
Runtime control of the Qt logging categories plus a ring-buffer tail and a live
push subscription — the observability suite. All diagnostic; nothing keys.

```json
→ {"cmd":"log","action":"categories"}
← {"ok":true,"categories":[{"id":"aether.connection","label":"Connection / Commands","enabled":true}, …]}

→ {"cmd":"log","action":"set","value":"aether.dsp on"}
← {"ok":true,"id":"aether.dsp","enabled":true}

→ {"cmd":"log","action":"tail","value":"50 since=4992"}
← {"ok":true,"events":[{"seq":5013,"t":"15:14:16.630","mono_us":34276567,"lvl":"D","cat":"aether.automation","msg":"…"}],
   "seq":5015,"oldest":12}
```

| `action` | `value` | effect |
|---|---|---|
| `categories` | — | list every category (`id`, `label`, `enabled`) |
| `get` | `<id>` | one category's enabled state |
| `set` | `<id> on\|off` (id `all` = every category) | toggle a category at runtime |
| `reset` | — | restore the operator's persisted category prefs |
| `tail` | `[n] [since=<seq>]` | newest `n` ring events, optionally only `seq > since` |
| `subscribe` / `unsubscribe` | — | start / stop a live push of new events on this connection |

`tail` also returns `oldest` (the oldest `seq` still resident): if your `since <
oldest`, earlier matching events were evicted and the window is a truncated
suffix, not a complete bracket.

In **Observe only** mode, `categories`, `get`, `tail`, `subscribe`, and
`unsubscribe` remain available. `set` and `reset` are blocked because they
change the app's logging state.

### `record`
Drive the client-side **QSO WAV recorder** (the same one behind the manual record
button), so a live test can capture audio and verify SSB + CW/CWX is recorded.
Not a transmit action — no gate.

```json
→ {"cmd":"record","action":"start"}
← {"ok":true,"record":"start","recording":true,"path":"/…/QSO_2026….wav"}

→ {"cmd":"record","action":"stop"}
← {"ok":true,"record":"stop","recording":false,"durationSecs":7,"path":"/…/QSO_2026….wav"}
```

`start` / `stop` / `status` (default) / `path` / `dir <path>` (set the output
directory).

**`start` can be refused** (#4629), and no file is created at all when it is.
Always check `ok` rather than assuming a start succeeded; a refusal carries a
machine-readable `reason` and a human `detail`, and reports `path` as empty.

`reason: "pc-audio-disabled"` — Client-Side recording captures the RX audio
stream that PC Audio creates, so with `PcAudioEnabled=False` there is nothing to
record:

```json
→ {"cmd":"record","action":"start"}
← {"ok":false,"record":"start","recording":false,"path":"",
   "reason":"pc-audio-disabled",
   "detail":"Client-Side recording requires PC Audio; no RX audio stream exists."}
```

`reason: "recording-mode-is-radio"` — `RecordingMode` is `Radio` and the radio
can record on its own side, so the radio is the recorder and this verb has
nothing local to drive. A radio with no command plane (HL2, ANAN, Icom, RTL) has
no radio-side recorder, so there Radio Side falls back to this recorder and the
start proceeds:

```json
← {"ok":false,"record":"start","recording":false,"path":"",
   "reason":"recording-mode-is-radio",
   "detail":"RecordingMode is Radio, so the radio records and no local file is written. Set RecordingMode=Client to drive the client-side recorder."}
```

This verb **refuses rather than redirecting**. It is documented as driving the
client-side recorder and returning the path of a local WAV, so silently issuing
`slice set <n> record=1` instead would be a radio state change from a call that
promised a local file — and a harness waiting for that file would get a success
it cannot use. Set `RecordingMode=Client` if you want a local recording.

### `station`
Set this GUI client's **MultiFlex station name** (FlexLib `SetClientStationName`)
so other clients on the radio see the agent driving. This is per-client and
session-scoped — it is **never** the radio-wide callsign (`radio callsign`), which
is persisted on the front panel.

```json
→ {"cmd":"station","value":"Claude"}
← {"ok":true,"station":"Claude"}
```

Must be a single token (no spaces) and requires a connected radio that supports
per-client station identity. Success means the request was dispatched, not that
firmware confirmed it. The override never changes the saved station name.
On bridge stop, restoration is limited to the original session and this bridge's
still-current override. A newer operator edit or override takes precedence. A
reconnect callback is cancelled by bridge stop, session replacement or a newer
station edit.

### `qrz`
QRZ.com callsign-lookup subsystem (live CW contacts window + View → Callsign
Lookup). Four actions; none touch the radio and none key TX.

```json
→ {"cmd":"qrz","action":"status"}
← {"ok":true,"enabled":true,"hasCredentials":true,"cacheEntries":42,
   "hasOwnLocation":true}

→ {"cmd":"qrz","action":"cached","value":"KI6BCJ"}
← {"ok":true,"found":true,"entry":{"call":"KI6BCJ","nameFmt":"…","grid":"CM97",
   "stale":false,"photoPath":"/…/qrz-photos/KI6BCJ.jpg", …}}

→ {"cmd":"qrz","action":"lookup","value":"W1AW"}
← {"ok":true,"queued":true,"call":"W1AW","note":"async — poll `qrz cached W1AW`…"}

→ {"cmd":"qrz","action":"spottext","value":"CQ CQ DE KI6BCJ KI6BCJ K"}
← {"ok":true,"fed":"CQ CQ DE KI6BCJ KI6BCJ K"}
```

- `status` — enable flag, credential presence, lookup-cache entry count, and
  whether an own position (radio GPS/grid, or the operator's own QRZ record)
  is available for card distance/bearing.
- `cached <call>` — cache probe; returns the entry (plus `stale`, 7-day TTL,
  and `photoPath` when a photo is cached) or `found:false`. Never hits the
  network — safe to poll after `lookup`.
- `lookup <call>` — queue a real lookup through the service (cache-first;
  network only on miss/stale). Async: poll `qrz cached <call>` for arrival.
- `spottext <text>` — feed text into the **CW callsign spotter** as if the CW
  decoder produced it. Drives the real detection path ("DE <call> <call>" →
  service → live contacts window), so an agent can prove the
  end-to-end display with no radio, no live CW, and — with a seeded cache —
  no QRZ account. First enable View → **Show live CW contacts** (below
  **Smart Spot Filtering**), or invoke the `showLiveCwContacts` action.
  This defaults off independently of the QRZ account setting. When off, spots
  remember the last heard callsign without opening a window or starting a
  lookup. Enabling shows that station immediately; closing the window or its
  **Close live contacts** button unchecks the action and keeps it off. Verify
  with `grab liveCwContactsDialog` / `dumpTree`. The decoded-text pane keeps
  its full width. Changes of decoder input clear the old live contact.

Bare-line forms: `qrz status`, `qrz cached KI6BCJ`, `qrz lookup W1AW`,
`qrz spottext CQ CQ DE KI6BCJ KI6BCJ K`.

---

### `modem`

AetherModem demod profile and RX tap. Both verbs here construct the AetherModem
window **hidden** if it does not exist yet — the window hosts the KISS TNC, the
mailbox, and the terminal, so a headless soak box never has to open it.

```json
→ {"cmd":"modem","action":"profile","value":"hf300"}
← {"ok":true,
   "modem":{"profile":"300 baud HF","profileId":"Hf300","baud":300,
            "sampleRate":24000,"markHz":1600,"spaceHz":1800,"lanes":21,
            "enabled":true,"description":"300 baud HF: 24000 Hz, 300 bps, ..."},
   "demod":{"rmsDbfs":-21.5,"peakDbfs":-10.1,"clippedPercent":0.0,
            "markMinusSpaceDb":1.2,"receiveGateOpen":true,
            "hdlcFrameCandidates":31,"plausibleAx25Candidates":22,
            "framesAccepted":18,"rejectBadFcs":4,"rejectTooShort":9,
            "rejectMalformed":0}}
```

- **`modem status`** (or bare `modem`) — the block above, read-only.
- **`modem profile hf300|vhf1200`** — switches the demod profile by *clicking
  the profile radio button*, so the choice persists and the connected-mode link
  timing is re-derived exactly as it is for a human. Aliases `hf`/`300` and
  `vhf`/`1200` are accepted.
- **`modem on` / `modem off`** — start/stop the RX tap. The verb **verifies** the
  checkbox actually took and returns `ok:false` if the modem refused (no audio
  engine, no attached slice) rather than reporting success for work that did not
  happen.
- **`modem digi`** / **`modem digi status`** — WIDE1-1 fill-in digipeater
  snapshot (`enabled`, call, alias, dupe window, beacon fields, heard/repeated
  counters, and the **current air rate** `baud` / `profileId`). The fill-in
  engine is baud-agnostic; 300 Hz HF and 1200 Hz VHF share one modem profile
  (`modem profile hf300|vhf1200`). Read-only.
- **`modem digi on` / `modem digi off`** — arm/disarm the fill-in. `on` ⚠️
  keys the transmitter whenever a matching UI frame is heard, so it is refused
  unless `AETHER_AUTOMATION_ALLOW_TX=1`. Verifies the checkbox actually took
  (a missing digi callsign or a profile other than 1200 baud fails closed).
  Fill-in starts disarmed on every launch; configuration and beacon preference
  persist, but TX authorization does not. Disabling fill-in cancels its pending
  repeats/beacons and active TX without discarding other producers' packets.
  Disabling the modem, changing the attached slice, disconnecting the radio,
  or switching to 300 baud also disarms fill-in. Both Digi enable checkboxes
  are TX-keying controls for generic automation invocations.
- **`modem digi beacon`** ⚠️ — fire one fill-in-style position beacon now
  (same `AETHER_AUTOMATION_ALLOW_TX=1` rail). Fails if there is no callsign or
  no GPS/manual position.

```json
→ {"cmd":"modem","action":"digi","value":"status"}
← {"ok":true,"baud":1200,"profileId":"Vhf1200",
   "digi":{"enabled":true,"call":"KI6BCJ-7","alias":"WIDE1-1",
           "alsoMyCall":true,"alsoRelay":false,"dupeWindowSecs":30,
           "beaconEnabled":false,"beaconIntervalMin":15,
           "heard":12,"repeated":3,"droppedDupe":1,"droppedNoMatch":8,
           "droppedOwn":0,"baud":1200,"profileId":"Vhf1200"}}
```

The `demod` block is what separates "no frames because the band is dead" from
"no frames because the audio tap never started": `receiveGateOpen` plus a
non-`-120` `rmsDbfs` means audio is arriving, and `rejectBadFcs` climbing while
`framesAccepted` does not means the decoder is finding structure and losing it
to bit errors.

### `civ`

Icom CI-V and RS-BA1 session diagnostics. The read-only actions work in an
observe-only bridge; raw injection remains TX-gated because arbitrary CI-V can
key or retune the radio.

For MAIN/SUB profiles, `civ profile` includes receiver-bound `scopeFrames`,
`scopeAgeMs`, `audioFrames` and `audioRms`. Scope counters count accepted native
sweeps; audio frames count processed input sample frames before monitor gain
or mute, including any transport loss-concealment silence. These are separate
from repaint/FPS counters and do not establish exact received sample time or
loss-free network replay.

MAIN/SUB profiles also report `visible`, `scopeEdgeSlot`, `borrowedEdgeSlot`,
`borrowedScopePresets` (original range/slot contents), `subOpening`, `subClosing`
and `dualWatchOwned`. Use `pan create` / `pan close` through the normal model
path to test MAIN-only connection, confirmed SUB enable and retirement. Closed
SUB scope frames must not recreate its pane. Background drag and zoom must
change radio-reported window edges, preserve both dial frequencies and leave
the other receiver's window unchanged, including when both use the same band.

For Icom antenna checks, use `slice select <id>` before `slice rxant <port>`.
`get slice <id>` reports `rxAntennaList` and `txAntennaList` alongside the
current values. The bridge returns `requested: true` when it submits a choice.
The backend can still refuse it or cancel it before dispatch. Confirm the result
with `get slice <id> rxAntenna` and the tagged `29 <receiver> 12` reply in
`civ trace`.

`modulationInputs` reports separate DATA OFF/D1/D2/D3 menu numbers and
radio-read source values/names. Missing values mean no readback yet. These
are global menus, selected by the TX receiver's DATA variant, not local focus.
`txReceiver` and `txFrequencyHz` expose split and actual `1C 03` readback;
`pendingTxReceiver` is present while a VFO TX selection is unconfirmed.
`lanOutput` is `-1` until the AF/IF menu answers, `0` for AF and `1` for IF.
Both unknown and IF withhold PC receive audio. An unknown value lasting five
seconds produces one configuration warning per connection; a late AF reply
opens the receive audio path. Scope size/mode rejection logs under
`aether.icom.pan` are limited to one warning per five seconds and include
expected/received waveform counts or the unsupported mode.

On IC-7610, IC-7760 and modern-scope IC-785x, `civ dualwatch on` and
`civ dualwatch off` request the `07 C2` setting. The IC-7110 uses `16 59`.
Connection startup reads Dualwatch. After a change, use `civ profile` to
check the radio-confirmed `dualWatch` boolean (null until known).

On the IC-7110, `civ scopesource main` or `civ scopesource sub` selects the
single streamed scope with `27 12`. In `civ profile`, `selectedBand` is the
front-panel control focus, `scopeSource` is the radio-confirmed scope source,
and `scopeFrameSource` identifies the accepted waveform. These fields use
`0` for MAIN and `1` for SUB. The single editable slice belongs to MAIN.
SUB is a scope preview. The app reports a CI-V refusal in the status bar.
Scope selection and Dualwatch changes require a writable bridge and work
with TX automation disabled. `scope.enabled` and
`scope.outputEnabled` report the scope display and waveform-output switches.
`lanOutput` reports the Wi-Fi output setting from SET 0122. Its values are
`-1` while unknown, `0` for AF and `1` for IF. Only AF opens the shared
station monitor.

`civ scopepreset <range> <slot>` requests a preset read; adding `<lower-Hz>
<upper-Hz>` explicitly writes whole-kHz edges inside that range, up to 1 MHz
wide. `civ scopeslot <receiver> <slot>` selects a physical scope's edge slot.
Both are narrow RX/configuration actions, not arbitrary CI-V injection. Confirm
`scopePresetValues` / receiver `scopeEdgeSlot` in `civ profile`. These actions
support exact restore checks without enabling TX automation. `scopeRestoring`
marks the bounded disconnect phase, which serializes saved preset/selection
writes and waits for matching readbacks before deauthenticating.

`civ session` also exposes `transport.media`: `receivedPackets`,
`receivedFrames`, `concealedFrames`, `concealmentBlocks`, `rxChannels` and
`sampleRateHz`. Frame counts are per channel at the negotiated source rate.
Received frames exclude inserted silence; outer UDP idles do not add media
frames. Compare counter deltas within one connection, and report concealment
separately from speaker underruns or renderer FPS.

**`civ session`** reports the media lease and each independent UDP stream:

```json
→ {"cmd":"civ","action":"session"}
← {"ok":true,"civ":"session","result":{
   "authenticated":true,"connected":true,"streamGranted":true,
   "lastRenewalResult":"accepted","lastRenewalResponse":"0x00000000",
   "lastRenewalSequence":42,"nextInnerSequence":43,
   "tokenRequestId":"0x8f31",
   "lastAcceptedAgeMs":8123,"pendingRenewals":0,
   "acceptedRenewals":14,"reissuedTokens":1,"rejectedRenewals":0,
   "ignoredAuthReplies":0,"ignoredControlPackets":1,
   "initialMaintenanceMs":30000,"initialMaintenancePending":false,
   "renewalCadenceMs":60000,"ackGraceMs":3000,"deadSessionMs":80000,
   "transport":{
     "control":{"rxPackets":921,"txPackets":460,"rttMs":21,
                "lastRxAgeMs":14,"lastPayloadAgeMs":8123,"socketErrors":0},
     "serial":{"rxPackets":4821,"txPackets":3370,"rttMs":24,
               "lastRxAgeMs":11,"lastPayloadAgeMs":11,"socketErrors":0},
     "audio":{"rxPackets":186402,"txPackets":92160,"rttMs":26,
              "lastRxAgeMs":3,"lastPayloadAgeMs":3,"socketErrors":0}}}}
```

Use this first when the panadapter, CI-V controls, and audio stop together. A
healthy result has a recent accepted token, response `0x00000000`, no growing
pending/rejected count, recent activity on all three streams, and no growing
socket-error count. A live control stream beside a stale serial
`lastPayloadAgeMs` isolates the CI-V data pipe from authentication and broad
network loss. The health verb shows the lease essentials under **RS-BA1
session**.

The token-request ID is freshly randomized for each login. On an immediate
reconnect the radio can answer the initial token request with `0xffffffff` and
a token that must be used to request the streams; wfview follows the same path.
`lastRenewalResult:"reissued"` distinguishes that valid reconnect exchange
from the same nonzero response rejecting an established lease renewal.

The first maintenance renewal is sent at 30 seconds because a live immediate
reconnect grant stopped its media streams around 45 seconds even though the
ordinary 60-second renewal was later accepted. After that one early renewal,
the session returns to the wfview/kappanhang 60-second cadence.

**`civ scheduler`** reports the shared command-plane scheduler rather than one
producer in isolation:

```json
→ {"cmd":"civ","action":"scheduler"}
← {"ok":true,"civ":"scheduler","result":{
   "idle":false,"slotMs":25,"readTimeoutMs":350,
   "queueDepth":3,"readInFlight":true,"inFlightKey":"meter.s",
   "queued":812,"dispatched":799,"coalesced":96,
   "replies":796,"staleReplies":1,"lateReplies":1,"unmatchedFrames":3,
   "timeouts":2,"responseSamples":797,"lastResponseMs":42,
   "averageResponseMs":38.7,"maxResponseMs":361,
   "lastResponseAgeMs":18,"lastCompletedKey":"meter.s",
   "lastTimeoutKey":"control.nr",
   "pendingPttIntent":false}}
```

The scheduler also returns up to 128 `transactions`, `firstRetainedEventId`,
`lastRetainedEventId`, and `stateFreshness` (see Persist above). `civ scheduler
freshness` returns the same reply with an empty `transactions` list — and with
`firstRetainedEventId`/`lastRetainedEventId` describing **the rows actually
returned**, so a truncated reply never advertises coverage of events it omitted
(both are **0 when `transactions` is empty**, meaning "this reply describes no
events" — not a backward jump, and never something to compare against a
previously collected ID) — for callers that only need the confirmation block — the TX harness polls it that way on its
unkey path rather than pulling the whole ring to read one field. Deduplicate
completion events by `backendInstanceId` plus `eventId`, never by semantic
`key`/`generation`/`completion`: periodic polls reuse those three fields.
Event IDs increase across ring eviction, history clears and scheduler resets.
A timeout and its eventual late reply are separate completion events. A jump
past the previously collected ID is an evidence gap, not zero missing activity.
A new backend starts a new UUID `backendInstanceId`, also present inside
`stateFreshness`; use it even when a reconnect reuses the same process and radio.

While a PTT request is awaiting confirmation the reply also carries
`"pttIntent"` (the requested state) and `"pttIntentRemainingMs"` (how much of
the bounded window is left). Suppression applies only while `pttIntent` is
`true`: a radio reporting TX after an unkey request is always published, never
held back. See the Icom CI-V backend design doc for why the two directions are
not symmetric.

Use it when controls feel delayed or meters stop. A bounded queue with replies
advancing is healthy. A growing queue plus timeouts identifies CI-V command-
plane loss even if RS-BA1 link counters and the panadapter still move.
`staleReplies` is expected to remain near zero; it proves an old poll was
discarded after a newer operator intent instead of rolling the UI backward.
A few per session are normal — one per operator write that overtook a poll
already on the wire. It climbing *with* `timeouts`, or tracking the rate the
operator moves controls, means replies are routinely arriving after their
transaction expired: read it alongside `queueDepth` and treat the pair, not
`staleReplies` alone, as the congestion signal. Poll this read-only verb until
`idle:true` when a test needs deterministic write/readback convergence.

**`civ incident`** returns the last structured Icom incident captured during
the current session, or a live snapshot if no incident has occurred. The same
snapshot is written automatically as one `aether.icom.incident` warning when:

- a key-on transaction times out, or the radio still reports unkeyed after its
  confirmation window;
- a CI-V timeout occurs with at least eight transactions queued;
- no CI-V frame arrives for five seconds while the UDP transport remains up;
- an established RS-BA1 session closes unexpectedly.

The dossier joins the evidence needed to locate the failed layer: correlated
lease renewal state, independent control/serial/audio packet activity and
socket errors, scheduler latency aggregates, the last 32 payload-free
transaction outcomes, and requested versus radio-published PTT. It deliberately
contains no credentials, network endpoints, session IDs, raw CI-V payloads,
frequencies, or operator text. This means ordinary support logs can retain it;
turning on every-frame CI-V or RS-BA1 datagram logging is not required for the
first reproduction.

Each transaction row reports a semantic `key`, `priority`, `completion`,
`queueWaitMs`, and `responseMs`. Completions distinguish normal, stale, late,
late-stale, timed-out, emergency-displaced, and response-free commands. Use the
per-stream ages to separate socket/transport silence from a live RS-BA1 outer
session whose CI-V payload pipe alone stopped responding.

**`civ trace [all]`** reads the bounded decoded CI-V frame trace. The default
omits routine meter traffic; `all` includes it. **`civ send <hex>`** injects
command bytes through the active Icom session and is reserved for controlled
hardware tests. Raw RS-BA1 datagram logging is intentionally off by default and
should only be enabled briefly when these structured diagnostics are
insufficient.

The `icom.profile.show` extension distinguishes `modelId` (the `19 00` payload)
from `civAddress` (the current command destination). A custom address can differ
from the model ID; Network Radio Name does not select either value.

**`civ wake <model-id-hex> <address-hex>`** explicitly requests one wake and one
bounded reconnect on the current Icom network session. Supported selections are
IC-705 (`civ wake a4 a4`), IC-7300MK2 (`civ wake b6 b6`), and IC-9700
(`civ wake a2 a2`); the second argument may instead be its custom radio address. The model selection authorizes framing only; CI-V still
establishes identity and capabilities after reconnect. The response acknowledges
the request, not radio readiness. No power-off command is exposed. Read-only
mode refuses this action. Disconnect or another connection selection cancels it.

The connection panel's **Wake Icom on connect** checkbox persists in the `Icom`
settings document (`wakeOnConnect`, default false). It requests wake only after
identity discovery exhausts. Auto uses the CI-V destination advertised by the
RS-BA1 radio, independently of its editable network name. A custom destination
is respected. An unidentified custom address requires an explicit model in
Connect by IP or `civ wake`; otherwise wake refuses with guidance instead of
guessing standard framing for an IC-9700. Supported factory destinations from
the network record may select a framing hint. Model identity and transmit
capabilities still come only from the subsequent `19 00` reply.
Connection advice/progress uses the connection panel while it is open;
mid-session advice uses the status bar. Temporary messages keep the existing
Connect control visible and restore its normal position when the message clears.
The post-wake reconnect disables another wake and expires after 20 seconds;
IC-705 and IC-7300MK2 reconnect after one second and probe identity each second
until it arrives; IC-9700 retains its measured ten-second pre-reconnect delay. Radio configuration
settings are not modified. IC-705 and IC-7300MK2 use their documented `18 01`
command with standard framing; IC-9700 retains its measured extra FE prefix and
E1 controller. Live network wake for the first two still requires hardware
validation. Network control must remain reachable: an offline Wi-Fi interface
cannot receive a wake command.

### `controls`

The CI-V control and meter registry, joined against what is actually wired.
**Icom only** — other families answer "no control registry".

This exists because a half-wired control is indistinguishable from a working one
by inspection. The RF-gain slider drove the *preamp* for weeks; three filter
buttons reached one filter in AM and one in CW; the ADC-overflow meter was
polled, answered, and silently dropped every reply. Each was found by an operator
noticing a wrong number, one control at a time. This verb answers for all of them
at once.

**`controls map`** — every CI-V message the backend names, with its wire address,
raw and seam ranges, the seam verb it maps to, the UI control that drives it, and
what it has actually done this session. Read-only; works with no radio attached.

The `freq` row's `neutralRange` is the identified model's tuning envelope from
the model table: the span of that model's published receive ranges across every
version, gaps included. It reads `0..0 Hz` until the radio identifies itself as
one of these models, and stays there for a CI-V model ID the table doesn't know.

| Model | `freq` range |
|---|---|
| IC-705 | 30 kHz–470 MHz |
| IC-7110 | 30 kHz–450 MHz (readback envelope across all regions) |
| IC-7300, IC-7300MK2 | 30 kHz–74.8 MHz |
| IC-7610, IC-7760, IC-7850/7851 | 30 kHz–60 MHz |
| IC-9700 | 144 MHz–1.3 GHz |
| IC-905 | 144 MHz–10.5 GHz (10 GHz needs the CX-10G) |

The IC-7110's 450 MHz top comes from its US profile and is not
hardware-confirmed. On the IC-7110, the selected region's profile limits tuning.
Other rows, including the transmit frequency readback, keep their declared
ranges.

For Icom, `supported`, `profileFeature`, `profileEvidence`, and `profileSource`
describe the effective active-model row; an unsupported row is declaration
inventory, not a claim that the radio accepts it. Core controls and scope on a
scope-capable discovered model can be reachable with `profileEvidence: "none"`:
the former is the backend's model-neutral CI-V floor and the latter matches the
identity geometry already used by scope startup. Evidence remains independent
so neither is presented as guide- or live-attested.

```json
→ {"cmd":"controls","args":"map"}
← {"ok":true,"controls":"map","result":[
   {"id":"_diagnostics","framesObserved":591,"controlsSeen":26,"controlsSent":2},
   {"id":"rf.gain","civ":"14 02","plane":"pan","encoding":"level255",
    "wiring":"both","rawRange":"0..255","neutralRange":"0..100 %",
    "seamVerb":"setPanRfGain","uiTarget":"panRfGainSlider","readAtConnect":true,
    "sentThisSession":true,"seenThisSession":true,"gap":"",
    "note":"PERCENT, not dB — the register has no published decibel mapping."},
   {"id":"af.gain","civ":"14 01","wiring":"decode-only","seamVerb":"",
    "uiTarget":"sliceAudioGainSlider",
    "gap":"readable but not settable — no seam verb reaches this register"}]}
```

`wiring` is the declared state — `both`, `send-only`, `decode-only` or
`declared-only` (a constant with no call sites at all). `gap` names the problem
in words when there is one, so a caller can sort by it. `sentThisSession` and
`seenThisSession` are *observed*, not declared: a row claiming `both` that has
never been seen after a full connect is the interesting case. The
`_diagnostics` row separates "the radio is silent" from "the registry matches
nothing" — without it an all-false `seen` column is ambiguous.

**`controls meters`** — the 0x15 meter registry with each meter's scale, poll
interval, and **how long ago it last produced a reading**.

```json
→ {"cmd":"controls","args":"meters"}
← {"ok":true,"result":[
   {"id":"SLC:LEVEL","civ":"15 02","unit":"dBm","range":"-140..-10",
    "pollMs":100,"when":"rx-only","visible":true,"ageMs":142,"status":"LIVE"},
   {"id":"RAD:OVF","civ":"15 07","unit":"Percent","range":"0..1",
    "pollMs":500,"when":"rx-only","visible":true,"ageMs":-1,
    "status":"NEVER FED — defined and no reading has ever arrived"}]}
```

Age is the point. A meter that is defined and never fed renders as a real
instrument reading a quiet band, which is worse than a missing one; a definition
alone proves nothing. `IDLE` distinguishes a transmit-only meter that is
correctly quiet while receiving from one that is broken.

**`controls scrub [id|plane]`** — the linkage check. Drives every settable
control through its seam verb **at its current value**, then verifies that the
exact frame reached either the wire or the CI-V scheduler. Nothing on the radio
moves. Because dispatch is asynchronous, finish a scrub by polling
`civ scheduler` until `idle:true`; no increase in `timeouts` proves every
admitted command completed its dispatch/readback transaction.

```json
→ {"cmd":"controls","args":"scrub"}
← {"ok":true,"result":{"checked":25,"linked":17,"broken":0,"notTested":8,
   "rows":[{"id":"rf.gain","civ":"14 02","seamVerb":"setPanRfGain",
            "reachedWire":false,"reachedScheduler":true,"status":"LINKED",
            "verdict":"the seam verb admitted this exact command to the CI-V
                       scheduler; wait for `civ scheduler` idle with no new
                       timeout to prove dispatch and readback"},
           {"id":"rit.offset","civ":"21 00","status":"NOT-TESTED",
            "verdict":"no safe way to re-assert this without changing the
                       operator's setting — not a fault, not a pass"}]}}
```

Three outcomes, not two. `NOT-TESTED` is a real state — a control the scrub
could not drive without changing the operator's setting — and collapsing it into
either pass or fail would misreport it.

On models with FM tone readback, `freq` requires current frequency and mode
reports. In FM, the radio must also confirm that tone access is off and
the tone transaction must have settled. Otherwise the row is `NOT-TESTED`.
An IC-705 can clear tone access even when CI-V `05` repeats the current
frequency. Acknowledging a tone change does not confirm its resulting value.

`reachedWire` and `reachedScheduler` are deliberately separate. An idle
scheduler with unchanged timeout count promotes the latter from accepted work
to completed wire/readback proof without making the synchronous scrub block the
application event loop.

The scrub clears the enable-dedupe sentinels first: NR, NB and both notches
suppress an enable that matches what was last sent, which is correct in normal
use and would otherwise swallow exactly the frame being tested. It re-sends the
same value, so the radio still does not move.

**PTT, the antenna tuner and power-off are never scrubbed.** Two of them transmit
and the third powers the radio off over a link that cannot power it back on.

### `link`

Connected-mode AX.25: the terminal (calling side) and the Personal Mailbox
System (answering side). One `link status` returns **both** sides, each with the
full data-link snapshot.

```json
→ {"cmd":"link","action":"status"}
← {"ok":true,
   "terminal":{"myCall":"KI6BCJ-7","mode":"command","connected":false,
               "connecting":false,"peer":"","summary":"Disconnected — KI6BCJ-7 ready",
               "txBytes":0,"rxBytes":0,
               "link":{"state":"disconnected","peer":"","local":"KI6BCJ-7",
                       "vs":0,"vr":0,"unacked":0,"sendQueueBytes":0,
                       "retries":0,"maxRetries":8,"sessionMs":0,
                       "t1Ms":12579,"t3Ms":125790,"idlePollArmed":false,
                       "paclen":64,"baud":300,"preambleFlags":80,
                       "modelIFrameMs":4577,"modelRttMs":8386,
                       "recommendedT1Ms":12579,"t1TooShort":false,
                       "rtt":{"samples":0,"lastMs":0,"minMs":0,"avgMs":0,"maxMs":0},
                       "counters":{"iSent":0,"iResent":0,"iRcvd":0,"iDropped":0,
                                   "rrRcvd":0,"rnrRcvd":0,"rejRcvd":0,"rejSent":0,
                                   "rejRecoveries":0,"t1Timeouts":0,"t2Acks":0,
                                   "t3Polls":0,"frmrRcvd":0,"invalidNr":0,
                                   "infoBytesSent":0,"infoBytesReceived":0}}},
   "pms":{"enabled":true,"listen":"KI6BCJ-10","alias":"","callerConnected":false,
          "caller":"","messages":0,"idleTimeoutMs":600000,
          "timing":"T1 12579 ms, T3 125 s, paclen 64, idle timeout 10 min",
          "link":{ ...same shape... }}}
```

> ⚠️ **`link connect`, `link disconnect` and `link pms on` key the transmitter**
> and are refused unless the app was launched with
> `AETHER_AUTOMATION_ALLOW_TX=1` — the same rail as a keying `invoke`. A SABM, a
> DISC, and a mailbox that answers callers and beacons are all RF. `link pms off`
> is ungated because stopping the mailbox never keys, and `link status`,
> `link mycall`, `link listen` and `link alias` never transmit.

- **`link status`** (or bare `link`) — the block above, read-only.
- **`link mycall <call>`** — set the terminal callsign (persisted).
- **`link connect <call> [via <digi>[,<digi>]]`** ⚠️ — dial a BBS. Routed through
  the terminal's own `CONNECT` parser, so VIA paths and callsign validation
  behave identically to a typed command. Returns `ok:false` if MYCALL is unset,
  a session is already up, or the parser rejected the callsign.
- **`link disconnect`** ⚠️ — graceful DISC. Twice in a row is a hard drop that
  transmits nothing, which is the escape hatch when a DISC retry storm is
  keying for its full N2 budget.
- **`link listen <call>` / `link alias <call>`** — the mailbox's listen and
  vanity callsigns (persisted). The mailbox cannot be enabled without a valid
  listen callsign.
- **`link pms on`** ⚠️ **`| off`** — start/stop the mailbox. `on` is gated: a
  listening mailbox answers callers and beacons on its own, which is
  transmitting without a human in the loop. Like `modem on`, this **verifies**
  the state took: a mailbox with no listen callsign silently unchecks itself,
  and the verb reports that as an error naming the fix.

**`t1TooShort` is the headline field.** It is true once the link has measured
round trips at or beyond its own T1 — meaning the timer expires before the ack
can physically arrive, and no channel improvement will help. It is the same
verdict the `aether.ax25.link` log marks as `T1_TOO_SHORT`, exposed so a bridge
test can assert on it directly instead of scraping the log. `modelRttMs` is what
the airtime model predicts for the current profile and paclen; comparing it with
`rtt.avgMs` is how you tell whether the model matches the air. See
[`HFMODEM.md`](HFMODEM.md).

Bare-line forms: `modem profile hf300`, `modem on`, `modem digi status`,
`modem digi on`, `modem digi beacon`, `link status`,
`link mycall KI6BCJ-7`, `link connect N0BBS-1 via WIDE1-1`, `link pms on`.

---

## Transmit verbs ⚠️ (gated)

These verbs **key the live transmitter** and are refused unless the app was
launched with `AETHER_AUTOMATION_ALLOW_TX=1` (the same rail as a keying `invoke`).
The exception is [`transmit`](#transmit), which sets drive and never keys: it
needs no TX permission, and the power ceiling bounds it (#5851).
A force-unkey watchdog (`AETHER_AUTOMATION_TX_MAX_MS`, default 20 s) drops an
automation-originated continuous key that runs too long, and the bridge
force-unkeys its own active TX lease on stop. Merely enabling TX permission
does not apply this timeout to operator, DAX, or TCI transmissions. The lease
covers the key-up an accepted action causes directly (allowing ~2 s for a
deferred click); a bridge action that only *arms* a long-fuse feature — the
WSPR beacon waits for the next even UTC minute, then keys for 111.6 s — is not
claimed, so that transmission runs to completion under the feature's own
timers rather than being cut at `TX_MAX_MS`. **Verify the
TX antenna is your dummy load before keying** (`get slice tx txAntenna`, or set
it with `slice txant ANT2`). Unkey/stop sub-actions are always allowed.

### `key`
PTT / MOX keying via `RadioModel::setTransmit` — the exact path the space-bar PTT
filter and the `mox_toggle` shortcut take, which `invoke` can't reach.

```json
→ {"cmd":"key","action":"ptt","value":"on"}    # gated
← {"ok":true,"key":"ptt","state":"on"}

→ {"cmd":"key","action":"ptt","value":"off"}   # always allowed
← {"ok":true,"key":"ptt","state":"off"}
```

`key ptt on|off` keys/unkeys (also `press`/`release`, `1`/`0`). `key mox` is a
**toggle**: keyed → unkeys (allowed), idle → keys (gated). Keying arms the
force-unkey watchdog.

### `cwx`
Drive the CWX CW keyer — the easy repro for post-TX FFT-floor recovery (#3804).

```json
→ {"cmd":"cwx","action":"send","value":"CQ TEST DE W1AW"}   # gated
← {"ok":true,"cwx":"send","chars":15}
```

| `action` | `value` | gated? | effect |
|---|---|---|---|
| `send` | `<text>` | **yes** | key CW for the string (arms the watchdog) |
| `speed` (alias `wpm`) | `<5–100>` | no | set keyer speed |
| `stop` (alias `abort`/`clear`) | — | no | abort the keying buffer |

Stage the slice into a CW mode first (`invoke sliceModeCombo setCurrentText CW`)
for the radio to actually emit.

Every action here emits a `cwx` verb at the radio, so on a connected backend that
declares `hasRadioSideCwKeyer=false` (an HL2, the demo) all three return an error
rather than `ok:true` for work the radio would silently drop:

```json
→ {"cmd":"cwx","action":"send","value":"CQ"}
← {"ok":false,"error":"cwx unavailable: this radio has no radio-side CW keyer (no `cwx` command plane)"}
```

Disconnected it still answers, like every other capability gate here — with
nothing attached there is nothing to be honest about.

### `txtest`
Two-tone TX test signal (for IMD / PA / meter measurements).

On Icom, this path uses **Tune Power**, not RF Power. Stage and verify Tune
Power before `twotone`; neither its percentage nor
`AETHER_AUTOMATION_TX_MAX_POWER` is a watt guarantee. Use the measured-watt and
antenna gates in [`TX_TEST_PROMPT.md`](automation/TX_TEST_PROMPT.md).

```json
→ {"cmd":"txtest","action":"twotone"}   # gated
← {"ok":true,"txtest":"twotone"}

→ {"cmd":"txtest","action":"off"}        # always allowed (alias stop)
← {"ok":true,"txtest":"off"}
```

### `transmit`
Set the transmit drive — `rfpower` (RF Power) or `tunepower` (Tune Power), 0..100.
Not TX-gated: drive never keys, so it needs no TX permission (#5851). What bounds
it is the power ceiling.

The value is additionally **clamped to `AETHER_AUTOMATION_TX_MAX_POWER`**. That
ceiling is enforced elsewhere in `invoke()`'s widget path, keyed on the control's
`markTxSetpoint()` marker, so a verb reaching `TransmitModel` directly would otherwise inherit
no bound at all — on the surface most likely to be feeding a transverter or an
amplifier. When a request is clamped the reply says so rather than quietly honouring
a different number than was asked for.

```json
→ {"cmd":"transmit","action":"rfpower","value":"25"}
← {"ok":true,"transmit":"rfpower","rfPower":25,"tunePower":10}

→ {"cmd":"transmit","action":"rfpower","value":"90"}   # ceiling of 30 in force
← {"ok":true,"transmit":"rfpower","rfPower":30,"tunePower":10,"requested":90,"clampedTo":30}
```

### `atu`
Antenna-tuner control. `bypass` is relay-only (takes the tuner out of circuit so
meters see the raw load) and does **not** transmit; `start` runs a tune cycle that
**keys TX**.

```json
→ {"cmd":"atu","action":"bypass"}   # no TX, always allowed
← {"ok":true,"atu":"bypass"}

→ {"cmd":"atu","action":"start"}     # gated (alias tune)
← {"ok":true,"atu":"start"}
```

### `testtone`
Inject a **client-side test tone** into the TX mic/audio path (frequency Hz +
level dB). It does not key by itself — it only reaches the air if you also key
(which is gated) — so the verb itself is ungated, but it stages a TX signal and
belongs with the transmit group.

```json
→ {"cmd":"testtone","action":"on","value":"1000 -10"}
← {"ok":true,"testtone":"on","freqHz":1000,"levelDb":-10}

→ {"cmd":"testtone","action":"off"}
← {"ok":true,"testtone":"off"}
```

---

### Errors
Every failure is a one-line object: `{"ok":false,"error":"<message>"}` — e.g.
`widget not found: Foo`, `blocked: '…' looks transmit-related …`,
`no slice for selector 'tx'`, `no local radios have been discovered`,
`timed out waiting for radio connection`, `unknown action: x`,
`unknown command: x`.

---

## RigExpert Stick analyzer bring-up

`lab status|devices|connect <index>|sweep <startHz> <stopHz> <intervals> isolated|stop|disconnect`
controls the AetherLab USB proof of concept (RFC #6471). `status`
returns identity, all accepted raw/derived samples, count hypothesis, terminal
state and the last 128 HID reports. `devices` explicitly scans normal-mode
Stick 230, 500, Pro and XPro interfaces. `connect` queries VER/FULLINFO and
requires an identity matching the USB model; it never starts RF.

`model`, `experimental`, `minFrequencyHz` and `maxFrequencyHz` are included in
session and device metadata. `identityVerified` reports whether the session
received a matching VER identity. `supportedModels` lists all four profiles.
Stick 230, 500 and XPro are experimental with hardware testing pending. Limits
are 0.1–230, 0.1–500, 0.1–600 and 0.1–1000 MHz respectively. A Pro profile does
not imply full qualification; the existing limited bench evidence still applies.

Acquisition requires `AETHER_AUTOMATION_ALLOW_LAB_RF=1` on the app process and
an explicit `isolated` token. This permission is separate from radio TX.
Generic invoke/pointer/coordinate automation refuses the Sweep button; use the typed `lab sweep` request. Status, device enumeration and
stop work in observe-only mode; connect, sweep and disconnect are blocked.
Every acquisition attempts `off` and closes USB; reconnect explicitly for the
next sweep. RF-off and station TX interlock remain unproven/unimplemented.

Through MCP, use `bridge_command` with e.g.
`{"request":{"cmd":"lab","action":"status"}}` or
`{"request":{"cmd":"lab","action":"sweep","value":"14000000 14350000 200 isolated"}}`.
The app must be connected to the instrument on the MCP server's host.
See [the implementation and qualification guide](./rigexpert-usb-poc.md).

AetherLab is embedded in the main window. Invoke `aetherLabAction` to open it,
`radioSwitcherAetherLab` in the open **More radios** drawer, or `radioTab_aetherlab`
after first use. Invoke `aetherLabReturn` to stop the analyzer session and
restore the radio workspace. The `titlebar` tab model distinguishes
`kind: "workspace"` / `status: "workspace"` from radio entries, and the radio
retains `linkCarrier` while AetherLab is selected. Discovery lists contain only
radios. Marker labels use stable `aetherLabValue_<sampleField>` object names.

Samples also contain `impedanceMagnitudeOhm`, `impedancePhaseDeg`,
`reflectionMagnitude`, `reflectionPhaseDeg`, `seriesInductanceH`,
`seriesCapacitanceF`, `parallelResistanceOhm`, `parallelReactanceOhm`,
`parallelInductanceH` and `parallelCapacitanceF`. Units are SI in JSON;
non-finite or undefined results are null. The UI formats engineering prefixes.
Raw CSV and device R/X are preserved. Reflection phase and impedance phase are
separate quantities; reflection phase is null at a perfect match.

## Targeting a widget

`grab` and `invoke` resolve a `target` string in this order. Within each match
class, visible/enabled widgets win over hidden duplicate controls; hidden
widgets are only a fallback when there is no visible candidate, and `invoke`
will refuse to drive a hidden widget.

0. **VFO shortcuts** — `"vfo slice 1"` or `"vfo:slice:1"` targets the VFO
   flag for slice 1. `"vfo 1"` or `"vfo:1"` targets the first VFO flag inside
   the `SpectrumWidget` whose `panIndex` is 1, mirroring `grab pan 1`.
   Prefer the slice form when a pan contains multiple VFOs.
1. **Pan-scoped `"pan <index>/<name>"`** — targets a control inside the
   `PanadapterApplet` whose `SpectrumWidget` has that `panIndex`, e.g.
   `"pan 0/Display"` or `"pan 0/displayAutoBlackBtn"`. This is the preferred
   form when multiple panadapters have the same side buttons or Display panel
   object names.
2. **Scoped `"<scope>/<name>"`** — disambiguates a control whose
   `accessibleName` appears in more than one applet (e.g. `"AF gain"` and
   `"Squelch threshold"` exist in **both** `RxApplet` and `PanadapterApplet`).
   `<scope>` matches an ancestor by objectName, class, or accessibleName;
   `<name>` is resolved within that subtree by objectName, class,
   accessibleName, then button text. Use `"RxApplet/AF gain"` vs
   `"PanadapterApplet/AF gain"`, or target an objectName such as
   `"PanadapterApplet/displayAutoBlackBtn"`. Falls through to flat matching if
   it doesn't resolve, so a literal `/` in a name still works.
3. **Exact `objectName`** — the most stable handle. Prefer this.
4. **Class name** — full (`AetherSDR::SpectrumWidget`) or short
   (`SpectrumWidget`). Handy when a widget has no objectName (the panadapter is
   targeted as `SpectrumWidget`).
5. **`accessibleName`** — e.g. `"Panadapter spectrum display"`,
   `"Master volume"`.
6. **Button text** — last resort, e.g. `"Send"`, `"Transmit"`. Lowest priority,
   so a real objectName/accessibleName always wins; first match in tree order.
7. **Visible popup-menu action** — exact `QAction` objectName, visible text,
   tooltip, status tip, or data value. Use `invoke <label-or-data> trigger` to
   choose a menu item.

To find a target: run `dumpTree`, search the JSON for the `accessibleName` or
`class` you want, and use its `objectName` if it has one. Roughly half of
`src/gui/` is annotated with `setObjectName`/`setAccessibleName`; finishing that
backlog (see [`docs/a11y.md`](a11y.md), enforced by
[`tools/check_a11y.py`](../tools/check_a11y.py)) directly improves what you can
target here.

---

## Recipes

**Assert on state (no pixels) — the default.**
```python
tree = bridge.request({"cmd": "dumpTree"})
node = find(tree["roots"], accessibleName="Master volume")
assert node["value"] == "42" and node["enabled"]
```

**Capture for a genuinely-visual check.**
```python
r = bridge.request({"cmd": "grab", "target": "SpectrumWidget", "path": "/tmp/pan.png"})
assert r["ok"] and r["width"] > 0
# then view /tmp/pan.png, or perceptual-diff it against a golden (Phase 3)
```

**Drive a control and confirm the model followed.**
```python
bridge.request({"cmd": "invoke", "target": "sliceModeCombo", "action": "setCurrentText", "value": "USB"})
assert bridge.request({"cmd": "get", "model": "slice", "selector": "active", "property": "mode"})["value"] == "USB"
```

**Snapshot → act → assert** (the loop you already use for web work): snapshot
with `dumpTree`/`get`, drive the change with `invoke`, then `get` (or another
`dumpTree`) and assert the `value`/model field changed. Keep transmit out of the
loop — the guard blocks it, and so should your scenarios.

Prefer **structural** assertions (`dumpTree` values) over screenshots wherever
possible — they're exact, fast, and identical across OSes. Reserve `grab` +
image comparison for assertions that are *inherently* visual (did the waterfall
actually paint? is the layout right?), because a live spectrum is
non-deterministic noise and won't golden-match until replay mode (Phase 2)
lands.

### Workspace pan-layout proof

`workspace pan-layout <id>` drives the same production path as selecting a
panadapter layout in the UI. It persists `PanadapterLayout`, creates or removes
pans to reach the layout's count, and reflows Workspace Canvas pan rectangles
when canvas mode is enabled. Valid IDs are `1`, `2v`, `2h`, `2h1`, `12h`,
`3v`, `2x2`, `4v`, `3h2`, `2x3`, `4h3`, and `2x4`.

Pan creation and removal settle asynchronously. The initial reply includes
`layout`, `targetPanCount`, active-main `panCount`, global `globalPanCount`,
and `settling`. When a smaller layout's close is refused (a keyed TX pan, a pan
another client owns), the shrink stops there and no earlier pan closes in its
place. `layout` and `targetPanCount` then describe the layout actually applied
to the pans that remain, which is also the `PanadapterLayout` that is saved;
`layout` is the previous layout when nothing closed. Poll `workspace status` until the active main surface has the
target pan count before asserting its live rectangles. Floating pans and pans
on extra surfaces are outside that count and remain untouched. To prove the
rectangles persisted, disable and re-enable canvas mode (or restart with the
same isolated settings profile) and assert the replayed geometry. This action
returns an error before mutation when the target cannot fit within the radio's
receiver capacity. It never enables transmit and remains available without
`AETHER_AUTOMATION_ALLOW_TX`.

---

## Gotchas

- **Off by default.** No `AETHER_AUTOMATION` → no server, zero overhead, no
  socket. This is intentional; never enable it in a shipped build.
- **`invoke` can't key the radio.** Transmit controls are refused unless
  `AETHER_AUTOMATION_ALLOW_TX=1` — see [TX safety](#tx-safety). Don't disable the
  guard just to get a test green.
- **`get` needs a model.** It reads the active-session `RadioModel`; fields are
  empty/zero until a radio connects. Run it once connected, or assert on
  `connected` first.
- **GPU panadapter capture.** `SpectrumWidget` is a `QRhiWidget` when built with
  `AETHER_GPU_SPECTRUM` (the default). The bridge uses
  `QRhiWidget::grabFramebuffer()` for raw `SpectrumWidget`/`grab pan` captures
  because plain `QWidget::grab()` returns an empty surface for a GPU widget.
  For screenshots that must include child overlays such as VFO flags, use
  `grab pan-visible <index>`.
- **Live spectrum isn't golden-able.** Pixels off a live radio are noise.
  Deterministic visual diffs need the recorded-fixture replay mode (Phase 2).
- **Stale socket after a crash.** On a hard kill the C++ destructor may not run,
  leaving the socket + discovery file behind. This self-heals: the next launch
  clears the stale socket (`removeServer`) and rewrites the discovery file.
- **Geometry is global.** `geometry` is in screen coordinates (via
  `mapToGlobal`), so it correlates with computer-use/screenshots if you ever
  cross-check.

---

## Roadmap (issue #3646)

| Phase | Adds | Status |
|---|---|---|
| 0 | `dumpTree` + `grab` over `QLocalServer` behind `AETHER_AUTOMATION` | **done** |
| 1 | `invoke <target> <action>` (TX-guarded) + `get radio\|slice\|pan` model snapshots | **done** |
| 2 | Replay/fixture mode (recorded VITA-49 FFT + meters) → deterministic panadapter without hardware | planned |
| 3 | CI E2E matrix: `QT_QPA_PLATFORM=offscreen` + agent scenarios + per-OS perceptual golden diffs | planned |
| 4 | Computer-use / VNC kept as the *exploratory* tier (real GPU/WM smoke), not the regression backbone | planned |

## Source

- Server: [`src/core/AutomationServer.h`](../src/core/AutomationServer.h) /
  [`.cpp`](../src/core/AutomationServer.cpp)
- Startup wiring: [`src/main.cpp`](../src/main.cpp) (after `window.show()`)
- Driver: [`tools/automation_probe.py`](../tools/automation_probe.py)
- Validation sweep: [`tools/automation_validate.py`](../tools/automation_validate.py)
  — records → 3-value scale probe (with circular/wrapping classification) →
  model cross-check → restore, over every value-bearing applet control;
  scoped-targets duplicates, skips disabled + keying controls, and prints a
  findings table with timing. The reusable form of the QA sweep.
- Log category: `lcAutomation` (`aether.automation`) — toggle in Help → Support.

---

## Verb registry (auto-generated)

The complete registry, generated from the `add(...)` table in `AutomationServer.cpp` by `tools/gen_bridge_docs.py`. CI fails if this drifts from the code.

### ANAN droop calibration

`droopcal status|start|stop|apply|discard` requires a connected ANAN backend
with `hostDroopCalibration`. Other families refuse the request before any
backend call. `start` measures RX1's noise floor across ANAN's six DDC
rates; use an antenna termination as described in Radio Setup → Droop
Correction. `stop` keeps the partial result, `apply` installs and saves it,
and `discard` drops the staged measurements.

The calibrator is owned by `AnanBackend`, not shared `RadioModel`. The dialog
and bridge use `invokeExtension("anan", "droop.<action>")`; synchronous replies
carry `running`, `rateIndex`, `totalRates`, `hasResult`, `percent`, `message`,
and `corrections` (per-rate `rateKsps`, `minDb`, `maxDb`). Progress uses
`extensionStatus("anan", "droop", fields)` with the same fields. Disconnect
stops the sweep without issuing a restoration rate change. No calibration
code changes RX audio or keys TX. Physical-radio persistence validation is
still a separate radiocert task.

### `interlock probe`

`interlock probe source=MIC,VOX [vox=0|1] [owner=local|other]` runs the same
TX-state reconciler used by incoming interlock status, with an isolated
`TransmitModel`. It constructs no radio model, backend, transport or device,
and never touches the active session or its GUI/audio/serial outputs.

The result includes snapshots for requested, transmitting, bare VOX, empty
source and READY phases; local transmit/audio-gate state edges; and captured
command/keying intents. `source=` explicitly selects an empty source. Sources
are limited to 128 uppercase ASCII letters, digits, underscores and commas;
unknown tokens are allowed so exact-token refusal can be tested. Duplicate or
unknown options are rejected. `owner` is an input to the ownership policy,
not a claim that a real radio was tested. The diagnostic requires no TX
permission and cannot create an operator intent or send a command. It also
works in **Observe only** mode; the configured access token is still required.
Other `interlock` actions remain blocked in observe-only mode.

This provides isolated client reconciliation evidence. Status parsing,
ownership-handle mapping and cached-source lifecycle are covered by the
socket-free production-router tests; live firmware, visible GUI meters and
audio devices require separate hardware validation.

<!-- BEGIN GENERATED VERB TABLE (tools/gen_bridge_docs.py) -->
<!-- Do not edit by hand — run tools/gen_bridge_docs.py. 85 verbs. -->

| Verb | Aliases | Description |
|---|---|---|
| `agentActivity` | — | Report operator-visible activity on a held connection (JSON text, empty to release) |
| `ping` | — | liveness check → app + version + build identity + whether a token is required |
| `verbs` | — | list every bridge verb with aliases and help (this table) |
| `dumpTree` | — | serialize the full widget tree as JSON (action accessibility adds audit fields) |
| `repaintScheduling` | — | repaintScheduling <on\|off> — compare display-paced window repaint delivery; does not change radio state |
| `floors` | — | per-pan measured noise + display floor (dBm) |
| `gauge` | `gauges` | gauge [<target>] — value, peak and painted fraction of one gauge, or every gauge when no target is given |
| `text` | `getText` | text <target> — full plain text of a QTextEdit/QPlainTextEdit view |
| `grab` | — | grab <target\|pan\|pan-visible [index]> [path] — PNG capture |
| `close` | — | close <target> — close the target's top-level window |
| `hover` | — | hover <target> [leave] — synthetic mouse hover |
| `tooltip` | — | tooltip <target> [hide\|text…] — force-show a native tooltip |
| `cell` | — | cell <target> <row> <col> — read an item-view cell: text, tooltip, selection |
| `scrollTo` | `ensureVisible` | scrollTo <target> — scroll a widget into its scroll-area viewport |
| `drag` | `mouse` | drag <target> <dx> <dy> — synthesize press→move→release |
| `wheel` | `scroll` | wheel <target> <x> <y> <steps> [modifiers] — synthesize a wheel event (positive steps = scroll up); drives wheel VFO tuning |
| `dragAt` | — | dragAt <target> <x> <y> <dx> <dy> [control\|meta\|shift\|alt,...] |
| `gesture` | — | gesture <begin\|move\|end\|cancel\|status> — phaseful pointer gesture |
| `showMenu` | `openMenu` | showMenu <target> — pop a button's drop-down menu |
| `contextMenu` | — | contextMenu <target> [x y] — Qt context-menu path |
| `rightClick` | — | rightClick <target> [x y] — mousePressEvent menu path |
| `hitTest` | `hittest` | hitTest <target> [x y] — read-only widget-owner probe |
| `doubleClick` | `doubleclick`, `dblClick` | doubleClick <target> [x y] — double-click a widget (centre by default) |
| `doubleClickAt` | `doubleclickat`, `dblClickAt` | doubleClickAt <x> <y> \| doubleClickAt <target> <x> <y> — coordinate double-click |
| `clickAt` | `clickat` | clickAt <x> <y> \| clickAt <target> <x> <y> — TX-guarded coordinate click |
| `invoke` | — | invoke <target> <action> [value…] — drive a control (TX-guarded) |
| `get` | — | get <model> [selector] [property] — live model snapshot; get eqstats [selector] [reset] reports Client EQ paint/cache counters |
| `daxTx` | `daxtx` | daxTx <take\|release\|status> — this client's DAX TX stream ownership; never keys TX |
| `meterwindow` | — | meterwindow <start [duration_ms]\|status\|stop> — bounded meter ages and unrounded peaks; never keys TX |
| `connect` | — | connect <list\|profiles\|profile stations\|operators <id>\|show\|hide\|local\|ip\|wait> [args] |
| `disconnect` | — | disconnect from the radio |
| `txtest` | — | txtest <twotone\|off> — TX-gated test signal |
| `atu` | — | atu <bypass\|start> — antenna tuner (start is TX-gated) |
| `slice` | — | slice <action> [args] — slice lifecycle/config (see doSlice) |
| `notch` | — | notch <list\|add\|set\|remove\|enable> [args] — manual notch filters (add <freqMhz> [widthHz]; set <id> [freq=<mhz>] [width=<hz>]; remove <id>; enable <0\|1>) |
| `interlock` | — | interlock probe source=<tokens> [vox=0\|1] [owner=local\|other] — isolated production TX-state reconciliation; no radio or device access |
| `gps` | — | gps <fixture\|fixfixture\|clearfixture> [profile\|fix] — disconnected GPS test data |
| `waveform` | — | waveform <start\|stop\|unregister\|resync> [args] — digital-voice service |
| `tune` | — | tune <mhz> [sliceId] — set a slice frequency (default: the active slice) |
| `freqcal` | — | freqcal [get\|set <ppb>\|from_vfo <reference_mhz>\|reset] — manual frequency calibration (radios that cannot calibrate themselves) |
| `bandscope` | — | bandscope [status\|on\|off] — Hermes-Lite 2 wideband bandscope gate (endpoint 0x04); uncalibrated pre-DDC ADC headroom, reported in `health` |
| `droopcal` | — | droopcal [status\|start\|stop\|apply\|discard] — ANAN-G2 DDC droop calibration sweep (radios with a measured DDC edge droop) |
| `targettune` | — | targettune <mhz> — absolute tune through band-stack preselection |
| `memory` | — | memory activate <index> [panId] \| list\|get\|create\|update\|delete — manage saved channels |
| `cwx` | — | cwx <send\|speed\|stop> [args] — CWX keyer (send is TX-gated) |
| `sim` | — | sim <swr\|dropslice\|stallscope\|disconnect\|malformed\|clear> [arg] — demo fault injection (RFC #4288; only valid when the demo is connected) |
| `record` | — | record <start\|stop\|status\|path\|dir> [args] |
| `testtone` | — | testtone <on\|off> [freqHz levelDb] |
| `pan` | — | pan <create\|add\|remove\|close\|center\|range\|rfgain\|autorfgain\|float\|dock> [value] — float/dock drive PanadapterStack's real reparent path (#4864); autorfgain takes on\|off, 'mode <bandscope\|ramp\|probe\|binary>' for which control law, or 'floor <dB>' for how far below the operator's own RF gain an automatic control may go |
| `workspace` | — | workspace <status\|enable\|disable\|edit\|place\|list\|switch\|create\|bind\|import-floats\|pan-layout\|palette\|window\|move\|add> — the canvas, its workspaces and its extra windows as data; arg shapes in docs/automation-bridge.md (#4887 ph4/ph6/ph7) |
| `layout` | — | layout <rearrange <id>\|get> — splitter layout exerciser |
| `scale` | — | scale [pct] — report/persist the UI scale factor |
| `panmessage` | — | panmessage <add\|remove\|clear\|list> <pan> [id timeout [tone=…] title\|detail] |
| `dss` | — | dss <snapshot\|reset\|inject\|scrollback\|live> [pan] [args] |
| `streams` | — | streams [radio\|inventory\|resync\|refresh\|reset] — stream diagnostics |
| `lab` | — | lab <status\|devices\|connect index\|sweep startHz stopHz intervals isolated\|stop\|disconnect> — RigExpert Stick USB PoC (RF requires AETHER_AUTOMATION_ALLOW_LAB_RF=1) |
| `devices` | — | devices <list\|ulanzi\|ulanzi-start\|ulanzi-stop> — external-device diagnostics and lifecycle control |
| `modem` | `aethermodem` | modem <status\|profile hf300\|profile vhf1200\|on\|off\|preamble <flags\|auto>\|digi [status\|on\|off\|beacon]> — AetherModem demod profile, TXDELAY, RX tap, WIDE1-1 fill-in digipeater, and decoder health |
| `link` | `ax25` | link <status\|connect <call> [via <digi>]\|disconnect\|mycall <call>\|listen <call>\|alias <call>\|pms on\|off> — connected-mode AX.25 terminal + mailbox, with measured RTT vs configured T1 |
| `memprofile` | — | memprofile <snapshot\|start\|sample\|status\|report\|samples\|stop\|reset> [intervalMs maxSamples] |
| `tci` | — | tci start\|status\|stop\|send\|trace\|monitor\|routes [@id] [rx=N] — TCI simulator (multi-client: @id names a client, rx=N its audio_start receiver) and protocol diagnostics |
| `audioCapture` | — | audioCapture <start\|stop\|status\|read\|probeNr2Stereo\|probeDspStereo> [args] — RN2 probe accepts rate=Legacy24k\|Native48k output=PreserveRxStereo\|ProcessedMono blocks=<frames,...> |
| `txwaterfall` | — | txwaterfall <on\|off> — show keyed TX in the waterfall |
| `liveness` | — | liveness — per-class data ages and the producer->consumer meter join |
| `civ` | — | civ <wake <model-id-hex> <address-hex>\|send <hex>\|trace [all]\|profile\|dualwatch on\|off\|scopesource main\|sub\|scopepreset <range> <slot> [lower-Hz upper-Hz]\|scopeslot <receiver> <slot>\|session\|scheduler\|incident> — CI-V inject, frame trace, receiver profile, lease/scheduler health, or last incident (Icom; send is TX-gated) |
| `controls` | — | controls <map\|meters\|scrub [id\|plane]> — the CI-V control and meter registry joined against what is actually wired, and a linkage check that drives every settable control without moving any of them (Icom) |
| `radiocert` | — | radiocert <tune\|rx\|tx\|meters\|all\|persist> [freqMhz] [sql=<MHz>] [tone=<dBFS>] — bring-up diagnostic; sql= is the steady carrier the meters squelch-scale stage measures; tone= is the rf and meter-scale stages' test-tone level (default -20, -60 to -3); persist is a read-only snapshot for tools/radiocert_persist.py (tx/meters key) |
| `transmit` | — | transmit <rfpower\|tunepower> <0..100> — transmit drive (bounded by the power ceiling) |
| `key` | — | key <ptt on\|off \| mox> — semantic keying (TX-gated) |
| `station` | — | station <name> — set the GUI-client station name |
| `resize` | — | resize <w> <h> [target] — resize a window |
| `window` | — | window <maximize\|restore\|minimize\|fullscreen> [target] |
| `titlebar` | — | titlebar <selectRadio <id>\|showRadioMenu <id>\|showDiscovery\|minimize\|maximize\|close> — drive the unified title bar's own controls |
| `applet` | — | applet <dock <left\|right>\|float <on\|off>\|show\|hide\|state> — drive the applet panel's dock side, floating and visibility |
| `shortcut` | — | shortcut <id> — fire a ShortcutManager/MIDI action (TX-gated) |
| `keyevent` | — | keyevent <press\|release> <action-id\|key-seq> — inject a real key edge through the app event filter (momentary shortcuts only — PTT hold, and the CW keys once bound: their ids ship unbound, so KeyInjectUnbound until the operator binds them in Configure Shortcuts; press is TX-gated; a literal Tab/Backtab moves focus yet reports consumed) |
| `midi` | — | midi cc <0-127> — inject a learned VFO Tune Knob CC event |
| `menu` | — | menu list \| open <name> — menu-bar menus |
| `whoami` | — | bridge instance info: pid, socket, label, station, txAllowed |
| `health` | — | backend health snapshot — what the RADIO reports, not what was asked for |
| `telemetry` | — | telemetry target <ip\|off> — aim a discovered radio's offline health source WITHOUT connecting (read-only) |
| `log` | — | log <categories\|get\|set\|reset\|tail\|subscribe\|unsubscribe> [args] |
| `mark` | — | mark <text> — timestamped annotation in the log ring |
| `net` | — | net list\|get\|add\|edit\|delete\|open — manage local net reminders |
| `qrz` | — | qrz <status\|cached\|lookup\|spottext> [args] |

<!-- END GENERATED VERB TABLE -->

---

## Suggested verbs

Gaps found while proving a feature against real hardware, kept here so the next
person hits a note instead of the wall.

### Memory file transfers

The structured memory tools manage individual channels. The GUI currently
owns CSV import and export through native file dialogs. CHIRP export and a
bulk file preview/apply workflow are tracked separately from these actions.

### Persist observation and FFT provenance limits

Applet scenario and per-control outcomes combine model samples and widget samples.
Every widget sample is retained: a later matching value cannot conceal an earlier
mismatch. A failed or unobserved seed presentation makes later retention
inconclusive even after convergence. Hidden, disabled, ambiguous, missing, and
unselected EQ controls remain presentation gaps; observation never selects a page
to repair them. The Markdown report uses these combined outcomes.

The FFT no-echo repair covers Average and FPS only. Weighted averaging and
waterfall rate still follow their existing radio-publication paths; this change
does not establish whether their setters echo on every firmware version.
The aetherd panadapter resource exposes the same Average/FPS request provenance
and last radio publications as the bridge, including same-value confirmations.

### Advanced radio DSP observations

`get slice <id>` includes `advancedDsp`, with 17 neutral parameter names
(`nrDelay`, `nrWindow`, `nrIsdft`, `nrAdapt`, corresponding `anf*`,
`nrlDelay`/`nrlTaps`/`nrlLeakage`, corresponding `anfl*`, `anftMinDb`,
`anftToneDiff`, `nrfWindow`). Unobserved values are JSON null. Mode choices are
canonical strings; numbers are validated radio reports. Requests do not update
these observations. Open the DSP tab and click `advancedDspButton` to show
`advancedDspControls`. Select an algorithm by its tab label on `advancedDspAlgorithm`.
For each parameter, `nrDelayConfirmed`, `nrDelayEditor`, `nrDelayApply` and
`nrDelayError` illustrate the naming pattern. Editing alone sends no command.
Apply requests one field on the current owned slice. The radio, mode, session
and entitlement checks still apply.

### VOX shortcut admission probe

With an isolated demo app launched using `AETHER_AUTOMATION_NO_TX=1` and
connected explicitly to `DEMO-0001`, run:

```sh
python3 tools/automation_vox_guard.py --socket /tmp/aethersdr-vox-probe
```

Pass the actual explicit socket path for your instance. This opt-in probe uses
the running app's production shortcut registration and dispatcher and requires
the specific TX-safety refusal; an absent main window is a failure. It sends no
keying command. `phone_applet_vox_disarm_test` separately checks permission-free
disarm from an armed model, aliases, refused arming, and native widget input
without starting a socket server.
