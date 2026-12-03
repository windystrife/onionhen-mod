/* Copyright (C) 2026 OnionHEN Mod contributors — GPL-3.0-or-later.
 *
 * Link-time stub for libSceAgcDriver.sprx: the one entry point this plugin
 * needs, in both spellings.
 *
 * PS5 modules export encoded names (a NID plus library and module ids), so the
 * NID form is the one the console is expected to resolve. The plain name is
 * kept because OnionHEN's own PRX example binds libkernel by plain name on
 * hardware, which suggests the loader accepts both; main.c references both as
 * weak and uses whichever bound, so one of them being absent costs a log line
 * instead of the module.
 *
 * NID of "sceAgcDriverSubmitDcb" = UglJIZjGssM, from the PS4/PS5 symbol hash
 * (SHA-1 of the name plus the fixed 16-byte suffix, first 8 bytes reversed,
 * base64 with "+-" as the last two digits). That implementation reproduces all
 * eleven published AGC NIDs in
 * ps5-fsr4-lite/ext/PS5_Vulkan/docs/AGC_ENTRY_POINTS.md exactly, which is what
 * makes this one trustworthy without a console.
 */

void sceAgcDriverSubmitDcb(void) {}

void onion_stub_submit_dcb_nid(void) __asm__("UglJIZjGssM#A#A");
void onion_stub_submit_dcb_nid(void) {}
