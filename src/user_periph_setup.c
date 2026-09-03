/* Peripherals setup and initialization (from the Dialog SDK template). */
#include <user_periph_setup.h>
#include <datasheet.h>
#include <system_library.h>
#include <rwip_config.h>
#include <syscntl.h>
#include <gpio.h>
#include <arch_wdg.h>
#include <board_config.h>   /* BTN_PORT/BTN_PIN — ring vs kit (TARGET_KIT) */
#include <led.h>

/* Everything here MUST live here and not in app_on_init: periph_init re-runs on every
 * wake from extended sleep, which loses the GPIO configuration, while app_on_init runs
 * once. */
static void set_pad_functions(void)
{
    /* Active-low button pull-up. Without it the line does not return to HIGH on
     * release, the rising edge vanishes, and the wkupct re-arm dies after one click. */
    GPIO_ConfigurePin(BTN_PORT, BTN_PIN, INPUT_PULLUP, PID_GPIO, false);

    /* A lit LED channel has to be re-driven or it goes dark at the first sleep inside a
     * pattern. No-op while the LED is dark. */
    led_reapply();

    /* Re-armed on every wake (except while the button is down) — see por_arm(). */
    por_arm();
}

void por_arm(void)
{
    /* Never while the button is down. A buffer-full hold ends its capture with the
     * finger still on the button, the burst starts, and the chip wakes for every
     * advertising event — each wake running this. Arming with the pin low would let the
     * POR count the tail of a hold the firmware already SERVED and reset a plainly alive
     * ring ~5 s later.
     *
     * Skipping never disarms anything: the POR block is always-on, so an armed net stays
     * armed through the skip and a hold-disarmed one stays off until the first wake with
     * the button up. Wedged-deaf firmware runs no wakes at all, so whatever state the
     * POR was in persists — which is the whole point of the net. */
    if (GPIO_GetPinStatus(BTN_PORT, BTN_PIN) == 0) {
        return;
    }
    GPIO_EnablePorPin(BTN_PORT, BTN_PIN, GPIO_POR_PIN_POLARITY_LOW, POR_HOLD_TICKS);
}

void por_disarm(void)
{
    /* Zero in POR_PIN_SELECT is "no pin", the register's own reset value. */
    SetWord16(POR_PIN_REG, POR_PIN_REG_RESET);
}

void periph_init(void)
{
    /* Arm the watchdog up front (~2 s) so a hang anywhere in periph_init trips the NMI
     * handler (-> enter_failsafe -> BLE recovery) instead of a silent lockup: the SDK
     * only (re)starts the watchdog AFTER periph_init returns. Needs CFG_DEVELOPMENT_DEBUG
     * OFF (it is). Harmless if the ROM already armed it. */
    wdg_reload(WATCHDOG_DEFAULT_PERIOD);
    wdg_resume();

    /* P0_0 is SPI on both boards, not HW reset. */
    GPIO_Disable_HW_Reset();

    /* DC-DC: try buck, fall back to boost, never hard-fail. syscntl_dcdc_turn_on_in_buck
     * fails exactly when the board is wired for boost, and which mode this ring uses is
     * NOT established: the stock firmware reads ANA_STATUS_REG.BOOST_SELECTED and drives
     * DCDC_CTRL_REG down two different paths. A hang here — before ble_init, with a
     * CRC-valid image — would leave only SWD to get back.
     *
     * ponytail: nothing handled past the fallback. If neither mode engages the SoC
     *           still runs off its LDO — degraded, but advertising, and advertising
     *           is what recovery needs. */
    if (syscntl_dcdc_turn_on_in_buck(SYSCNTL_DCDC_LEVEL_1V1) != SYSCNTL_DCDC_ERR_NO_ERROR)
    {
        syscntl_dcdc_turn_on_in_boost(SYSCNTL_DCDC_LEVEL_3V0);
    }

    patch_func();
    set_pad_functions();
    GPIO_set_pad_latch_en(true);
}
