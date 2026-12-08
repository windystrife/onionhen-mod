# OnionHEN Mod

OnionHEN with the fields of the PHU overlay monitor added to its overlay:

- **RES**: video-out mode.
- **RENDER**: the game's internal 3D render resolution, before upscaling. It is read, read only, from the GPU context-register shadow that libSceAgcDriver keeps in the game's memory. No hook, nothing written to the game.
- **THREADS**, **RSS**, **PROC**: thread count and resident memory of the running title, and the process count.

Turn the fields on in the OnionHEN overlay settings (layout "Detail").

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
| 2026.12.02d | `921ffa9` | `b1066566eb7dd16a98a97a7b9556e8295cfbb20aabd47e2a728feda51df6b1f0` |
