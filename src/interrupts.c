/*
 * Lockup net: anything that stops the CFW from running normally lands in the failsafe
 * bootloader instead of hanging forever.
 *
 * The boot only validates the image header and jumps — no watchdog fallback, no
 * boot-attempt counter. A CRC-valid image that hangs, or faults before ble_init, would
 * otherwise leave SWD as the only way back. Routing the watchdog's NMI into
 * enter_failsafe() clears the validflag, and the next boot lands in the failsafe, where
 * the phone reflashes over BLE.
 *
 * Two paths arrive here: a hang (the main loop stops reloading the watchdog, CFG_WDOG),
 * and a fault (HardFault_HandlerC's production path calls wdg_reload(1) to force the
 * NMI — which needs CFG_DEVELOPMENT_DEBUG OFF, or the SDK freezes the watchdog and spins
 * waiting for a debugger). Not covered: a stall with interrupts disabled and the
 * watchdog already frozen, and anything that dies before the watchdog is running.
 *
 * AND IT IS ON A CLOCK. The watchdog raises this NMI at zero and resets the chip sixteen
 * ticks later, about 163 ms. Nothing here may reload it. enter_failsafe() does a 3-byte
 * read and a 1-byte program, a few ms. A flash ERASE (50-300 ms) would be cut in half by
 * the reset and leave the sector partly erased; nothing on this path erases, and nothing
 * may.
 *
 * NMI_Handler is .weak in startup_DA14531.S, so this definition replaces the SDK's.
 */
#include <stdbool.h>

#include <arch.h>
#include <user_app.h>

void NMI_Handler(void)
{
    /*
     * Re-entrancy guard: if clearing the validflag is itself what faulted, do not
     * recurse — reset and let the boot decide. A reset loop is survivable; a stack
     * overflow is not.
     *
     * ponytail: plain static, so a fault before .bss init sees garbage and we may skip
     *           straight to the reset. Acceptable — that is the safe direction.
     */
    static volatile bool recovering;

    if (!recovering)
    {
        recovering = true;
        enter_failsafe();   /* resets on success; returns only if nothing valid was found */
    }

    platform_reset(0);
}
