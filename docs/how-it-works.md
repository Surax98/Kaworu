# How Kaworu works

An in-depth look at the test engine, how memory is allocated and checked, and what the numbers mean.
For installing and running Kaworu, see the [README](../README.md).

- [1. Architecture](#1-architecture)
- [2. Life of a test](#2-life-of-a-test)
- [3. Sizing and thread placement](#3-sizing-and-thread-placement)
- [4. Allocating the test memory](#4-allocating-the-test-memory)
- [5. The test algorithm](#5-the-test-algorithm)
- [6. Detecting and reporting errors](#6-detecting-and-reporting-errors)
- [7. The numbers: coverage, speed, ETA](#7-the-numbers-coverage-speed-eta)
- [8. Stop conditions](#8-stop-conditions)
- [9. Page sizes and page-size iteration](#9-page-sizes-and-page-size-iteration)
- [10. Threads and synchronisation](#10-threads-and-synchronisation)
- [11. Safety nets](#11-safety-nets)
- [12. Files and output formats](#12-files-and-output-formats)
- [13. KGuiX → Linux mapping](#13-kguix--linux-mapping)
- [14. Limits: what a pass does and doesn't prove](#14-limits-what-a-pass-does-and-doesnt-prove)

---

## 1. Architecture

```
            ┌──────────────┐        ┌──────────────┐
            │  kaworu-cli  │        │  kaworu-gui  │  Qt6, polls the engine on a timer
            └──────┬───────┘        └──────┬───────┘
                   └──────────┬────────────┘
                     ┌────────▼────────┐
                     │   kaworu_core   │  static library, no Qt
                     └─────────────────┘
   engine.*   workers, patterns, error records, stop logic
   pages.*    page sizes, mmap/madvise/hugetlb, THP switching
   sysinfo.*  /proc and /sys readers: memory, topology, sensors, DIMMs, privileges
   settings.* kaworu.conf and the history log
   options.*  command-line parsing (KGuiX flags included)
```

Both front ends drive the same `Engine`. `Engine::start()` returns at once; the test runs on its own threads,
and the front ends read a `Snapshot` (state, coverage, errors, per-thread stats) whenever they want to redraw.
The UI never waits on test work.

## 2. Life of a test

1. **Validate**: thread count 1–4096, at least one page size, size ≥ 1 MB, rotation coverage > 0.
   The size is rounded to whole regions (§3). It is refused if it exceeds `MemAvailable`.
2. **Claim the instance lock**: only one test per user runs at a time, across the CLI and GUI (§11).
3. **Prepare the process**:
   - Raise `RLIMIT_MEMLOCK` to its hard limit.
   - Set `oom_score_adj` to 1000 so that, if memory runs out, the kernel kills the test before your programs.
4. **Start threads**: one worker per test thread, plus one controller.
5. **Run phases**: a single page size is one phase that lasts until a stop condition. With page-size iteration,
   each page size gets a phase of `--rotate-every` % coverage, then all memory is freed and re-allocated with the
   next size (§9).
6. **Stop**: on Stop/Ctrl+C, a coverage/error/duration limit, or an allocation failure. Workers finish the current
   4 KiB block, release their memory, THP settings are restored and the lock is released.
7. **Report**: the verdict (`PASSED`, `FAILED: N error(s)`, `STOPPED`, `ABORTED`) goes to the screen and the
   history log.

## 3. Sizing and thread placement

**Test size.** `-m 95%` (or Auto in the GUI) means 95 % of `MemAvailable` from `/proc/meminfo` at the moment
the test starts. `MemAvailable` already counts page cache the kernel can drop. The range is 1–99 %: some memory
must stay free for the kernel and everything else. A fixed size (`16G`, `4096M`) is used as given.

**Regions.** Each worker owns one contiguous region:

```
region = floor(size / threads / align) × align        align = max(2 MiB, largest hugetlb page in use)
```

So the tested total is `region × threads`, which can be slightly below the requested size. When the rounding drops
more than 10 % (typically with `hugetlb:1g` in the page set, which makes every region a whole number of GiB), the
log says how much is tested and suggests fewer threads or leaving out `hugetlb:1g`.

**Pinning.** With *Pin threads* on (the default), the CPUs are ordered as "first SMT thread of every core, then
the SMT siblings", keeping only the CPUs this process may run on (`taskset`, cgroup cpusets); *auto* threads also
counts only those. A thread that can't be pinned runs unpinned and the log says so. Worker *t* is pinned to entry *t* of that list, so 24 threads on a 24-core / 32-thread CPU get
one physical core each. On multi-node systems, each region is bound (`mbind`, preferred) to the NUMA node of its
worker's CPU, so each thread mostly tests its local memory.

**Priority** (per worker thread):

| Setting | Implementation | Needs |
| --- | --- | --- |
| Idle | `SCHED_IDLE` | nothing |
| Normal | unchanged | nothing |
| High | `setpriority(-10)` | `CAP_SYS_NICE` or root |
| Realtime | `SCHED_RR`, priority 1 | root |

If the needed privilege is missing, the thread stays at normal priority and the log says so.

## 4. Allocating the test memory

Each worker allocates its own region at the start of every phase:

1. **Map.**
   - **hugetlb**: `mmap(MAP_HUGETLB | size)` from the reserved pool. If the pool is too small, the region falls back
     to the current THP size (or 4 KB) and the log says how to reserve more pages.
   - **THP / 4 KB**: anonymous `mmap(MAP_NORESERVE)`, over-allocated by 2 MiB so the region starts on a 2 MiB
     boundary, then `madvise(MADV_HUGEPAGE)` for THP sizes or `MADV_NOHUGEPAGE` for 4 KB.
2. **Place.** On NUMA systems, `mbind(MPOL_PREFERRED)` to the worker's node.
3. **Fault in and lock**, in 256 MiB chunks so a Stop stays responsive while the kernel reclaims cache:
   - with locking on, `mlock()` each chunk; that also faults the pages in;
   - if locking fails (no `CAP_IPC_LOCK`, small `RLIMIT_MEMLOCK`), the rest is faulted in with
     `MADV_POPULATE_WRITE` and the log warns that the kernel may swap parts out untested.
4. **Measure.** After allocation, the controller reports how much memory really got the requested page size:
   - 2 MB THP: `AnonHugePages` in `/proc/self/smaps_rollup`;
   - mTHP sizes: the change of `hugepages-<size>/stats/nr_anon` during allocation;
   - 4 KB and hugetlb: 100 % by construction.

   Below 90 %, free memory was too fragmented, and the log suggests dropping caches and compacting first.

Locked, pre-faulted memory matters: a page that is swapped out, or never touched, is not being tested.

## 5. The test algorithm

The engine mirrors `ramtest.dll`, the Karhu RAM Test engine shipped with KGuiX 2.1.4.1, read from its machine
code. Every worker repeats **iterations** over its region until told to stop:

```
fill the region with random data                       ← RtlGenRandom per 4 KiB block, or xorwow
ref ← checksum(region)
4 rounds:   key ← ref
            for each 4 KiB block b:  transform b by key;  key ← checksum(b)
4 rounds:   key ← ref
            for each 4 KiB block b:  c ← checksum(b);  undo the transform of b by key;  key ← c
checksum(region) must equal ref, else one error
```

- **Transforms.** `key & 3` picks the operation applied to every 64-bit word of the block: add the key,
  subtract it, XOR with it, or invert (NOT). Every key comes from the checksum of the block just written, so
  one wrong bit changes every key after it. The undo rounds use the same keys in the same order, so a clean
  iteration ends with the original data.
- **Checksum.** Fletcher-64 over 32-bit words. With AVX2, four interleaved lanes are merged at the end, exactly as
  in `ramtest.dll`.
- **Traffic.** Per iteration every byte of the region is written to DRAM 9 times (the fill and 8 transforms)
  and read about 11 times. In `default` cache mode it is read about 15 times, because every block is flushed
  before it is checksummed. Each block ends with a `sched_yield()` (`Sleep(0)` on Windows).

| RNG | Fill |
| --- | --- |
| `default` | `getrandom()` for every 4 KiB block (`RtlGenRandom` in Karhu) |
| `xorwow` | Marsaglia's xorwow over the whole region; per-thread state seeded once from `getrandom()` |

**Cache modes.** Karhu maps its memory uncached (`disabled`) or write-combining (`writecombine`). Linux has no
such user mappings, so those two use non-temporal stores in the transforms. `default` flushes like Karhu
(`clflushopt`, else `clflush`): the region after the fill and before the final checksum, and each block before
it is checksummed. On non-x86-64 machines there are no flushes or non-temporal stores.

| Mode | Transform stores | Flushes | Karhu |
| --- | --- | --- | --- |
| `disabled` | non-temporal (`movnti`) | as `default` | `PAGE_NOCACHE` memory |
| `writecombine` | non-temporal | none | `PAGE_WRITECOMBINE` memory |
| `default` | normal | region and every block | the same |
| `enabled` | normal | none | the same |

**FPU stress** (optional). Before each block's checksum, the worker runs Karhu's FPU loop 64 times. Eight values
(eight 4-wide vectors with AVX) go through dependent multiply, add, divide and subtract rings. It raises power
draw and temperature, which can expose memory-controller instability that only shows under load.

**Differences from Karhu.**
- Workers check the stop flag between blocks, not only between rounds, so Stop is quick on big regions.
- Each thread has its own allocation (page size, NUMA node, pinning) instead of a slice of one big one.
- A page-size phase ends between iterations, so no work is left unchecked.

## 6. Detecting and reporting errors

- **The error count is the number of iterations whose region checksum came back different**, per thread, as in
  Karhu. Any number of flipped bits in one region during one iteration counts as one error.
- At most **1000 errors are recorded in detail**. Each record has the time, coverage, phase, thread, page size and
  the expected and actual region checksums. Errors beyond 1000 are still counted. The checksum covers the whole
  region, so there is no word offset or bit pattern: Karhu doesn't report one either.
- **Stored or read-only.** After a mismatch the region is flushed (`clflush`) and checksummed again from DRAM:
  - *stored*: still wrong, so the data in memory is bad (cell, retention or write problem: tRFC, tREFI, tWR, VDD);
  - *read-only*: correct the second time, so only that read went wrong (read path / memory controller: RTT,
    VDDQ, VSOC, read timings).
- **Physical address.** As root, the record also gets the physical address of the region start (from
  `/proc/self/pagemap`).
- **DIMM temperature.** The hottest DIMM sensor (`spd5118`, `jc42`) at the time of the error, when there is one.
- **Summary.** At the end, the CLI, the GUI log and the history give a digest: how many mismatches, in how
  many thread regions, and how many stored vs read-only.
- The history log keeps the first 50 errors (time, and DIMM temperature when known), then writes "Game Over",
  as KGuiX does.
- With *Beep on error*, the terminal bell (CLI) or system beep (GUI) rings.

A detected error is a real mismatch between what was written and what was read. On a stable system the count is
always 0.

## 7. The numbers: coverage, speed, ETA

| Value | Definition |
| --- | --- |
| **Coverage** | Karhu's: every round a thread starts adds 0.125 × 0.075 = 0.9375 % of its share. One iteration (8 rounds) on every thread = 7.5 %; 100 % ≈ 13.3 iterations. |
| **Slowest thread** | the lowest per-thread coverage. Threads run at different speeds (P- and E-cores, SMT siblings, NUMA), so this is the figure that guarantees "every region tested N %". |
| **Test speed** | coverage × test size ÷ elapsed time (MB/s), the KGuiX average. |
| **Live rate** | the same over the last ≥ 0.5 s; this is what the graph draws. It moves in steps, one per round. |
| **Max speed** | highest test speed after the *max speed delay* coverage (default 15 %), so the slow start doesn't count. |
| **Per thread** | each worker's own coverage of its region and its error count. |
| **Next / ETA** | GUI: time to the next full 100 %, or to the coverage limit if one is set: `(target − slowest thread) × size ÷ speed`. CLI: end of a finite run only (§12). |
| **Page size, backed %** | the page size of the running phase and how much memory really got it (§4). |

The shown speed is Karhu's unit, not memory traffic. One iteration moves 20–24 region sizes through DRAM
(§5) but counts as 7.5 % coverage, so real traffic is roughly 300 times the shown speed. Coverage numbers
compare directly with Karhu's.

## 8. Stop conditions

| Condition | Checked | Option |
| --- | --- | --- |
| Coverage limit | at every round start; the test stops when **every thread** has reached it (finished threads keep testing, so the load stays the same) | `-c PCT` / *Max coverage* |
| Error limit | on every error | `-e N` / *Stop on error limit* (1–100 in the GUI) |
| Duration | every 10 ms by the controller | `-d TIME` / *Max duration* |
| User | Stop button, `Ctrl+C`, SIGTERM/SIGHUP | — |
| Failure | a region couldn't be allocated | — |

Stopping is cooperative. Workers check the stop flag between 4 KiB blocks, free their memory and exit. The
iteration in progress is not checked, as in Karhu. A second `Ctrl+C` in the CLI quits immediately (THP settings are still restored).

## 9. Page sizes and page-size iteration

Some faults only show with a particular page size: different sizes stress the TLB and page walks differently,
and the kernel places physical memory differently. Kaworu tests any size the kernel offers.

| Kind | How it's requested | Without root |
| --- | --- | --- |
| 4 KB | `MADV_NOHUGEPAGE` | always |
| THP 2 MB, mTHP 8 KB–1 MB | `MADV_HUGEPAGE` | only the size currently enabled in `/sys/kernel/mm/transparent_hugepage` |
| hugetlb 2 MB, 1 GB | `MAP_HUGETLB` | if pages are reserved in the pool |

**Picking an mTHP size needs root.** A process can't ask for a specific mTHP size; the kernel uses the largest
enabled one. As root, Kaworu enables only the phase's size (`madvise`) and sets the others to `never` for that
phase. The saved settings come back for 4 KB and hugetlb phases, at the end of the test, and on SIGINT, SIGTERM
or SIGHUP. The restore path is async-signal-safe.

**Iteration.** With several page sizes (`-p 2m,4k` or *Iterate*), phase *k* uses size *k* modulo the list length.
When every thread has reached `--rotate-every` % coverage of its own region in the phase (default 500 %), all
workers finish their current iteration, free everything, and re-allocate with the next size. The `auto` set follows memtest:
- **Without root**: the current THP size, then 4 KB.
- **As root**: the largest THP size, 4 KB, then every other THP size, largest first.

## 10. Threads and synchronisation

One controller thread and *N* workers synchronise on a barrier four times per phase:

```
controller                              workers
──────────                              ───────
pick page size, switch THP (root)
                 ── A ──                allocate + fault in + lock region
                 ── B ──
measure backed %, log the phase
                 ── C ──                Karhu iterations until stop or phase end
watch the duration, update the state
                 ── D ──                memory released
next phase, or finish: restore THP, release the lock
```

- Progress counters (rounds, errors, per-thread stats) are atomics. A snapshot never blocks a worker.
- Error records and messages are behind a mutex, which is only taken when something is found.
- The GUI polls every *Refresh interval* (default 150 ms). The CLI redraws every 0.25 s on a terminal, every 5 s
  when piped, and every 1 s in JSON mode.

## 11. Safety nets

- **One test at a time.** An `flock` on `$XDG_RUNTIME_DIR/kaworu.lock` (or `/tmp/kaworu-<uid>.lock`). Two tests
  would both claim most of the free memory.
- **OOM order.** `oom_score_adj = 1000`: if memory runs out, the test is killed, not your other programs.
- **Memory locking.** The soft `RLIMIT_MEMLOCK` is raised to the hard limit. Without `CAP_IPC_LOCK` the log
  gives the one-time fix: `sudo setcap cap_ipc_lock+ep <binary>`.
- **System settings.** THP settings changed for a phase are always restored, including when the test is
  interrupted by a signal.
- **Crash marker.** When a run starts, if the last history entry never got its result line (power loss, hard
  freeze, kernel panic: typical of an unstable overclock), `► STOPPED: ! CRASH !` is appended to it.
- **Signals.** SIGINT, SIGTERM and SIGHUP (Ctrl+C, `kill`, logging out) stop the test cleanly in both front ends
  and write its result, so they never leave a false crash marker. A second signal quits at once (THP settings are
  still restored).
- **Settings locked while running.** The GUI disables every setting, and the history controls, during a test.

## 12. Files and output formats

| File | Contents |
| --- | --- |
| `~/.config/kaworu/kaworu.conf` | settings, shared by the CLI and GUI (`kaworu-cli --save` writes them) |
| `~/.local/state/kaworu/history.log` | one entry per run, KGuiX format |

**History entry** (`64 / 4` = MB / threads):

```
〚 2026-12-09 06:28:17 〛
 ► TESTING:	64 / 4
    Pages:	2 MB
    Mode:	cache default, rng default
 ► STOPPED:	** PASS **
    MemUsage:	0.1 %
    Duration:	0:00:00:03
    Coverage:	40075 %
    MaxSpeed:	7496.021
    MinThread:	39870 %
    DimmTemp:	33.8 → 35.0 °C (max 35.3)
```

The verdict is `** PASS **`, `N Error(s)`, `ABORTED` (memory couldn't be allocated) or `Cancelled` (stopped before
any speed was recorded). On ECC systems with EDAC, corrected and uncorrected counts are added to it, e.g.
`** PASS ** (2 ECC-corrected, 0 uncorrected)`. Runs with errors get a `Summary:` line (§6).

**JSON mode** (`kaworu-cli --json`) prints one object per line, with an event type: `start`, `progress` (about
every second), `page` (phase change), `error`, `message` and `finish` (result and stop reason).
`error` carries `expected`, `actual` and `xor` as hex strings, `phase`, `repeatable` (stored vs read-only), and
`phys` and `dimm_c` when known. `progress` and `finish` carry `min_thread_coverage`; `finish` adds the error
`summary`, `ecc_corrected`/`ecc_uncorrected` (with EDAC) and `dimm_start_c`/`dimm_max_c`/`dimm_end_c`.
`progress` also has `passes`, `page_label`, `active_threads`, `peak_rate_mb_s`, and when they apply
`phase_progress` (%), `rotate_in_s` and `eta_s`.

**Live CLI line.** On a terminal, one line redrawn every 0.25 s and cut to the terminal width (lowest-priority
fields go first: threads/cache, rotation, passes and % of peak, DIMM, then speed and time):

```
2M THP 1/2 | rot 0:00:00:41 | cov 512.3% min 498.1% | pass 4 | 48.2 GB/s 97% pk | 32 thr default | DIMM 41.5°C | 0:00:03:12 ETA 0:00:01:05 | errors 0
```

- page size and mechanism of the running phase (`4K`, `2M THP`, `1G HugeTLB`), phase *k* of *n*, and how much
  memory really got it when below 100 %; `rot` = time to the next page-size rotation;
- `cov` = KGuiX coverage, `min` = slowest thread, `pass` = full passes of every region (whole `min` hundreds);
- the test speed over the last ≥ 0.5 s in Karhu's unit (§7) and its share of the peak so far (yellow below
  90 %: throttling or background load);
- `ETA` = end of a finite run (coverage limit from the slowest thread's own pace, or duration, whichever is first);
- errors in red with their rate per minute.

When piped, the same data as one `key=value` record every 5 s:

```
t=0:00:03:12 state=running page=2M-THP phase=1/2 rotate_in=0:00:00:41 cov=512.3 min_cov=498.1 passes=4 rate_gbs=48.2 peak_gbs=49.7 threads=32 cache=default dimm_c=41.5 eta=0:00:01:05 errors=0 err_per_min=0.00
```

**Exit status**: `0` passed, `1` errors found, `2` bad usage, `3` could not run, `130` stopped by a signal.

## 13. KGuiX → Linux mapping

KGuiX 2.1.4.1 is a .NET 6 WPF app. Its test engine is Karhu's licensed `ramtest.dll` (`StartTest`, `StopTest`,
`GetCoverage`, `GetErrorCount`, `SetCpuCache`, `SetRng`, `SetStressFpu`). Kaworu's engine mirrors its
algorithm, coverage and options (§5).

| KGuiX / Windows | Kaworu / Linux |
| --- | --- |
| `ramtest.dll`: `VirtualAlloc`, OpenMP threads | `mmap` + `madvise`/`MAP_HUGETLB`, `std::thread` workers with barriers |
| `RtlGenRandom` (`SystemFunction036`) | `getrandom()` |
| `Sleep(0)` between blocks | `sched_yield()` |
| `GlobalMemoryStatusEx` | `/proc/meminfo` |
| `SetProcessWorkingSetSize` ("free memory") | drop caches + compact memory (root, via `pkexec`) |
| Process priority class | `SCHED_IDLE`, `nice -10` or `SCHED_RR` on the worker threads |
| Admin check | euid, `CapEff` (`CAP_IPC_LOCK`, `CAP_SYS_NICE`), `RLIMIT_MEMLOCK` |
| No memory locking | `mlock`; `oom_score_adj` 1000 so the test is killed before your programs |
| Single-instance mutex | `flock` on `$XDG_RUNTIME_DIR/kaworu.lock`: one test at a time across CLI and GUI |
| `user.config` + `history.log` | `kaworu.conf` + `history.log` (same entry format, crash marker) |
| WMI-free memory panel | `/sys/devices/system/{cpu,node}` topology and caches, `/sys/class/hwmon` temperatures (incl. DIMM `spd5118`), SMBIOS type 17 DIMMs (root) |

Carried over from KGuiX:
- Auto size of 95 % of free memory, rounded to the thread count.
- Coverage limit 5000 %, error limit 1–100, beep on error.
- Max-speed delay of 15 % coverage, refresh interval 10–1000 ms (default 150 ms).
- Error log of 50 entries, then "Game Over".
- Settings locked while a test runs, confirmation before closing during a test.
- Keep on top, save window position, tooltips toggle, dark/light theme.

## 14. Limits: what a pass does and doesn't prove

- **Only the memory under test is tested.** Memory used by the kernel, your desktop and the ~5 % left free is
  not. Close big programs for the widest coverage.
- **No location.** An error names the thread region (and its physical start address as root), not a word or a
  DIMM slot. Swap or reseat modules to locate a bad one.
- **ECC hides what it corrects.** On ECC systems, corrected errors never reach the test. When the kernel's EDAC
  driver is loaded, Kaworu reports how many errors ECC corrected during the run; DDR5's on-die ECC is invisible to
  any software.
- **Random patterns, not march tests.** Kaworu is a load test in the style of KGuiX/Karhu: random data at full
  bandwidth on every thread. It doesn't run memtest86-style address or moving-inversion patterns, and it doesn't
  replace them for diagnosing a defective module.
- **Longer is stronger.** 1000 % is a quick check. For an overclock, 5000 % or several hours is common practice,
  and some instability only shows when the system is warm.
