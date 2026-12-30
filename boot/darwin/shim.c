// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "Handoff.h"
#ifdef MI_BOARD_ID
#include "ErhaiMemoryFdt.h"
#endif

extern void enter_fd(struct handoff *) __attribute__((noreturn));
__attribute__((visibility("hidden"))) extern const diag_u8 payload[];
__attribute__((visibility("hidden"))) extern const diag_u8 _start[];
static struct handoff handoff = {
    .console = {.base = CONSOLE_BASE, .size = CONSOLE_SIZE},
    .magic = HANDOFF_MAGIC,
    .size = sizeof(struct handoff),
};

void diagnostic(diag_u64 armed_at, const void *fdt)
{
    handoff.console.armed_at = armed_at;
    handoff.fdt = fdt;
    // The arm64 Image size covers the shim, FD and any embedded payload.
    const diag_u64 image_bytes = *(const diag_u64 *)(_start + 16);
    const diag_u64 preamble = (diag_u64)(payload + FD_BYTES) - (diag_u64)_start;
    handoff.bundle = image_bytes > preamble ? payload + FD_BYTES : 0;
#ifdef MI_BOARD_ID
    if (!em_check_console(fdt, EM_MAX_FDT_SIZE, MI_BOARD_ID, CONSOLE_BASE, CONSOLE_SIZE)) return;
#endif
#ifdef PANEL_GPIO_CFG
    handoff.panel_gpio = (const volatile diag_u32 *)PANEL_GPIO_CFG;
#endif
    checkpoint(&handoff.console, "UEFI SHIM armed\n");
    panel_reset_checkpoint(&handoff);
    checkpoint(&handoff.console, "FD enter\n");
    enter_fd(&handoff);
}
