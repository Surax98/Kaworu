# 🌙 Kaworu

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="Kaworu_logo_white.png">
    <source media="(prefers-color-scheme: light)" srcset="Kaworu_logo_black.png">
    <img alt="Kaworu" src="Kaworu_logo_white.png">
  </picture>
</p>

> *"You're fragile, like glass. Especially your overclock."*
>
> Named after Kaworu Nagisa, the Fifth Child of *Neon Genesis Evangelion*, who could sync with any Eva
> without even trying. Kaworu syncs with every byte of your RAM and tells you, gently, whether it is stable. 🎹

A multi-threaded **RAM stability tester for Linux**, with a CLI and a Qt6 GUI.
A clean-room Linux successor of KGuiX, with memtest's page-size selection and rotation.

![Kaworu GUI](docs/screenshot.png)

## ✨ Features

- 🧵 One pinned thread per physical core (then SMT siblings), memory placed on each thread's NUMA node
- 📈 Live coverage, speed and per-thread view; stops at a coverage, duration or error limit
- 📐 Any page size the kernel offers: 4 KB, THP/mTHP and hugetlb, or rotate through several
- 🧊 CPU cache modes, two RNGs and an optional FPU stress, as in KGuiX
- 🌡️ System view: CPU topology, caches, temperatures (incl. DIMMs), memory modules, privileges
- 🧪 The Karhu RAM Test algorithm and coverage scale, so percentages compare directly with KGuiX
- 🚨 Every error reports the thread, region checksums and whether the bad data is stored; results go to a KGuiX-style history log

## 📦 Requirements

- `cmake` ≥ 3.21 and a C++20 compiler
- Qt6 `base` + `svg` ≥ 6.4 for the GUI (optional, skipped if missing)

## ⬇️ Download (any Linux x86-64)

Grab `kaworu-<version>-linux-x86_64.tar.gz` from the **Releases** page, unpack it and run `./kaworu-gui`.
It needs glibc ≥ 2.39 and Qt6 ≥ 6.4 (`qt6-base` + `qt6-svg`) installed.

📌 Kaworu locks its test memory in RAM so none of it gets swapped out untested. Without root that needs
`setcap cap_ipc_lock+ep`: the GUI offers it under **System → Privileges** (asks for your password once).

## 🔨 Build

```sh
cmake -S . -B build
cmake --build build -j
cmake --build build --target cap   # optional: let kaworu-cli lock memory without root
```

## 🚀 Usage

**GUI**

```sh
./build/kaworu-gui
```

Set the test size (or **Auto**, 95 % of free memory), pick a page size, then press **Start**. 🟢

**Terminal**

```sh
./build/kaworu-cli -m 95% -c 1000                # stop at 1000 % coverage
./build/kaworu-cli -m 16G -p 2m,4k --rotate-every 500
./build/kaworu-cli --info                        # memory, topology, sensors, DIMMs, page sizes
```

| Option | Meaning |
| --- | --- |
| `-m SIZE` | test size: `95%` of free memory, `16G`, `4096M` |
| `-t N` | threads (`auto` = every CPU) |
| `-c N` | stop at `N` % coverage |
| `-d TIME` | stop after `90s`, `30m`, `2h` |
| `-p 2m,4k,…` | page sizes, rotated in order (`-p list` shows what this kernel offers) |
| `--rotate-every N` | switch page size every `N` % coverage |
| `--save` | save these options as the GUI's settings |

`kaworu-cli --help` lists every option. KGuiX flags (`-size`, `-threads`, …) work too.
`Ctrl+C` stops after the current block; a second one quits at once.
Exit code `0` = passed ✅, `1` = errors found ❌, `2` = bad usage, `3` = could not run, `130` = stopped.

Settings live in `~/.config/kaworu/kaworu.conf`, history in `~/.local/state/kaworu/history.log`.

## 📖 How it works

The test algorithm, memory allocation, page sizes, error reporting and what every number means:
**[docs/how-it-works.md](docs/how-it-works.md)**.

## 🧪 Tests

```sh
ctest --test-dir build --output-on-failure
```

## 📁 Layout

```
core/    test engine, settings, system info (no Qt)
cli/     kaworu-cli
gui/     kaworu-gui (Qt6): sources, theme/, icons/, fonts/
tests/   unit tests and the GUI self-test
docs/    how-it-works.md (in-depth guide), BUGS.md (bug ledger), screenshot
```

## 📜 Credits

Behaviour modelled on KGuiX 2.1.4.1; the engine is original code. Fonts: Inter and JetBrains Mono, SIL Open Font License.
