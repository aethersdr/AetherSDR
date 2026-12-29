---
title: "AetherPD"
slug: "/aetherpd"
description: "Install and control independent on-radio predistortion using DAX IQ feedback."
status: "Experimental, bench qualification in progress"
applies_to: ["FLEX-8600"]
platforms: ["Linux", "macOS", "Windows"]
---

:::info[Status]

**Status:** Experimental, bench qualification in progress · **Applies to:** FLEX-8600 · **Platforms:** Linux, macOS, Windows

:::

AetherPD runs predistortion on the radio using DAX IQ feedback. It is independent
of [Tailscale Remote Access](./tailscale-remote-access.md): neither service installs,
configures, or replaces the other. AetherPD uses its own local API and control key.
FLEX-6000 support requires separate hardware qualification; an ARMv7 build alone
does not qualify a Linux 2.6 radio.

## Requirements

- A verified AetherPD package matching the radio model and firmware.
- Persistent system-keychain support on the computer performing installation.
- A calibrated sampler/attenuator feedback path that protects the radio's RX input.
- A feedback pan owned by your connection, with **IQ Ch 1** through **IQ Ch 4** assigned.
- Stock radio APD disabled while using AetherPD.

AetherPD uses **DAX IQ**, not DAX audio. Opening its windows, installing the
service, selecting a feedback pan, and starting a session do not key the radio.

## Setup

1. Open **Tools → Waveforms... → Install... → AetherPD**.
2. When a matching package is available, AetherSDR automatically prepares its
   installation plan. Review the target radio, firmware, changes and package
   identifiers. Resize the window or scroll the plan to read all changes.
3. Choose **Approve** to save the new AetherPD credential and
   begin installation. Until approval, no upload or credential write starts.
4. Keep AetherSDR running until the result and temporary-installer cleanup are
   reported.
5. After the radio confirms installation, find **AetherPD** under **Installed
   Waveforms** and choose **Configure…**.

**Cancel** dismisses the installation window and requests cancellation of pending
work. If installation has already started on the radio, cleanup may continue after
the window closes; cancellation does not guarantee rollback.

The installer temporarily receives administrative control to install the verified
payload and fixed boot/session helpers. Temporary delivery components are removed;
the fixed helpers remain for reboot and local IQ setup. The control service and
DSP run without host-root privileges. A firmware update may require reinstalling
AetherPD. Installation does not inspect, stop, migrate or remove a Remote Access
container or read its credentials or identity.

The shipping catalogue currently has no qualified releases. A build without a
matching package reports **Installation package unavailable** and cannot approve
an installation. A selected local development package is labelled **not qualified
for production**.

AetherPD appears with a **Type: Service** label. This is informational; use the
adjacent **Configure…**, **Restart**, and **Remove** buttons for actions. Its temporary installer is not the
installed service and is removed from Flex's waveform list. The desktop verifies
the committed installation using AetherPD's own credential; clicking Install alone
never creates an installed row. A new connection requires a fresh check.

### Restart AetherPD

In **Tools → Waveforms...**, choose **Restart** on the **AetherPD** row and
confirm **Restart**. Stop AetherPD's correction session first and wait for
transmission and installation, removal or control-key changes to finish.
The service restarts with its existing installation, saved calibration and
control key. Correction stays stopped: restart does not start correction,
arm calibration, transmit or reboot the radio.

The row reports success only after a new service process answers for the same
installation. If confirmation times out, it reports **not confirmed** and does
not automatically repeat the restart. Reopen Waveforms to check the service
again. Older service packages without restart support show a disabled button
with an explanation; update the AetherPD service package first. An unreachable
service cannot be restarted through its local API.

### Remove AetherPD

In **Tools → Waveforms...**, choose **Remove** on the **AetherPD** service row.
Review the confirmation and choose **Remove** to stop AetherPD and delete its
service, saved calibration, radio control identity, and startup files. **Cancel**
keeps the installation; preparing the confirmation does not upload anything.
Remote Access (Tailscale) and other installed waveforms are unaffected.

Removal uses a temporary, verified worker restricted to the installed AetherPD
release and identity. It checks that the radio is receiving before cleanup; it
does not transmit or reboot. Keep AetherSDR connected until removal and temporary
worker cleanup finish. A confirmed removal allows a fresh installation.

If removal is unconfirmed, its row remains available with the saved attempt.
Choose **Remove** again to retry that exact attempt. If temporary
**AetherPDRemove…** or **aetherpd-remove-…** entries remain, remove those entries
before retrying. Do not treat an unreachable AetherPD service as proof of removal.
A disabled **Remove** button explains when a matching verified removal package is
unavailable or another setup operation or transmission is active.

## Using AetherPD

Open **Configure…** on the installed AetherPD row for operating controls and service
maintenance. Remote Access retains its separate waveform and configuration window.

### Select feedback and start

Choose the feedback pan in **Feedback DAX IQ**, then choose **Start AetherPD**.
The service confirms the exact pan/channel and your current GUI connection. An
older or incompatible service is refused. Starting never transmits or arms a
calibration signal. After a reconnect or pan ownership/channel change, select the
correct feedback again; the desktop does not silently fall back to channel 1.

### Calibrate and select correction

**Arm calibration** prepares a bounded calibration signal for your next deliberate
transmission. Use your normal PTT control to transmit. **Cancel calibration**
requests cancellation; a lost reply is not confirmation that cancellation finished.

**Enable correction** and **Bypass correction** require fresh idle status and the
confirmed DAX IQ binding. They do not key the transmitter. Transport faults bypass
correction; any recovery still requires current IQ and validated alignment. A
recent model is reused only under the service's bounded validation rules.

**Stop AetherPD** ends the owned session. Read its cleanup result: acknowledgment
of Stop is not proof that cleanup or receive restoration completed. **Restore
receive** explicitly requests the saved receive state after failed cleanup.
Closing the window does not stop AetherPD.

### Measure linearity

**Measure linearity…** opens the bounded measurement workflow. Review its frequency,
power and feedback settings before deliberately starting a transmission. Missing,
stale or invalid directional-power readings fail the measurement guard closed.
The measurement guard uses fresh, coherent forward/reflected power to calculate
SWR; raw radio SWR remains visible as diagnostic information.

### Replace the local control key

The **Local control key** section offers **Replace control key…** and **Resume
saved key change…**. Replacement invalidates the old AetherPD key used by other
computers. It does not change the Remote Access key or Tailscale identity.

AetherSDR saves and verifies the candidate before requesting replacement, verifies
the radio's exact receipt, then adopts the active key. An uncertain result keeps
recovery material: use **Resume saved key change…** on the same computer. The
confirmation defaults to Cancel and is bound to the current radio connection and
installation identity. Closing the observer does not discard an in-progress change.

### Service maintenance

**Prepare update** reads the installed AetherPD release with its own control key and
verifies a matching trusted package. **Approve update** approves exactly the reviewed
plan. **Cancel update** requests cleanup; cancellation after installation starts
does not guarantee rollback.

**Check saved installation**, **Prepare saved attempt**, and **Remove temporary
installer packages** operate only on a matching saved AetherPD attempt. They do not
recover a Remote Access identity. Earlier combined-service packages cannot be
silently treated as independent AetherPD packages; migration requires an explicitly
reviewed replacement that preserves existing identity and rollback material.

A package may enable bounded control-service recovery: a 5-second restart delay
and at most three starts in 60 seconds. Exhausting that limit leaves the service
stopped. Stop transmission and power-cycle the radio to recover. Recovery does
not start a correction session, calibration signal or transmission.

## Reference

| Component | Endpoint or state |
|---|---|
| AetherPD local control | TCP 48995 |
| Remote Access | Its independent TCP 48992 API |
| AetherPD ownership | A separate per-radio system-keychain credential |
| Radio control identity | Private AetherPD `control.json` |
| Signed independent payload | AEPDB002, containing `aetherpd-service` |

There is no fallback from the AetherPD endpoint or credential to Remote Access.

## Troubleshooting

- **Installation package unavailable:** this build lacks a verified package for
  the model and firmware. Do not substitute the Remote Access package.
- **Previous installation needs review:** this computer has a saved AetherPD
  installation record that this build cannot verify. New installation stays
  disabled to preserve its credentials and recovery information. Use the original
  trusted build to check that installation, or have the previous AetherPD setup
  archived before a new installation. **Cancel** still closes the window.
- **AetherPD is missing from Installed Waveforms:** verify that its service is
  reachable and this computer has its AetherPD control key. Upload completion
  alone is not installation confirmation.
- **Status unknown:** choose **Refresh** to read the local service. Controls are
  not retried automatically; the last failure stays visible until a valid reply.
- **Start is unavailable:** verify the owned pan's IQ assignment and current
  connection. Starting requires a fresh idle radio baseline and compatible service.
- **Key controls are unavailable:** read their stated reason. The installed
  ownership contract, persistent keychain and idle setup state must be available.
- **Cleanup is unconfirmed:** retain the result and use **Restore receive** when
  safe. Do not interpret a Stop acknowledgment as confirmed receive restoration.

## See also

- [Tailscale Remote Access](./tailscale-remote-access.md)
- [Before You Transmit](./before-you-transmit.md)
