# AetherPD local control-key UI

The existing AetherPD panel exposes explicit **Replace control key…** and
**Resume saved key change…** actions through `AetherPDOwnerKeyModel` and
`RadioModel`. The key-replacement controls receive availability, progress and
receipts; key generation, storage and HTTP remain inside the engine.
See the [operator instructions](user/docs/aetherpd.md#replace-the-local-control-key).

The model reads the installed managed-owner/key-replacement contract and saved
credentials independently of private IQ authentication. An absent active key
does not prevent recovery of a confirmed saved candidate. Unsupported service
versions, unavailable storage and pending work have visible disabled reasons.
Public/keychain preflight has a bounded deadline; stale completions cannot
restore admission.

Confirmation defaults to Cancel and is bound to the original radio session and
installation ID. Idle admission is checked again on acceptance. The one-shot
confirmation cannot act on a subsequent review. A pending credential read is
retired before replacement, so it cannot later reattach the old key.

The application-owned transaction continues when its observing window closes.
It saves/read-backs the candidate before HTTP, verifies the exact server receipt,
adopts/read-backs the active key, then conditionally removes the candidate.
Unconfirmed outcomes preserve recovery material. A transaction remains busy
through final receipt processing; new admission requires fresh key observation.
No replacement/resume action starts AetherPD, arms a source or keys RF.

The panel body scrolls on smaller screens and uses the existing canon scrollbar
style. No global theme or unrelated window behavior changes.

## Validation

- Linux desktop and `aetherd` builds passed with Qt 6.12, Debug, and unrelated
  RADE, D-STAR, Data2G, ASR, DFNR, NVIDIA AFX and RTL integrations disabled.
- Six CTest executables passed: owner-key model, owner-key dialog, owner-key
  transaction, existing PD model, existing PD dialog and installation dialog.
- The three model/transaction executables also passed AddressSanitizer,
  UndefinedBehaviorSanitizer and LeakSanitizer with leak detection enabled.
- A separately compiled unsafe admission variant failed the new regression
  assertion with exit 1. It reopened admission before final receipt processing.
- User documentation installation/build, test registration, engine boundary,
  touchpoint manifest and CI gate checks passed.
- Widget previews were inspected, including the confirmation and a small
  scrollable panel. Tests cover Return/Escape cancellation, changed identity,
  transmission admission, stale callbacks, observer closure and explicit resume.

Raw build/test logs and previews remain outside the PR in the local
`build/aetherpd-shim-integration/owner-key-ui` qualification directory.
No hardware key replacement, service installation, radio configuration change
or transmission was performed for this UI qualification. The installed service
must advertise the new key-replacement contract before the controls enable.
This is not new macOS, Windows or FLEX-6300 hardware qualification.
