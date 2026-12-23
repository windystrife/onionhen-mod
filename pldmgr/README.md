# OnionHEN Mod

OnionHEN (upstream v1.0.0-beta3) with a field-driven overlay:

- **Layouts**: Compact, Detailed, FPS only; every field can be switched on or off.
- **PERF**: FPS, frame time, 1% / 0.1% low, percentiles, stutter, V-sync rate, **RES** (video-out
  mode) and **RENDER** (the game's internal 3D resolution before upscaling, read read-only from the
  GPU context-register shadow; no hook, nothing written to the game).
- **CPU / GPU / MEM / PWR / NET / SYS**: temperatures, CPU use per core, the title's busiest
  threads (CPU ms per frame), VRAM, RAM, RSS, threads, processes, APU power, fan, uptime and more.
- **GTA VI only**: FG, UPSCALE, FRAME TOTAL / REAL / GEN, OUTPUT (HDR / SDR), DRAWS, PRIMS,
  GPU TIME and GPU CLOCK, read from the status file of the FSR4 / frame-generation payload that
  runs in GTA VI. Other titles hide these fields.
- **Remote shots**: create `/data/onion-overlay-shot` and the overlay writes the panel it shows
  to `/data/onion-overlay-panel.json`.

Turn the fields on in *Toolbox → Monitoring & Display → Overlay fields*. The full field table is
in the [main README](https://github.com/windystrife/onionhen-mod#overlay-fields).

## PS5 Payload Manager source

Add this URL in Payload Manager under Settings → Manage Sources → Add Source:

```
https://raw.githubusercontent.com/windystrife/onionhen-mod/main/pldmgr/payloads.json
```

Then install **OnionHEN Mod** from the list. New builds show up as updates.

The catalog moved from the `pldmgr` branch to this folder on 2026-12-08. If you added the old
`.../onionhen-mod/pldmgr/payloads.json` URL, remove it and add the one above.

## Source

This `pldmgr` folder holds only the catalog and the built payload. The full source is the rest of this
repository ([`main`](https://github.com/windystrife/onionhen-mod/tree/main)): upstream
[aydencharles/onionHEN](https://github.com/aydencharles/onionHEN) plus the mod commits. GPL-3.0-or-later, as upstream.

| Build | Commit | SHA-256 |
| :--- | :--- | :--- |
| 2026.12.23 | `63d840b` | `242b77492d0fbf193cd005f68ae879974906ca46455508ecbacdc8a754f235fd` |
| 2026.12.07g | `aee9428` | `91614f5317d8d9b5aabf59ce933a7c1ab1426f91b77b19b0839f3e9e9d4cdd62` |
| 2026.12.02d | `921ffa9` | `b1066566eb7dd16a98a97a7b9556e8295cfbb20aabd47e2a728feda51df6b1f0` |

This folder keeps only the newest ELF (older ones stay in the git history). From 2026.12.07g on,
each build is also attached to a [release](https://github.com/windystrife/onionhen-mod/releases)
with its `.sha256`.
