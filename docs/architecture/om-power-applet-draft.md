# OM Power applet and peripheral integration (RFC #7650)

The applet integrates the native protocol and TCP connection layers, optional CAT frequency reporting, operator-specific output calibration and meter statistics. Fault history is not implemented.

## Integration

- `OmPowerApplet` uses `CanonApplet`, `HGauge`, shared amplifier styles and
  `ThemeManager`. The applet is registered in the Amplifiers category.
- Radio Setup / Peripherals stores the manual endpoint in the existing
  peripheral settings structure. The default TCP port is 10001. Connection
  and automatic reconnect use the connection layer.
- `MainWindow_Wiring.cpp` connects telemetry, radio state, command requests
  and recovery to the applet. The radio meter supplies drive power in watts.
- The physical PTT line is unchanged. No radio key-up command is introduced.

## Presentation

The output meter displays raw samples (0–127) or explicitly labelled calibrated estimates in watts when an operator calibration is active.
Unavailable readings show `--` without changing the meter footprint.
Drive is a separate 0-100 W display. Stale mode is labelled last known.
TCP ONLINE does not imply amplifier power-on. Active command buttons follow
fresh reported state rather than the last click. Active fills are softened
using theme colors, with three-pixel borders; inactive controls retain a
neutral background and colored outline. A latched fault flashes the reset
control. No physical OFF state is inferred from silence or an acknowledgement.
ACT/AVG/PEAK/MAX are computed from the current valid sample stream. Calibration, scale and CSV import/export are operator-configurable. The applet bar refreshes when OM availability changes.

## Command and recovery policy

The five command buttons issue direct operator requests, without an extra
arming step. Eligibility is checked against radio state, telemetry, pending
command and storage state. The connection layer rechecks before writing.
Power-on is an explicit operator request, not an inference from silence.
TX, Tune and unknown or expired radio state block commands. The radio-state
row shows RX, TX, TUNE or UNKNOWN and states that amplifier controls are blocked when appropriate.
The radio-state integration and cached telemetry do not provide an atomic
RF interlock. Independent station protection remains necessary.

See the connection-layer design note for the ten-second response deadline,
bounded Standby/Operate retries, persistent journal and recovery conditions.
No automatic command replay across sessions is allowed. Recovery requires
explicit operator acknowledgement after independent verification of the
actual amplifier state. Acknowledgement does not send an amplifier command.
Do not delete the command journal to bypass uncertain state.

## Verification and limitations

The registered socket-free tests cover protocol decoding, CAT replies, connection/state gating, calibration, meter configuration, statistics and CSV. Positive interaction with actual firmware and the visual applet are verified through the running application's Automation Bridge and real hardware, not a synthetic amplifier peer. OM2500A and physical Reset Fault remain untested. No hardware safety certification is claimed.
