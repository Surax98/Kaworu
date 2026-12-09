# Bug ledger

After the fixes: 20/20 ctest (Release), 20/20 ASan+UBSan and 18/18 TSan pass after clean rebuilds, with no new warnings.

Audit of 2026-12-09. Baseline: 20/20 ctest pass (Release), 20/20 ASan+UBSan, 18/18 TSan; no compiler warnings at
`-Wall -Wextra -Wpedantic`. Extra `-Wshadow -Wconversion -Wnull-dereference -Wduplicated-cond -Wlogical-op` and
clang-tidy (bugprone, clang-analyzer, concurrency, cert-err33-c) found style noise only, no defects.

| ID | Severity | Location | Status |
| --- | --- | --- | --- |
| BUG-001 | medium | gui/mainwindow.cpp:1184 | fixed |
| BUG-002 | medium | gui/mainwindow.cpp:509, 683, 688 | fixed |
| BUG-003 | low | gui/mainwindow.cpp:856 | fixed |
| BUG-004 | low | core/settings.cpp:173 | fixed |
| BUG-005 | low | core/engine.cpp:490, core/options.cpp:96 | fixed |
| N-1 | low | core/engine.cpp:195 | won't fix |
| N-2 | low | gui/main.cpp:133 | unverified |

## BUG-001: closing the GUI right after a test ends records a false crash
- **Where:** `MainWindow::closeEvent`, gui/mainwindow.cpp:1184
- **What:** `closeEvent` only calls `finished()` (which writes the history's `STOPPED` block) when `eng_.running()`.
  The engine can be `Finished` while the UI has not polled it yet (`running_` still true, up to one refresh interval).
  Closing in that window skips `finished()`: the run's result is never written, and the next start of either front end
  appends `! CRASH !` to that entry.
- **Trigger:** a test ends (coverage/error/duration limit) and the window is closed before the next `tick()`.
- **Fix:** test the UI's `running_` flag instead of the engine state, so a finished-but-unreported run is still closed out.
- **Status:** fixed in aedb62c. Evidence: GUI self-test "close right after the end: result in history": spins without event processing until the engine ends, then closes. Failed before the fix, passes after.

## BUG-002: history of the running test can be corrupted from other tabs
- **Where:** "Log test history" checkbox (gui/mainwindow.cpp:509), "Remove last entry" (683) and "Clear all" (688)
- **What:** none of these is locked while a test runs (README: "Settings locked while a test runs").
  - Unticking "Log test history" mid-run: `begin()` was written, `end()` is skipped, so the next start marks the run `! CRASH !`.
  - "Remove last entry" mid-run deletes the running test's header; its errors and `STOPPED` block are then appended to the
    previous run's entry.
  - "Clear all" mid-run leaves a headerless tail.
- **Fix:** add these three widgets to `settingsWidgets_`, which are disabled while a test runs.
- **Status:** fixed in cda9b13. Evidence: GUI self-test "running: history of the running test can't be changed". Failed before, passes after.

## BUG-003: "Keep window on top" is not applied at startup and not cleared by "Set defaults"
- **Where:** `MainWindow::uiToSettings`, gui/mainwindow.cpp:856
- **What:** the window flag is only changed when `s_.topmost` differs from the checkbox.
  - At startup `settingsToUi()` sets both from the saved file, so a saved `topmost = true` never sets `WindowStaysOnTopHint`.
  - "Set defaults" sets `s_.topmost = false` before `uiToSettings()` runs, so the flag stays on while the box shows unchecked.
- **Fix:** compare the checkbox with the real window flag, and apply the saved flag in the constructor.
- **Status:** fixed in 66a16a5. Evidence: GUI self-test "set defaults: keep on top off" failed before. With `topmost = true` in the config, "saved setting applied at startup" and "keep on top: on" failed too. All pass after, with 0 Qt warnings.

## BUG-004: `error_limit = 0` / `coverage_limit = 0` in kaworu.conf silently disable the stop
- **Where:** `Settings::clamp`, core/settings.cpp:173-174
- **What:** the documented ranges are error limit 1–100 and coverage 1–1000000 %, but `clamp()` only bounds them from above.
  With `stop_on_error = true` and `error_limit = 0`, `to_config()` passes 0 (= off) to the engine. The CLI then never
  stops on errors, while the GUI displays (and on Start uses) 1. The same applies to coverage.
- **Trigger:** `printf 'stop_on_error = true\nerror_limit = 0\n' > kaworu.conf; kaworu-cli -m 32M -c 300 --inject-errors 3`
  prints `Stops at: coverage 300%` and runs through 3 errors.
- **Fix:** clamp both to a lower bound of 1. "Off" is expressed by the `stop_on_*` booleans, as the CLI already does.
- **Status:** fixed in 8e8d62b. Evidence: `kaworu_tests settings` (0 clamps to 1). The repro now prints `Stops at: coverage 300%  1 error(s)` and stops with "error limit reached".

## BUG-005: huge test sizes overflow and a different size is tested
- **Where:** `Engine::start` (core/engine.cpp:490) and `parse_size` (core/options.cpp:96)
- **What:** `cfg.size_mb * 1048576` wraps for `size_mb >= 2^44`, so the engine tests the wrapped size and reports success.
  In `parse_size`, `(uint64_t)mb` for `mb >= 2^64` is undefined behaviour.
- **Trigger:** `kaworu-cli -m 17592186044480M -t 1 -c 100 --no-lock` (2^44 + 64 MB) prints
  `PASSED ... (64 MB test size)`. `-m 1e30M` reports "test size too small".
- **Fix:** `parse_size` rejects sizes that don't fit, and `Engine::start` rejects `size_mb` whose byte count overflows.
- **Status:** fixed in 280b2ad. Evidence: `kaworu_tests cli_args` (`-m 1e30M` and `-m 17592186044480M` are rejected) and `stop_and_restart` (`Engine::start` refuses 2^44+64 MB). The repro now exits 2 with "bad size".

## N-1: lock file in /tmp when XDG_RUNTIME_DIR is unset (won't fix)
`InstanceLock` falls back to `/tmp/kaworu-<uid>.lock`. Another local user could pre-create it world-writable and hold
the flock, which blocks tests with "another Kaworu test is already running". Symlink tricks are blocked by
`fs.protected_symlinks` (default on). This is a local nuisance only, it needs XDG_RUNTIME_DIR unset, and the error names
the path. Not changed.

## N-2: first use of `Pages::get()` inside a signal handler (unverified)
The GUI installs `onSignal` (which calls `Pages::get().restore()`) before `MainWindow` first touches `Pages::get()`.
A SIGTERM in that startup window would construct the singleton (malloc, file reads) inside the handler, which is not
async-signal-safe. Not reproduced. The window is milliseconds long and `changed_` is 0, so nothing would be written.
Not changed.
