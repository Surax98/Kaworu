# Kaworu

A multi-threaded RAM stability tester for Linux, with a CLI (`kaworu-cli`) and a Qt6 GUI (`kaworu-gui`).
It is a clean-room Linux successor of KGuiX 2.1.4.1 and adds memtest's page-size selection and rotation.

## Build and test

```sh
cmake -S . -B build -G Ninja            # -DKAWORU_BUILD_GUI=OFF for the CLI only
cmake --build build
cd build && ctest --output-on-failure   # GUI self-test runs under xvfb-run if present, else offscreen
cmake --build build --target cap        # optional: let kaworu-cli lock memory (setcap cap_ipc_lock+ep)
```

You need CMake ≥ 3.21, a C++20 compiler and Qt6 Widgets ≥ 6.4 (for the GUI).

Sanitizer builds:

```sh
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug -DKAWORU_SANITIZE=address,undefined
LSAN_OPTIONS=suppressions=$PWD/tests/lsan.supp ctest --test-dir build-asan
cmake -S . -B build-tsan -DKAWORU_SANITIZE=thread -DKAWORU_BUILD_GUI=OFF && ctest --test-dir build-tsan
```

## Usage

```sh
kaworu-cli --info                               # memory, topology, sensors, DIMMs, page sizes
kaworu-cli -m 95% -t auto -c 1000               # KGuiX defaults, stop at 1000 % coverage
kaworu-cli -m 16G -p 2m,4k --rotate-every 500   # iterate page sizes
kaworu-cli -p list                              # which page sizes this kernel offers, and why not
kaworu-cli -size 96 -threads auto --fpu         # KGuiX command-line flags work too
kaworu-gui
```

`kaworu-cli --help` lists every option. Exit status: `0` passed, `1` errors found, `2` bad usage, `3` could not run,
`130` stopped by a signal. Ctrl+C stops after the current block and frees the memory; a second Ctrl+C quits at once.

Both front ends share their files:

| File | Contents |
| --- | --- |
| `~/.config/kaworu/kaworu.conf` | settings (`kaworu-cli --save` writes them) |
| `~/.local/state/kaworu/history.log` | history log, KGuiX format |

## How the test works

- Each worker thread owns one region of the test memory. Threads are pinned to one thread per physical core first,
  then the SMT siblings, and each region is placed on its thread's NUMA node.
- Every pass, a thread fills its region with a seeded pseudo-random pattern, then regenerates the pattern and compares.
- **Coverage** = bytes verified ÷ test size, so 100 % means every byte was checked once.
- **Test speed** = coverage × size ÷ time, as in KGuiX. **Live rate** is the verified MB/s over the last half second.
- **Errors** are counted per mismatching 64-bit word. The first 1000 are recorded with thread, offset, expected and
  actual values, and the xor of the two.
- **RNG modes:**
  - `default`: a splitmix64 stream seeded from `getrandom()` every pass.
  - `xorwow`: Marsaglia's xorwow.
- **Cache modes** (Linux has no per-page uncached user mappings, so these are approximations):

  | Mode | Stores | Before verifying |
  | --- | --- | --- |
  | `disabled` | non-temporal | `clflush` every line |
  | `writecombine` | non-temporal | nothing |
  | `default` | normal | `clflush` each block |
  | `enabled` | normal | nothing |

- **Page sizes** follow memtest:
  - 4 KB uses `MADV_NOHUGEPAGE`.
  - THP and mTHP sizes use `MADV_HUGEPAGE`. As root, Kaworu enables only the current phase's size in
    `/sys/kernel/mm/transparent_hugepage` and restores your settings afterwards, at exit and on SIGTERM/SIGHUP.
  - `hugetlb:2m` and `hugetlb:1g` use `MAP_HUGETLB` from the reserved pools. If a pool is too small, the test falls back
    to THP and tells you how to reserve pages.
  - In iteration mode, all memory is freed and re-allocated with the next size every `--rotate-every` % coverage.
  - Kaworu reports how much of the memory the kernel really backed with the size you asked for.

## What KGuiX does, and the Linux replacement

KGuiX 2.1.4.1 is a .NET 6 WPF app (MVVM with PropertyChanged.Fody). The test engine is Karhu's licensed `ramtest.dll`,
which exports `StartTest`, `StopTest`, `GetCoverage`, `GetErrorCount`, `SetCpuCache`, `SetRng` and `SetStressFpu`.
Kaworu reimplements the behaviour, not the code: the engine is original.

| KGuiX / Windows | Kaworu / Linux |
| --- | --- |
| `ramtest.dll`: `VirtualAlloc`, OpenMP threads | `mmap` + `madvise`/`MAP_HUGETLB`, `std::thread` workers with barriers |
| `RtlGenRandom` (`SystemFunction036`) | `getrandom()` seeds |
| `GlobalMemoryStatusEx` | `/proc/meminfo` |
| `SetProcessWorkingSetSize` ("free memory") | drop caches + compact memory (root, via `pkexec`) |
| Process priority class | `SCHED_IDLE`, `nice -10` or `SCHED_RR` on the worker threads |
| Admin check | euid, `CapEff` (`CAP_IPC_LOCK`, `CAP_SYS_NICE`), `RLIMIT_MEMLOCK` |
| No memory locking | `mlock`; `oom_score_adj` 1000 so the test is killed before your programs |
| Single-instance mutex | `flock` on `$XDG_RUNTIME_DIR/kaworu.lock`: one test at a time across CLI and GUI |
| `user.config` + `history.log` | `kaworu.conf` + `history.log` (same entry format, crash marker) |
| WMI-free memory panel | `/sys/devices/system/{cpu,node}` topology and caches, `/sys/class/hwmon` temperatures (incl. DIMM `spd5118`), SMBIOS type 17 DIMMs (root) |

Settings, ranges and behaviour carried over from KGuiX:
- Auto size of 95 % of free memory, rounded to the thread count.
- Coverage limit 5000 %, error limit 1–100, beep on error.
- Max-speed delay of 15 % coverage, refresh interval 10–1000 ms (default 150 ms).
- Error log of 50 entries, then "Game Over".
- Settings locked while a test runs, confirmation before closing during a test.
- Keep on top, save window position, tooltips toggle, dark/light theme.
