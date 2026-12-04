# onion_drawstat.prx — draw calls per frame

The DRAWS overlay field. Everything else in that overlay is read from outside
the title; this one cannot be, so the counting happens inside it.

## Why a plugin

libSceAgcDriver builds the `INDIRECT_BUFFER` packet on the stack and hands it
to the kernel by ioctl, so the address of the graphics command buffer never
reaches memory the daemon could translate through DMAP
(`source/daemon/source/daemon_render_res.cpp`). Counting every draw means being
in the process at the moment of submission.

## What it hooks, and what it does not

One entry point of **libSceAgcDriver**, nothing of the title's:

```c
int32_t sceAgcDriverSubmitDcb(void *description);
struct { const uint32_t *words; uint32_t word_count;
         uint8_t flag; uint8_t pad[3]; };   /* 16 bytes */
```

The signature and the description are the ones the open-source PS5 Vulkan
driver uses on hardware (`ps5-fsr4-lite/ext/PS5_Vulkan`,
`driver/ps5vk_queue.c`). No game binary is involved, and none was examined: the
plugin works the same in any title that uses AGC.

The call is redirected **by pointer, not by patching code**. The entry point's
address comes from this module's own imports; the address space is then scanned
for 8-byte words equal to it — the GOT slots its callers jump through — and
those are replaced with the wrapper's address. Nothing is disassembled, no
prologue is rewritten, and `module_stop` writes the original value back. A slot
on a read-only page is made writable first; nothing else changes.

The wrapper walks the submitted buffer **read-only** with
`source/include/onion/pm4_count.h`, adds up the draw packets and calls the real
entry point. It never writes the command stream, never adds a PM4 packet and
never touches the GPU — so a hang in the title cannot come from a changed
command buffer, because none is changed. It also never divides: draws per frame
is the daemon's arithmetic, over the flips it already counts for FPS
(`source/libonion_fps/include/onion/draw_rate.hpp`).

## The counters

`source/include/onion/drawstat.h`, shared verbatim with the daemon. All
monotonic since the plugin started; the daemon only ever subtracts two reads.
The plugin writes its block's address to
`/data/OnionHEN/sprx/onion_drawstat.addr` as `<pid> 0x<address>`, so the daemon
does not have to guess the module's name inside the title.

## Which symbol it binds

PS5 modules export encoded names. The plugin declares both the plain name and
the encoded one, both weak, and uses whichever bound — the log says which. The
NID of `sceAgcDriverSubmitDcb` is `UglJIZjGssM`, from the PS4/PS5 symbol hash;
that implementation reproduces all eleven published AGC NIDs in
`ps5-fsr4-lite/ext/PS5_Vulkan/docs/AGC_ENTRY_POINTS.md` exactly, which is what
makes this one trustworthy without a console.

## Build

```sh
make -C plugins/drawstat            # -> build/onion_drawstat.prx
```

Then configure the main build: `source/daemon/CMakeLists.txt` embeds the PRX if
it is there, and the daemon writes it out and loads it into the title when the
DRAWS field is switched on. One ELF to load, nothing to bind by hand. Without
the PRX the build still works and the field logs that it is not embedded.

## Loading is rationed

Loading a module into a running title goes through ptrace and a remote thread
in that title, and a failed load is not free. The first hardware run (12-04,
GTA VI) had three loads 15 s apart, the first 0.8 s after the title started;
all three were refused with `0x8002000d` and the title exited two seconds after
the third. The plugin's own code never ran -- the loader machinery alone did
that. So the daemon now:

- waits until the title has been up **90 s** (process start time from kinfo;
  upstream's `examples/sprx_hello` also says to load once the game has
  finished starting);
- asks for **one** load per title process, whatever the outcome;
- after a failed load, asks for **none** -- in that title or the next -- until
  the field is switched off and on, which is the user asking for one more try;
- writes the PRX only when the bytes on disk differ from the embedded ones
  (12-04: the file found there was the unwrapped OELF of this module, 67154
  bytes instead of the 19 KB FSELF, written by something unknown);
- logs which way the sprx manager will go: it passes the `/data` path straight
  through when the file is visible inside the title's sandbox and stages a copy
  otherwise, and a `0x8002000d` means something different in each case.

`clang`, `ld.lld` and `python3` are enough — no proprietary SDK — and the
linker script, CRT and packer are shared with `examples/sprx_hello`.

## Reading the log

`/data/OnionHEN/sprx/onion_drawstat.log` (and klog), one line a minute:

```
drawstat: pid=… submit=0x… (nid) state=0x… sites=… regions=… scanned_mib=… scan_ms=… block=0x…
drawstat: submits=… draws=… multi=… disp=… mdwords=… reject=… unread=… trunc=… maxwords=… ranges=… mtsc=…
```

- `sites=0` — no call site was found, so nothing is being counted. The address
  in `submit=` is the one that was searched for.
- `reject` — command buffers that did not parse as PM4 at all. A non-zero count
  with `draws=0` means the description's shape is wrong on this firmware.
- `multi` — draw packets whose real draw count lives in GPU memory. The overlay
  prefixes the figure with `~` once they are more than a twentieth of it,
  because the number is then a floor.
- `mtsc` — millions of TSC ticks spent in the counter, the cost of having it on.

The daemon's own side logs under `draw-stat:` in `/data/OnionHEN/OnionHEN.log`:

```
draw-stat: PPSA38500 up 12s (process start); loading the plugin once it has been up 90s
draw-stat: sandbox /mnt/sandbox/PPSA38500_001: the module is visible inside it, ...
draw-stat: load into pid=… title=… after 90s: ok=…
draw-stat: plugin up in pid=… block=0x… submit=0x… (nid|name) sites=… state=0x…
```

The plugin publishes its block as soon as its worker starts, before it binds
anything, so "loaded but did not bind" (`state` without the RESOLVED bit) and
"never started" (no block at all) can be told apart.
