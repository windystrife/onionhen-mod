/* Copyright (C) 2026 OnionHEN Mod contributors — GPL-3.0-or-later.
 *
 * Link-time stub for libkernel.prx, so ld.lld records DT_NEEDED and the
 * imports without a proprietary SDK. Nothing here ever runs: at load time the
 * dynamic linker binds each name to the console's own libkernel.
 */

#define STUB(name) void name(void) {}

STUB(getpid)
STUB(sceKernelDebugOutText)
STUB(sceKernelUsleep)
STUB(sceKernelGetProcessTime)
STUB(sceKernelOpen)
STUB(sceKernelWrite)
STUB(sceKernelClose)
STUB(scePthreadCreate)
STUB(sceKernelVirtualQuery)
STUB(sceKernelMprotect)
