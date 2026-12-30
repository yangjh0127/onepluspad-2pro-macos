// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "Checkpoint.h"
#include "../darwin/ErhaiMemoryFdt.h"

// Return to entry.S for a warm reset. No FD, display access, storage or watchdog programming.
void diagnostic(diag_u64 armed_at, const void *fdt)
{
    struct mailbox box = {.base = CONSOLE_BASE, .size = CONSOLE_SIZE, .armed_at = armed_at};
    if (em_check_console(fdt, EM_MAX_FDT_SIZE, MI_BOARD_ID, box.base, box.size)) {
        checkpoint(&box, "MIRO: ABL FDT and ramoops console verified (pre-XNU)\n");
    }
}
