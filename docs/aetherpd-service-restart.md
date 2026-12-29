# AetherPD service restart

The Waveforms AetherPD row offers an explicit **Restart** action separately
from its informational **Type: Service** label. The operator's choice is to
restart local control and leave correction stopped, not restore an operating
session.

## Contract

An independent native service advertises `service_restart_version: 1` and a
random 64-character lower-case hex `control_instance` in `GET /v1/status`.
The instance changes on each process start; `installation_id` does not.
Unsupported processes omit the restart contract.

`POST /v1/service/restart` requires the existing AetherPD bearer credential
and exactly `installation_id` and `control_instance` in its JSON object.
Unknown, duplicate, missing or malformed fields and queries are refused.
The existing API's LAN restriction applies. No command, executable, unit,
path, PID, session settings or replacement credential comes from the caller.

Admission serializes with setup/ownership operations. It refuses a pending
start, inherited DSP process, installer, owner-key change or a session whose
complete cleanup has not been observed. The service then revokes its old
process's mutation admission and acknowledges `202` with
`state: restart_requested` and the same two identities. It queues exactly
one restart after flushing that acknowledgment. Failed acknowledgment delivery
does not queue a restart.

The main HTTP server retires its requests within five seconds. Linux then
executes `/proc/self/exe` with the existing arguments and environment. This
keeps the service's PID/systemd ownership, privilege level and running binary;
there is no shell or caller-selected program. No session handoff is created.
Legacy inherited-session invocations and root processes do not advertise this
operation. Exec/shutdown failure is logged and leaves ordinary bounded service
failure recovery in charge; HTTP acceptance does not claim completion.

## Desktop behavior

`AetherPDServiceRestartModel` belongs to the radio's installation model, so
closing Waveforms cannot destroy an admitted job. It uses the shared per-radio
credential authority, loads the AetherPD key only after explicit confirmation,
and checks the original control session and current admission again before
POST. The confirmation binds the model generation and installation/process
identities, so a radio replacement while the question is open cannot inherit
that approval. It never posts automatically after a timeout or connection replacement.

The model polls only public status after acknowledgment, with a 20-second
overall deadline. Completion requires the same installation and a different,
valid process identity advertising the supported contract. The UI never
turns absence, HTTP acceptance, or a different installation into success.
Existing installation checks remain responsible for authenticated inventory.
Older or unreachable services leave Restart unavailable with a stated reason.

This is a service-package protocol addition. Rebuilding the desktop alone
does not add restart support to an already installed service; the new service
binary must be included in a verified, signed AetherPD package and installed
through the existing explicit installation/update flow.

## Verification

`aetherpd_service_restart_test` injects HTTP and credential delivery without
sockets or a real keychain. The Go `TestServiceRestartAdmission` test injects
requests into the production handler with an HTTP recorder. The Linux
`TestServiceReexecImage` test re-executes only its own test subprocess and
checks that its PID survives; it runs no HTTP server, DSP or radio session.
