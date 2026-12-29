# AetherPD local service

This executable provides only local AetherPD control. It runs as the radio's
waveform user after the fixed boot helper drops privileges. It neither embeds
nor installs Tailscale, performs enrollment, relays remote clients, opens a
Tailscale state file, nor manages Remote Access containers.

The implementation starts from AetherSDR's existing AetherPD protocol/session
code. Those files are maintained here independently; this module does not import,
compile or build files from `tools/flex-tailnet-shim`. That working shim is left
unchanged. The only nonstandard Go dependencies are the separately vendored
`golang.org/x/crypto/blake2b` and `golang.org/x/sys` packages; their licenses ship
with the resulting executable. Go 1.27.1 is pinned for reproducibility.

## Build and check

```sh
GOPROXY=off GOTOOLCHAIN=go1.27.1 go test -race -timeout 60s ./...
python3 build.py --arch arm64 --output /tmp/aetherpd-arm64
python3 build.py --arch arm --output /tmp/aetherpd-armv7
```

The ARMv7 build uses `GOARM=7`, matching the reported Cortex-A8/VFPv3 floor.
A successful cross-build does not qualify Go on Linux 2.6.37 or replace testing
on a physical FLEX-6000. The build records its complete dependency graph and
refuses unexpected nonstandard packages, including any Tailscale dependency.

## Boundaries

- AetherPD uses TCP **48995**; Remote Access retains its own TCP **48992** API.
  There is no fallback between these endpoints.
- The service reads only its private `control.json` beneath AetherPD's state
  directory. It does not adopt an owner from a `provision.json` file.
- `GET /v1/status` identifies `service: "aetherpd"`, `control_version: 1`, the
  local installation label, and its public installation identity. No credential
  or remote-access identity is returned.
- `/v1/aetherpd/...` retains the bounded IQ, DSP, measurement and installation
  contracts. `/v1/owner-key` replaces only the local AetherPD control credential.
- `/v1/service/restart` restarts only a quiet independent native control service.
  It requires the owner credential and current installation/process identities;
  active or unconfirmed sessions and setup operations refuse it. Status advertises
  the versioned restart contract and a fresh process identity. Correction stays
  stopped; no saved session is restored. See
  [the restart contract](../../docs/aetherpd-service-restart.md).
- Remote-access provisioning, routes, sign-out and telemetry endpoints are absent.
- Starting this service never starts a correction session, arms calibration or
  keys the radio. Those actions retain their existing explicit-intent gates.
- First installation creates AetherPD state and its own credentials. It does not
  require a Remote Access predecessor, inspect its absence, or migrate its state.

The signed payload uses the **AEPDB002** fixed-file format with an
`aetherpd-service` member. The earlier combined-service bundle format is refused;
its historical executable slot must not be interpreted as the new service.
Previously prepared combined-service packages require replacement. Existing
combined-service identities and rollback material must be preserved during an
explicitly reviewed migration; they are never silently imported as local authority.

## Signed independent distribution

From the repository root, `tools/pd-waveform/build_independent.py` builds the
service, fixed native session/boot helpers, DSP and signed release together. Supply
an independently protected publisher seed, exact source-manifest hash, firmware,
architecture and a new output directory. `--first-install` additionally produces
the fixed eight-file ARM64 delivery package and local development selection. The
builder verifies the resulting release with the native verifier; it never uploads,
installs, changes Remote Access or transmits. The development selection is not a
shipping catalogue or permission to migrate an existing combined installation.
