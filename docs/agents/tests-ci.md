# Agent guide — tests and CI

Part of [`AGENTS.md`](../../AGENTS.md). Read this before adding, renaming or
deregistering a test, or touching `tests/tests.cmake`, `.github/workflows/`,
`.github/ci-test-gate.txt`, or the CI Docker image.

## Before adding a test

Add a new test only for a potential experience-breaking bug: see
[When to add a test](../../AGENTS.md#when-to-add-a-test). The rest of this page
covers how to add one that meets that bar.

## Adding a test — declare it in `tests/tests.cmake`, not `CMakeLists.txt`

Drop `<feature>_test.cpp` into `tests/`, then declare its `add_executable` +
`add_test` in **`tests/tests.cmake`**. There is no glob; every test is declared
explicitly, so copy a neighbouring target's block. `tests.cmake` aborts the
configure step on a misplaced declaration, and
`tools/check_test_registration.py --strict` fails the PR in CI.

Paths in `tests.cmake` are relative to the **repository root**
(`tests/foo_test.cpp`, `src/gui/Bar.cpp`) because it is pulled in with
`include()`, not `add_subdirectory()`. Do not convert it to a subdirectory:
`include()` keeps the root's directory scope, which keeps those paths and the
`${CMAKE_CURRENT_SOURCE_DIR}` references to `tools/` and `docs/` resolving.
Under `add_subdirectory` the source paths fail loudly and the others fail
*silently*.

A test that touches `AppSettings` also needs its target name in the
`AETHER_SETTINGS_CONSUMERS` list at the bottom of `tests.cmake`.

**Do not add a `ctest -R` step for it to `.github/workflows/ci.yml`.** The
per-PR gate there is a frozen allow-list (`.github/ci-test-gate.txt`) of tests
kept on the macOS and Windows jobs because the claim each pins is about that
platform's toolchain (Apple Metal, MSVC portability); the Linux job runs no
tests, and the list does not grow. The Linux PR job builds `aether_non_test_targets`.
The macOS job builds those targets and its gate tests on both PRs and
`main`, so **build your test target locally before pushing**. A
test outside the PR target list can fail to compile after merge even if the
PR checks pass. macOS-only tests outside its gate targets need a local build.
Every test in `tests.cmake` that the default Linux configure builds runs
unfiltered post-merge on `main` (`full-suite.yml`, one run at a time, so a
burst of merges shares a run) and twice weekly under the sanitizers
(`sanitizers.yml`). (A test behind a default-OFF option runs in neither unless
that lane passes the option; say so in the PR.) `tools/check_ci_test_gate.py` runs in
`Static checks` and fails the PR if a `-R` pattern in a pull-request workflow
resolves to a name the frozen list does not carry. Removing a test from the
gate is fine: run the script with `--update` and commit the shorter list.
Growing it is a hand edit to the maintainer-owned file, with the reason in the
PR body.

Every locally declared `add_executable(<name>_test …)` needs an
`add_test` command that runs it, or a `# not registered: <reason>` marker
on the declaration or in the adjacent comment block. Use a marker for manual,
external-fixture, and opt-in tools that have no standalone CTest entry.
`tools/check_test_registration.py --strict` checks this in **Static checks**.
CTest scenario names may differ from their executable, and wrappers can refer
to an executable with `$<TARGET_FILE:…>`.

When a fixed bug does get a test, mutation-check it before the PR goes up:
break the guard on purpose, watch the test fail, restore it, and say so in the
PR body.

## Test-layer boundary — where an assertion lives

Decide the layer before writing the test (#5232):

| The assertion proves | It lives in |
|---|---|
| Wire encoding, parser bounds, model tables, scheduling, DSP, capability/safety policy | a socket-free CTest in `tests/`, grounded in the official guide or gateware |
| A refusal, a non-event, a dropped/malformed/disconnected input, a TX guard | a socket-free test that **injects the transport** — feed the frame handler or state machine directly; no `QTcpServer`/`QUdpSocket`, no peer process |
| A race or lifetime bug under churn | the sanitizer lane (`sanitizers.yml`) — the sanitizer is the point |
| The app converges with real firmware (session, RX, controls, meter liveness) | the automation bridge + `radiocert` on live hardware. Positive effects only: radiocert is a diagnostic, not pass/fail, and cannot prove an isolated non-event |
| A closed loop that needs a simulator peer (hpsdrsim TX) | an explicit opt-in target, never registered by default |

**No new synthetic peer standing in for third-party radio or amplifier
firmware enters the default graph.** A fake radio proves the client agrees with
our model of the radio, not with the radio. Four legacy exceptions remain, all
tracked for socket-free extraction in #5254: `vkamp_connection_test`,
`hl2_receiver_count_restart_test`, `gui_client_registration_recovery_test`, and
`thumbdv_queue_test` (pty-backed). Mining a retired fake peer's frame tables as
*input data* for injected-transport tests is encouraged; running the fake as a
live socket peer is not. Loopback mocks of documented, versioned HTTP APIs are
a different trade and are allowed.

Socket tests where **our own server is the subject** (rigctld, CAT, the TCI
server, the automation bridge's transport) remain legitimate. The carve-out
exempts a test from the fake-firmware ban, not from visibility: any new
socket-owning test is disclosed in the PR body, its `tests.cmake` block names
the socket it binds, reviewers notify the operator before continuing, and the
test fails fast (or skips, exit 77) when it cannot bind rather than consuming
its timeout.

Prefer behavioral seams over source-text assertions: a test that greps a
source file breaks on behavior-preserving refactors. Applets already link into
unit tests, so the seam is a `tests.cmake` entry, not a missing capability.
A source-text pin is acceptable only for a claim no behavioural seam can reach
(for example, ordering inside a `MainWindow` method no test can construct),
and the test must say which claim that is. A pin that duplicates a
behavioural check, or guards only a comment, is retired.

## Linux build ownership and caches

`ci.yml`'s `build` job runs only for pull requests. `full-suite.yml` owns
main's Linux CI/full-suite compilation, followed by the unfiltered test verdict
and failure attribution. It runs one push at a time: never cancel a run in
progress, and keep manual runs and re-runs out of the shared group, or a re-run
of an old commit replaces the newest commit's waiting run. A burst of merges
leaves some commits without a run, so the attribution walks back to the last
finished run, and for a test failure to the last one that reached CTest.
Windows/macOS main validation remains in `ci.yml`.

Full Suite publishes `ccache-linux-full-<run_id>` and the Linux DeepFilterNet
cache only after a successful build on a main push. The compiler cache save
runs immediately after Build, so a later CTest timeout preserves a completed
save. A missing DeepFilterNet cache is saved after reporting if the run is
still active, including when CTest fails. Manual runs are restore-only.
`cache-cleanup.yml` watches both CI and Full Suite completions; retain both.
Both Linux jobs restore the Full Suite cache first and use the retired
`ccache-linux-build-` prefix as a fallback. Both use a 2000M cache cap.
Keep the configure flags aligned so PRs can reuse Full Suite's compiler objects.

## CI image

CI runs in Docker image `ghcr.io/aethersdr/aethersdr-ci:latest`. **If you add a
new `find_package(...)` to CMakeLists.txt, also add the corresponding `-dev`
package to `.github/docker/Dockerfile`.** `docker-ci-image.yml` rebuilds the
image automatically; wait for it before the next CI run can use it. The image
pins Qt 6.12.0 LTS, but a newer distro Qt is a supported build, so never rely
on transitive includes.

## Gate integrity

- The per-PR gate in `ci.yml` is frozen (see above). If a maintainer decides a
  test must join it, the name goes into `.github/ci-test-gate.txt` by hand, in
  the same PR, with the reason in the PR body; the step comment in `ci.yml`
  says what it guards. `--update` will not add a name.
- Every `ctest` invocation in a workflow carries `--no-tests=error`: a `-R`
  filter that matches nothing otherwise exits 0, silently shrinking the gate.
- The frozen-list checker reads `tests.cmake` as text, so it catches a renamed
  or deregistered `add_test` but not a test that stops being registered on one
  platform at configure time. A multi-name step therefore carries a
  `Total Tests: N` pin (the ThumbDV step does); a single-name anchored step
  needs none.
- Deregistering or renaming a test requires grepping `.github/workflows/` for
  its name in the same PR, and running `--update` if it was on the frozen list.
- The weekly lane's sticky failure issues (`[sanitizer] … weekly run failure`)
  list ctest's failed tests first. A plain assertion failing there is a
  regression on `main`; treat it as one.
- A flaky test gets an issue naming the root cause — never empty retrigger
  commits.
