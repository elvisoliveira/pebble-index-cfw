/* da1458x_config_basic.h — basic compile configuration (from the Dialog SDK template). */

#ifndef _DA1458X_CONFIG_BASIC_H_
#define _DA1458X_CONFIG_BASIC_H_

/* The CUSTS1 custom server is not optional: it carries the Control Point, which is both
 * the button-independent way back to the failsafe and the clip transfer's channel.
 * Enabled unconditionally in user_profiles_config.h and user_modules_config.h. */

#include "da1458x_stack_config.h"
#include "user_profiles_config.h"

/* Integrated processor mode: the host app runs on-chip as the TASK_APP kernel task. */
#define CFG_APP

/* BLE security (pairing/bonding) OFF: the click model needs none. */
/* #define CFG_APP_SECURITY */

/* Watchdog on. */
#define CFG_WDOG

/* Max concurrent connections (sizes the heap; 1 is the peripheral-role optimum). */
#define CFG_MAX_CONNECTIONS     (1)

/* Development/debug mode: OFF for the ring. With it on the SDK breaks into a breakpoint
 * in the HardFault and NMI handlers and freezes the watchdog — on a ring with no
 * debugger attached that is a permanent hang with a CRC-valid image, so the failsafe
 * never engages. With it off, HardFault_HandlerC forces the NMI and src/interrupts.c
 * drops the ring into the failsafe. Re-enable it for devkit bring-up with a debugger
 * attached; never ship it to the ring. */
#undef CFG_DEVELOPMENT_DEBUG

/* No UART console. */
#undef CFG_PRINTF
#undef CFG_UART1_SDK

/* No SDK-managed external storage (recovery drives the SPI flash directly, user_app.c). */
#undef CFG_SPI_FLASH_ENABLE
#undef CFG_I2C_EEPROM_ENABLE

/* No DMA support on any interface. */
#undef CFG_UART_DMA_SUPPORT
#undef CFG_SPI_DMA_SUPPORT
#undef CFG_I2C_DMA_SUPPORT
#undef CFG_ADC_DMA_SUPPORT

/* Not in fixed Bypass power mode. */
#undef CFG_POWER_MODE_BYPASS

#endif // _DA1458X_CONFIG_BASIC_H_
