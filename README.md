<p align="center">
  <img src="assets/logo.png" alt="OnionHEN" height="128" width="128"/>
</p>

<p align="center">
  <b>OnionHEN</b><br/>
  An all-in-one HEN and Toolbox for PlayStation 5
</p>

<p align="center">
  <a href="README_ZH.md">简体中文</a>
  ·
  <b>English</b>
</p>

<p align="center">
  <b><a href="#onionhen-mod">Mod</a></b>
  ·
  <b><a href="#features">Features</a></b>
  ·
  <b><a href="#run">Run</a></b>
  ·
  <b><a href="#build">Build</a></b>
  ·
  <b><a href="#configuration">Configuration</a></b>
  ·
  <b><a href="#support">Support</a></b>
  ·
  <b><a href="#credits">Credits</a></b>
</p>

---

<p align="center">
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-GPLv3-blue.svg" alt="license"/></a>
  <img src="https://img.shields.io/badge/Platform-PlayStation%205-003791?style=flat&logo=playstation" alt="PlayStation 5"/>
  <img src="https://img.shields.io/badge/C-00599C?style=flat&logo=c&logoColor=white" alt="C"/>
  <img src="https://img.shields.io/badge/C++-00599C?style=flat&logo=cplusplus&logoColor=white" alt="C++"/>
  <img src="https://img.shields.io/badge/Build-CMake-064F8C?style=flat&logo=cmake" alt="CMake"/>
</p>

<p align="center">
  OnionHEN is a modular payload stack for the PS5. One entry ELF prepares
  the system, injects a ShellUI Toolbox,<br/>and then runs overlays, cheats,
  payloads, and background services.
</p>

<p align="center">
  <img src="assets/gtavi_overlay_01.jpg" alt="GTA VI with the OnionHEN Mod stats bar (redrawn from the overlay's live values): FPS, frame generation, CPU, GPU, RAM, render resolution, draws, upscaler, APU power, HDR"/>
</p>

<p align="center">
  <img src="assets/gtavi_overlay_02.jpg" alt="GTA VI causeway with the OnionHEN Mod stats bar (redrawn from the overlay's live values)"/>
</p>

<p align="center">
  <img src="assets/gtavi_overlay_03.jpg" alt="GTA VI frame made by frame generation, with the OnionHEN Mod stats bar (redrawn from the overlay's live values)"/>
</p>

<p align="center"><sub>
  GTA VI on PS5 with the OnionHEN Mod overlay (Compact layout), FSR4 upscaling 1080p → 1440p and
  frame generation on; the third picture is a generated frame. ShellUI draws the overlay above the
  game, so console captures don't contain it: the stats bar here is redrawn on a PC from the
  overlay's live values (<code>/data/onion-overlay-panel.json</code>). Shots from the 2026-12-07
  test build, whose own DRAWS counter is now off (DRAWS comes from the frame-generation payload).
</sub></p>

<br>

# OnionHEN Mod

This fork adds a field-driven in-game overlay to OnionHEN. It is based on
upstream **v1.0.0-beta3** (`446944d`, "eliminate ShellUI UI-thread hangs and
false Rest Mode recovery"). That is the last commit upstream published under
GPL-3.0. Upstream went closed-source on 2026-12-07: `main` now holds only a
README, and the `v1.0.0-beta3` tag points there. This repository keeps the
GPL source and the mod on top of it.

### What the mod changes

- **Three overlay layouts**, picked in *Toolbox → Monitoring & Display → Overlay style*:
  - **Compact** (vi: Gọn): one line.
  - **Detailed** (vi: Chi tiết): columns grouped PERF / CPU / GPU / MEM / PWR / NET / SYS.
  - **FPS only** (vi: Chỉ FPS): FPS and frame time only.
- **Per-field toggles** for the Compact and Detailed layouts. They are stored as
  names in `overlay.bar_fields` / `overlay.detail_fields`, so old configs keep
  working when fields are added.
- **Frame pacing:** FT, 1% / 0.1% low, max, P50 / P95 / P99, stutter count,
  FPS at v-sync, FPS source.
- **System readings:**
  - RES and RENDER (the game's output and internal render resolution).
  - RSS, THREADS, PROC.
  - CPU THREAD and GAME CPU (per-thread CPU time of the running title).
  - PWR, POWER TIME, BOOTS, PWRCAUSE.
  - NET, TID, APP VER, GAME SDK, FW, MODEL, UPTIME, KSTUFF, USER, APU POWER.
- **Colours:** temperatures and fan duty turn amber or red as they rise
  (70 / 85 °C, 70 / 90 %).

### Overlay fields

Every field can be switched on or off in *Toolbox → Monitoring & Display →
Overlay fields*. The first column is the name in that menu, the second the
short label the Compact layout draws. Fields marked **GTA VI only** are listed
again in the next section.

**PERF**

| Field | Label | Shows | Example |
|---|---|---|---|
| FPS | FPS | Frames per second of the running title | `60` |
| FRAME | FT | Frame time | `16.7ms` |
| 1% LOW / 0.1% LOW | 1%L / 0.1%L | FPS of the slowest 1 % / 0.1 % of frames | `52` |
| FPS MAX | MAX | Highest FPS in the window | `61` |
| FRAME P50 / P95 / P99 | P50 / P95 / P99 | Frame-time percentiles | `17.1ms` |
| STUTTER | STUT | Frames much longer than the median | `3` |
| FPS V-SYNC | VSYNC | Display flips per second | `120` |
| FPS SOURCE | SRC | Where FPS is read from | `VSYNC` |
| RES | RES | Output resolution and refresh | `3840x2160@120` |
| RENDER | RENDER | Internal render resolution before upscaling | `1920x1080` |
| FRAME TOTAL | FRAME | Frames shown per second, generated ones included (**GTA VI only**) | `119.9` |
| FRAME REAL | REAL | Frames the game rendered per second (**GTA VI only**) | `40.0` |
| FRAME GEN | GEN | Generated frames per second, FRAME minus REAL (**GTA VI only**) | `79.9` |
| FG | FG | Frame generation: real → shown rate and mode (**GTA VI only**) | `40.0 → 119.9 (x3 MVFG)` |
| UPSCALE | UPS | Upscaler and its input → output (**GTA VI only**) | `FSR4 1080p → 1440p` |
| OUTPUT | OUT | Picture the FG tool presents (**GTA VI only**) | `HDR 10-BIT` |
| GPU TIME | GPU | GPU time per frame, plus frame-gen cost (**GTA VI only**) | `21.4ms +3.6 FG` |

**CPU**

| Field | Label | Shows | Example |
|---|---|---|---|
| CPU TEMP | CPU | CPU temperature | `62°C` |
| CPU | CPU | Average CPU use | `38%` |
| CPU ALL | CPU | Use of each of the 8 cores | `40 35 52 …` |
| CPU THREAD | THR | The two busiest threads of the title, CPU ms per frame | `Main 9.8 \| Render 7.1ms` |
| GAME CPU | GAME | All threads of the title together, in busy cores | `3.42 cores` |

**GPU**

| Field | Label | Shows | Example |
|---|---|---|---|
| GPU TEMP | GPU | GPU temperature | `66°C` |
| VRAM | VRAM | Video memory in use | `71%` |
| DRAWS | DRAW | Draw calls per frame; `~` = lower bound (**GTA VI only**) | `7328` |
| PRIMS | PRIM | Primitives sent per frame, before culling (**GTA VI only**) | `1.40M` |
| GPU CLOCK | GPU | GPU clock (**GTA VI only**) | `2230MHz` |

**MEM**

| Field | Label | Shows | Example |
|---|---|---|---|
| RAM | RAM | System memory in use | `5120MB` |
| RSS | RSS | Resident memory of the title | `9800MB` |
| THREADS | THR | Threads of the title | `142` |
| PROC | PROC | Running processes | `61` |

**PWR**

| Field | Label | Shows | Example |
|---|---|---|---|
| PWR | PWR | Power draw | `180W` |
| APU POWER | APU | APU power | `121W` |
| FAN | FAN | Fan duty | `45%` |
| FAN MODE | FAN | Fan threshold set in OnionHEN, or AUTO | `AUTO` |
| POWER TIME | PTIME | Total powered-on hours | `812h` |
| BOOTS | BOOTS | Boot count | `530` |
| PWRCAUSE | CAUSE | Code of the last power-on cause | `2` |

**NET / SYS**

| Field | Label | Shows | Example |
|---|---|---|---|
| IP | IP | Console IP address | `192.168.1.10` |
| NET | NET | Network down / up | `120/14 KB/s` |
| TID | TID | Title ID of the running game | `PPSA38500` |
| APP VER | VER | Game version | `01.002.003` |
| GAME SDK | SDK | SDK the game was built with | `10.00` |
| FW | FW | System firmware | `4.03` |
| MODEL | MODEL | Console model | `CFI-1216A` |
| UPTIME | UP | Time since boot | `02h15m` |
| KSTUFF | KSTUFF | Whether kstuff is loaded | `ON` |
| USER | USER | Signed-in user ID | `0x1A2B3C4D` |

A field with nothing to show yet is left out of the line.

### GTA VI-only fields

These fields come from the FSR4 / frame-generation payload that runs inside
GTA VI (`PPSA38500`). It writes them to `/data/ps5-fg-status.txt` (and GPU
CLOCK to its sensor file); OnionHEN only reads and draws them:

| Field | Where the number comes from |
|---|---|
| FG | `fg=` / `base=` / `out=`: frame generation on or off, real → shown rate, mode |
| UPSCALE | `ups=` / `rin=` / `rout=`: upscaler, input and output resolution |
| FRAME TOTAL, FRAME REAL | `total=` / `real=` (measured), else `out=` / `base=` |
| FRAME GEN | FRAME TOTAL minus FRAME REAL |
| OUTPUT | `hdr=`: HDR 10-bit or SDR 8-bit |
| DRAWS | `draws=` / `dapx=`: draw calls the payload counts in the frame |
| PRIMS | `prims=` / `papx=`: primitives sent per frame |
| GPU TIME | `gpu=` / `gb=` / `gfg=`: GPU ms per frame, GPU-bound share, frame-gen cost |
| GPU CLOCK | GPU MHz from the payload's sensor line |

The overlay hides these fields in every other title, even when an old status
file is still fresh. In the field menu they are marked **GTA VI only**. To
support another title ID, add it to `kGtaViTitleIds` in
`source/libonion_settings/include/onion/overlay_fields.hpp`.

DRAWS and PRIMS are counted by the FG payload, not by OnionHEN.

### DRAWS

DRAWS comes from the FG payload's `draws=` (GTA VI only). OnionHEN's own
counter, described below, is built but **off** (`ONION_DRAW_SCAN` in
`source/daemon/source/daemon_stats.cpp`): the PS5 rebooted twice on
2026-12-07 while it ran. Its walks made about 10,000 kernel reads a second,
and the SDK's kernel read/write primitive takes no lock, so another thread
using it at the same moment can send a kernel read or write to the wrong
address. It stays off until that is serialised and proven on long runs.

How the own counter works (when built with `ONION_DRAW_SCAN=1`): the daemon
reads the title's command stream from outside the title, read-only:

1. About 30 s after a title starts, it walks the title's page tables.
2. It reads 512 bytes of every 64 KiB block of the title's writable memory to
   find the blocks that hold GPU commands (PM4). It reads only those in full
   and collects every `INDIRECT_BUFFER` packet that has the CHAIN bit.
   Reading all of the title's memory would take ~40 minutes (~45 MiB/s).
3. A frame is a short kick that chains through segment after segment. The
   heads of those chains are the links that no other chain leads into.
4. Every second it walks the best heads again and counts draw packets. The
   chain with the most draws is the last fully recorded frame.

The overlay shows the median of the last three seconds. A `~` before the
number means it is a lower bound: some of the draws are multi-draw packets
whose real count lives in GPU memory. Uncached pages and pages above RAM are
never read. Logs: `draw-scan:` lines in `/data/OnionHEN/OnionHEN.log`.

### Install

Load `OnionHEN.elf` (`build/bin/OnionHEN.elf`) the same way as stock OnionHEN, for example with a payload
manager or `elfldr` on port 9021. The mod keeps upstream's settings file;
`overlay.layout`, `overlay.bar_fields` and `overlay.detail_fields` are added
to it.

### Mod log

| Date | Change |
|---|---|
| 2026-12-07 | README: full table of overlay fields (menu name, label, what it shows, example) and of the GTA VI-only fields with the status-line keys they come from. |
| 2026-12-07 | OnionHEN's own DRAWS counter is OFF after two console reboots while it ran; DRAWS comes from the FG payload's `draws=` again (GTA VI only). |
| 2026-12-07 | Safety after a console reboot (cause unknown): DRAWS reads the title's page tables only once per scan and then reads only pages it saw mapped, and no page-table pointer outside RAM is ever followed (also for the other cross-process readers). |
| 2026-12-07 | Remote shots: create `/data/onion-overlay-shot` (empty file or folder) and the overlay writes the panel it shows (texts, places, colours, font size, background) to `/data/onion-overlay-panel.json`, then removes the switch. A PC tool can redraw the panel onto a shot of the game buffer, which never has it. |
| 2026-12-07 | DRAWS shows after about a minute instead of never: OnionHEN reads 512 bytes of each 64 KiB block first and reads in full only the blocks that hold GPU commands (reading all of a title's memory took ~40 minutes). |
| 2026-12-07 | DRAWS counted by OnionHEN itself from the title's command stream (any title, no FG payload). DRAWS is no longer GTA VI only. |
| 2026-12-07 | Rebased onto upstream v1.0.0-beta3 (`446944d`): runtime singleton, kqueue housekeeping, event-driven FPS sampler, LLVM 18 / Python packer build. GTA VI-only fields are hidden in other titles and marked in the field menu. |
| 2026-12-07 | Hang fix: the stats thread no longer looks up `sceKernelGetSocClock`. Toolbox opens again with the overlay on. |
| 2026-12-06 | DRAWS / GPU TIME / PRIMS from the FG status line. UPS shows FSR4 full. APU W and GPU MHz read by the mod itself. FG rates sit next to FPS, with one decimal. |
| 2026-12-06 | GEN, OUTPUT (HDR / SDR), STARTING / APPLYING states. Warm and hot colours. Status-line format of FSR4 build F4s2 pinned. |
| 2026-12-06 | APU W, GPU MHz, FRAME and REAL from the FG tool's files. |
| 2026-12-04 | FG / UPS fields from the frame-generation status file. RENDER takes the upscaler input while the file is fresh. |
| 2026-12-04 | DRAWS: draw calls per frame counted from inside the title (`plugins/drawstat`). Plugin loads are rationed after the first hardware run crashed a title. |
| 2026-12-03 | CPU THREAD / GAME CPU: per-thread CPU time of the title. |
| 2026-12-02 | RENDER: internal resolution from depth-bound passes in the GPU context-register shadow, held through menus. THREADS / RSS fix. |
| 2026-12-01 | First mod release: field-driven overlay (Compact / Detailed / FPS only layouts, per-field toggles), frame-pacing fields, RES. |

# Features

OnionHEN is a practical homebrew stack for jailbroken PS5 consoles.

- **ShellUI Toolbox** — a settings page injected into the PS5 ShellUI
- **System preparation** — raise privileges, remount filesystems, and block the update partition
- **fSELF / fPKG** — uses the kstuff you load yourself; OnionHEN does not bundle or start it
- **Plugin runtime** — discovers, validates, starts, stops, and removes descriptor-bearing plugin ELFs
- **PS5 FTP server** — available as the optional external `onionHEN-ftpsrv-plugin`
- **ShadowMount+** — available as the optional external `onionHEN-shadowmountplus-plugin`
- **Remote Play pairing** — enable the native PS5 Remote Play service, generate a pairing PIN, and register a client from the Network section
- **User payload manager** — start and stop user-provided `.elf` payloads, with optional auto-start
- **Custom PKG Installer** — scan up to eight configured `/data` or `/mnt` folders for PS4 PKG files and submit them to the system installer
- **Game overlay** — an in-game bar for FPS, CPU, GPU, RAM, temperatures, and network info
- **Cheat engine** — local JSON, SHN, MC4, and ShnExt files in `/data/OnionHEN/cheats/` that can be toggled while a game is running
- **Game Patches (XML)** — standalone menu and lifecycle for `PS-Game-Patch` XML files in `/data/OnionHEN/patches/xml/`, with persistent per-game toggle state and automatic application on game launch
- **Forced 120Hz output** — optional global switch (off by default) that unlocks `kHFR`/`kVRR` app attributes in `SceShellCore` and forces `120Hz` VideoOut on game launch (credit: [illusionyy / ps-patch-system](https://github.com/illusionyy/ps-patch-system))
- **DPI v2** — available as the optional external `onionHEN-dpiv2-plugin`
- **Console tools** — account activation, external HDD, Title IDs, fan control, shortcuts, and game options
- **App jailbreak** — allowlisted homebrew can ask the daemon for extra privileges through a sandbox FIFO
- **Resilient runtime** — the critical daemon and utility daemon run apart; the main daemon can restart the utility
- **Shared configuration** — the Toolbox and daemons use one versioned `config.ini`

OnionHEN does not include a kernel exploit. The first hop still needs an
external `elfldr` on **9021**. After that, OnionHEN starts its own private
loader on **9020** for later ELF and user-payload launches.

<br>

# Run

### Requirements

1. A jailbroken PS5
2. An external [PS5 `elfldr`](https://github.com/ps5-payload-dev/elfldr) listening on port **9021** for the first hop

### Load OnionHEN

1. Run the kernel exploit and start the external `elfldr` service.
2. Send `OnionHEN.elf` through the loader your exploit host provides.
3. Load your own kstuff, then send OnionHEN. If kstuff is not already loaded, OnionHEN stops and shows a notice.
4. Open PS5 Settings and enter the OnionHEN Toolbox.

Startup is sequential. After the first hop, OnionHEN uses its own
`onion_elfldr.elf` on port **9020** and keeps **9021** only as a fallback.

```text
OnionHEN.elf → bootstrapper → onion_elfldr.elf (:9020) → util.elf → daemon.elf → Toolbox
```

External plugins are discovered and started by the daemon. The user loads
kstuff before OnionHEN. Startup checks with `mprotect` and does not continue
when that check fails.

### FTP server

FTP is provided by the separate
[`onionHEN-ftpsrv-plugin`](https://github.com/OnionBuddies/onionHEN-ftpsrv-plugin).
Install it as `/data/OnionHEN/plugins/FTPS00001.elf`; OnionHEN discovers and
starts the plugin, and its dynamic settings page provides enable, port, and
restart controls. The plugin retains upstream `ftpsrv` commands such as
`KILL`, `SELF`, `SCHK`, `MTRW`, and `AUTHID` where supported.

### ShadowMount+

ShadowMount+ is provided by the optional external
[`onionHEN-shadowmountplus-plugin`](https://github.com/OnionBuddies/onionHEN-shadowmountplus-plugin).
Install its descriptor-bearing ELF under `/data/OnionHEN/plugins/`; the daemon
then owns discovery, start, stop, replacement, and removal. Its dynamic
page provides an immediate scan action. The plugin requires your own `kstuff` and keeps
its own options under `/data/shadowmount/config.ini`.

### DPI (network package installer)

DPI v2 is provided by the optional external
[`onionHEN-dpiv2-plugin`](https://github.com/OnionBuddies/onionHEN-dpiv2-plugin).
Install it as `/data/OnionHEN/plugins/DPIV00001.elf`; OnionHEN discovers and
starts it, and its dynamic settings page provides enable, API port, WebUI port,
and restart controls. The browser remains the installer interface, including
chunked uploads, queue management, staged-file reuse, and SSE progress. The
default WebUI URL is `http://<console>:12800`.

### Remote Play

Remote Play pairing is available from **Toolbox → Network → Remote Play**.
The current account must already be activated. If it is not, OnionHEN blocks
the Remote Play page and directs you to **Toolbox → Account → Account
activation**. Once the account is activated, OnionHEN enables the Remote Play
registry setting and displays the pairing PIN. Enter that PIN in the official
Remote Play client while the page is open; OnionHEN uses the native PS5 Remote
Play service to confirm the registered device.

The feature provides pairing and registration only. Video streaming and client
transport remain handled by Sony's native Remote Play service.

### Payloads

Place standalone payloads in:

```text
/data/OnionHEN/payloads/
```

Only plain `.elf` files are supported. Auto-start can be turned on in the Toolbox;
OnionHEN remembers that choice with a matching `.auto_start` file next to the ELF.

All `.elf` filenames use the same Payload page, loader, and auto-start flow. A
recorded running instance is left running by later launch and auto-start
requests. OnionHEN plugins are a separate category and belong in
`/data/OnionHEN/plugins/`.

### Cheats

Put cheat files in one directory. Names are `TITLEID_VERSION`, with an
optional process and 8-hex source ID:

```text
/data/OnionHEN/cheats/<TITLE_ID>_<VERSION>[_<PROCESS>][_<SOURCE_ID>].json
/data/OnionHEN/cheats/<TITLE_ID>_<VERSION>[_<PROCESS>][_<SOURCE_ID>].shn
/data/OnionHEN/cheats/<TITLE_ID>_<VERSION>[_<PROCESS>][_<SOURCE_ID>].mc4
/data/OnionHEN/cheats/<TITLE_ID>_<VERSION>[_<PROCESS>][_<SOURCE_ID>].ShnExt
```

`PROCESS` is optional. `SOURCE_ID` is a stable physical-source discriminator.
OnionHEN loads every compatible source for the title/version/process, so
independent JSON, SHN, MC4, and ShnExt files can coexist. A source with an
explicit process is only used for that process; a source without one is generic.

Cheats load from disk. If a file changes, OnionHEN reloads it without restarting the whole stack.

`DOWNLOAD_CHEATS` downloads a cheat catalog ZIP over HTTPS (GitHub or cnb.cool), extracts the `cheats/` tree, and copies `json/`, `shn/`, and `mc4/` files into this directory with their original names. `[cheats] mirror=auto` uses cnb.cool when the UI/system language is Simplified Chinese, otherwise GitHub.

### Game Patches (XML)

Game patches are intentionally separated from Cheats because their lifecycles differ: cheats only live while a game is running, whereas XML patches are pre-configured per title and applied automatically as soon as the game starts.

Place Illusion `PS-Game-Patch` XML files in:

```text
/data/OnionHEN/patches/xml/<TITLE_ID>.xml
/data/OnionHEN/patches/xml/<TITLE_ID>_<VERSION>.xml
```

You can also import `.xml` files into `/user/data/OnionHEN/patches/xml/` through the built-in File Browser. Persistent per-game toggle state is stored in `/data/OnionHEN/patches/state/<TITLE_ID>.json`. Online XML catalog sync is not included.

Open **Toolbox → Game → Game Patches (XML)** or press `Options` on a game tile on the PS5 home screen (**★ OnionHEN Game Patches**) to browse installed XML patches, pre-toggle patches before launching a title, or toggle patches live while a game is running.

XML patches match active `TitleID` and `AppVer` metadata (comma-separated versions and `AppVer="mask"` are supported). Direct addresses are resolved relative to `ImageBase` (default `0x00400000`) and `AppElf`. Supported types are `byte`, `bytes16`, `bytes32`, `bytes64`, `bytes` (up to 1024 bytes), `float32`, `float64`, `utf8`, and `utf16`, plus pattern types `mask` and `mask_jump32` (two-digit hex pairs with `?`/`??` wildcards, signed `Offset`, and `Size` >= 5 for `mask_jump32`). Both the source pattern and exact `Target` code-cave signature in `mask_jump32` must resolve uniquely in executable ranges. Integer literals accept decimal, `0x`/`#`/`$`-prefixed hex, and unprefixed hex literals used in `PS-Game-Patch` XMLs; strings support `\n`, `\t`, `\r`, `\0`, `\\`, and `\xHH` escapes. Disabling a patch restores the original bytes captured before enabling (refusing to overwrite if live memory was modified elsewhere).

For example, a `CUSA00001_01.00.xml` file can contain:

```xml
<Patch>
  <TitleID><ID>CUSA00001</ID></TitleID>
  <Metadata Name="Example 60 FPS" AppVer="01.00" AppElf="eboot.bin">
    <PatchList>
      <Line Type="bytes32" Address="0x00412345" Value="0x00000001"/>
    </PatchList>
  </Metadata>
</Patch>
```

<br>

# Build

### Dependencies

| Dependency | Purpose |
| --- | --- |
| [PS5 Payload SDK](https://github.com/ps5-payload-dev/sdk) | Prospero compiler, target headers, runtime, and CMake wrapper |
| CMake 3.20+ and Ninja | Configure and build the payload graph |
| Clang / LLVM | Compile the `x86_64-sie-ps5` targets |
| Python 3 | Generate i18n catalogs and LZMA-pack the bootstrapper |
| `rsvg-convert` or ImageMagick | Rasterize SVG menu icons |
| Git | Check out the source tree |

### Full build

```shell
export PS5_PAYLOAD_SDK=/path/to/ps5-payload-sdk
./scripts/build.sh --jobs 8
```

The script configures the project and builds the embed chain in the required
order. kstuff is not downloaded or embedded.

For the reproducible Docker build:

```shell
docker compose build onionhen-build
docker compose run --rm onionhen-build
```

### Common options

| Option | Description |
| --- | --- |
| `--build-type Debug\|Release` | Select the CMake build type |
| `--build-dir <path>` | Override the default `build/` directory |
| `--cache-dir <path>` | Override `.cache/dependencies/` |
| `--stub-missing` | Accepted for compatibility; no external ELF is staged |
| `--skip-unpacker` | Stop after building the bootstrapper |

Run `./scripts/build.sh --help` for the complete option list.

### Outputs

| Path | Description |
| --- | --- |
| `build/bin/OnionHEN.elf` | Final payload sent to the console |
| `build/bin/bootstrapper.elf` | Uncompressed bootstrapper |
| `build/bin/bootstrapper.elf.lzma` | Bootstrapper embedded by the final payload |
| `build/bin/daemon.elf` | Critical daemon |
| `build/bin/util.elf` | Utility daemon |
| `build/bin/shellui.elf` | Toolbox injection payload |
| `build/lib/*.a` | In-tree static libraries |

Build outputs stay in `build/`. Downloads are cached in `.cache/dependencies/`.
Nothing is written back into `source/`.

### Tests

Host tests cover settings, IPC, payload helpers, cheat parsers, relocation,
Toolbox routing, and shared platform code:

```shell
make -C source/util/tests clean
make -C source/util/tests test -j8
```

Linking the host tests needs Keystone (auto-detected via `pkg-config` or
`/opt/homebrew`, `/usr/local`, `/usr`; override with `KEYSTONE_PREFIX=...`).
On Linux, run `scripts/install-libkqueue.sh` first. The distro `libkqueue`
package does not report a new file in a watched directory, so the
directory-watch tests fail.

<br>

# Configuration

OnionHEN reads and writes the same config in two places:

```text
/data/OnionHEN/config.ini
/user/data/OnionHEN/config.ini
```

Most options can be changed in the Toolbox. The format is
`schema_version=1`. If no file exists, OnionHEN writes a commented
default from [`config.ini.example`](config.ini.example).

The Custom PKG Installer stores comma-separated folders under `[pkg]` as
`pkg.search_paths` (scanned folders) and `pkg.quick_paths` (one-click preset
folders). Installation progress is shown by the PS5 system installer.
Firmware-specific package support still needs console validation.

| Key | Default | Values |
| --- | --- | --- |
| `meta.schema_version` | `1` | `1` |
| `toolbox.language` | `system` | `system`, `zh-Hans`, `zh-Hant`, `en`, `ja`, `ko`, `fr`, `de`, `it`, `es`, `pt-BR`, `pt-PT`, `pl`, `ru`, `ar`, `th`, `nl`, `fi`, `sv`, `da`, `no`, `tr`, `cs`, `hu`, `el`, `ro`, `vi`, `id`, `uk` |
| `pkg.search_paths` | `/data/OnionHEN/pkgs` | Comma-separated absolute `/data` or `/mnt` paths (up to 8) |
| `pkg.quick_paths` | `/data/OnionHEN/pkgs,/data/pkg,/data,/data/downloads` | Comma-separated preset shortcut paths (up to 8; empty disables shortcuts) |
| `startup.open_after_load` | `none` | `none`, `home_menu` |
| `home_screen.show_title_ids` | `false` | `true`, `false` |
| `game_menu.show_onionhen_options` | `true` | `true`, `false` |
| `display.force_120hz` | `false` | `true`, `false` |
| `rest_mode.resume_reinject_delay_seconds` | `10` | `0` through `255` seconds |
| `cheats.mirror` | `auto` | `auto`, `github`, `cnb` |
| `app_jailbreak.debug_notifications` | `false` | `true`, `false` |
| `cooling.fan_control` | `automatic` | `automatic`, `temperature_threshold` |
| `cooling.temperature_threshold_celsius` | `77` | `0` through `100` |
| `overlay.enabled` | `true` | `true`, `false` |
| `overlay.background` | `true` | `true`, `false` |
| `overlay.edge` | `top` | `top`, `bottom` |
| `overlay.align` | `center` | `left`, `center`, `right` |
| `overlay.font_size` | `medium` | `small`, `medium`, `large` |
| `overlay.order` | `fps,cpu,gpu,memory,ip,fan` | comma-separated `fps`, `cpu`, `gpu`, `memory`, `ip`, `fan` |
| `overlay.show_cpu` / `overlay.show_gpu` / `overlay.show_memory` / `overlay.show_fps` | `true` | `true`, `false` |
| `overlay.cpu_usage_mode` | `average` | `average`, `per_core` |
| `overlay.show_ip_address` | `false` | `true`, `false` |
| `shortcuts.cheats_menu` | `off` | `off`, `r3_l3`, `l2_triangle`, `long_options`, `long_share`, `share` |
| `shortcuts.toolbox` | `off` | `off`, `l2_r3`, `long_share`, `share` |

### Runtime data

| Path | Purpose |
| --- | --- |
| `/data/OnionHEN/payloads/` | User payload ELFs |
| `/data/OnionHEN/plugins/` | Descriptor-bearing OnionHEN plugin ELFs |
| `/data/OnionHEN/cheats/` | Cheat files |
| `/data/OnionHEN/cheats_tmp/` | Temporary HTTPS ZIP and extraction files, cleaned after sync |
| `/data/OnionHEN/OnionHEN.log` | Main runtime log |
| `/data/OnionHEN/OnionHEN_crash.log` | Preserved daemon signal and backtrace log |
| `/data/OnionHEN/OnionHEN_util_daemon.log` | Utility daemon log |

<br>

# Host tools

| Tool | Purpose |
| --- | --- |
| [`scripts/daemon_log.py`](scripts/daemon_log.py) | Stream daemon logs; use [`scripts/capture_klog.py`](scripts/capture_klog.py) to capture kernel logs |
| [`scripts/shutdown_onion.py`](scripts/shutdown_onion.py) | Shut down the OnionHEN userland stack without killing `kstuff` |
| [`scripts/sync_dependencies.sh`](scripts/sync_dependencies.sh) | Fetch or build external payload inputs |

<br>

# Repository layout

```text
.
├── assets/                    Project artwork
├── docs/                      Architecture and technical notes
├── scripts/                   Build, dependency, and host-side helpers
├── source/                    In-tree PS5 sources
│   ├── bootstrapper/          Startup and embedded payload chain
│   ├── daemon/                Critical daemon and Toolbox injection
│   ├── util/                  Utility daemon, IPC, and cheats
│   ├── shellui/               Toolbox and ShellUI hooks
│   ├── i18n/                  Shared Toolbox / notification locale catalogs
│   ├── unpacker/              Final OnionHEN payload wrapper
│   ├── libonion_*/            Shared in-tree libraries
│   ├── common/                Shared low-level implementations
│   └── platform/ps5/stubs/    PS5 system-library link stubs
├── third_party/               External source and prebuilt archives
├── tools/                     Repository-side generators
├── build/                     Generated build outputs (ignored)
└── .cache/dependencies/       Downloaded external inputs (ignored)
```

See [the architecture document](docs/arch.md) for the complete module and IPC map.

<br>

# Troubleshooting

1. Before loading OnionHEN, make sure the external `elfldr` is reachable on port **9021**.
2. Make sure the payload was built for this firmware with a complete PS5 Payload SDK.
3. If the Toolbox does not appear, wait for `util → daemon` to finish and check the logs. Load your own kstuff before OnionHEN.
4. When you report a problem, include firmware, exploit host, SDK version, build type, logs, and steps to reproduce.

<br>

# Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md).

<br>

# Support

<a href="https://ko-fi.com/0xp0co"><img src="https://img.shields.io/badge/Ko--fi-Support-FF6433?style=for-the-badge&logo=kofi&logoColor=white" alt="Support OnionHEN on Ko-fi"/></a>

For Chinese users, you can also scan the QR codes below to donate:

国内用户也可以扫描下方二维码进行捐赠：

| Alipay (CN) | WeChat (CN) |
| --- | --- |
| <img src="assets/donation_alipay_cn.JPG" width="200" alt="Alipay"/> | <img src="assets/donation_wechat_cn.JPG" width="200" alt="WeChat"/> |

If OnionHEN is useful to you, consider supporting further development. Thank you.

<br>

# Credits

OnionHEN exists because of the PS5 homebrew and reverse-engineering community.

### Contributors

<p align="center">
  <a href="https://github.com/aydencharles/onionHEN/graphs/contributors">
    <img src="https://contrib.rocks/image?repo=aydencharles/onionHEN" alt="OnionHEN contributors"/>
  </a>
</p>

- [bobrass](https://github.com/bobrass)
- [Eskiell](https://github.com/Eskiell)
- [kvnhrt](https://github.com/kvnhrt)
- [Firat17aze](https://github.com/Firat17aze)
- [Modmycon](https://github.com/Modmycon)

### Based on

- [etaHEN](https://github.com/LightningMods/etaHEN) — LightningMods and contributors; source base of this tree
- [GoldHEN](https://github.com/GoldHEN/GoldHEN) — SiSTR0 and contributors; the PS4 all-in-one HEN this project takes after

### Referenced

- [kstuff-lite](https://github.com/EchoStretch/kstuff-lite) — EchoStretch, sleirsgoevy, and contributors; Rest Mode Toolbox recovery follows its SceSysCore `NOTE_EXEC` watch for `NPXS40087` and wait for `libSceNpTrophy.sprx` / `libSceNpTrophy2.sprx`
- [ps5-payload-manager](https://github.com/itsplk/ps5-payload-manager) — itsplk; listen-socket rebind after Rest Mode (Unix IPC and TCP accept-fail self-heal) follows this project
- [HEN-Cheats-Collection](https://github.com/TeeKay87/HEN-Cheats-Collection) — TeeKay87; the community cheat collection downloaded by the built-in cheat sync
- [PHU Games Tools](https://github.com/ArkSama) — ArkSama; the in-game FPS counter follows PHU Games Tools skip-hook sampling (`/dev/dce` scanout and DMAP reads of `libSceAgcDriver`)
- [PS-Game-Patch](https://github.com/illusionyy/PS-Game-Patch) — **illusionyy** and contributors; XML game patch format and community patch conventions
- [ps-patch-system](https://github.com/illusionyy/ps-patch-system) — **illusionyy**; Forced 120Hz output (`SceShellCore` `kHFR`/`kVRR` attribute unlock, `libSceVideoOut` `120Hz` configuration, and `libSceVideodec2` Nathan Drake Collection cutscene flip-rate fix) is not original work by OnionHEN and is directly based on illusionyy's design and signatures

### Used or embedded

- [PS5 Payload SDK](https://github.com/ps5-payload-dev/sdk) — Prospero toolchain and headers
- [elfldr](https://github.com/ps5-payload-dev/elfldr) — first-hop loader on port 9021; not shipped in the payload
- [kstuff-lite](https://github.com/EchoStretch/kstuff-lite) — EchoStretch, sleirsgoevy, and contributors; not bundled, load your own build
- [onionHEN-ftpsrv-plugin](https://github.com/OnionBuddies/onionHEN-ftpsrv-plugin) — optional external FTP server plugin based on drakmor/ftpsrv
- [onionHEN-shadowmountplus-plugin](https://github.com/OnionBuddies/onionHEN-shadowmountplus-plugin) — optional external ShadowMount+ scanner/mounter plugin based on Drakmor's project
- [libhijacker](https://github.com/astrelsky/libhijacker) — astrelsky; process hijack and kernel R/W
- [NineS](https://github.com/buzzer-re/NineS) — buzzer-re; ShellUI injection
- [cJSON](https://github.com/DaveGamble/cJSON) — JSON parsing
- [7-Zip LZMA SDK](https://www.7-zip.org/sdk.html) — unpacker decompression
- [miniz](https://github.com/richgel999/miniz) — cheat-file decompression

### Testers

即食面, 雨之声, 大饼电玩, 安定区, 随风, 麒麟, 尼克库尔曼, 云, 啊烦, 小小蔡, B站谢锡榆, 荆枫, 苏打先森, 噢, 天天向上

Thanks as well to everyone else who tested, researched, or sent usable feedback.

<br>

# License

This project is licensed under the [GNU General Public License v3.0](LICENSE).
Third-party components retain their respective licenses and notices.

> OnionHEN is an unofficial homebrew project and is not affiliated with Sony Interactive Entertainment.
> Use it only on hardware you own and at your own risk. No warranty is provided.
