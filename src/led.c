/* RGB LED pattern player — see include/led.h for the byte format. */
#include <led.h>
#include <board_config.h>
#include <gpio.h>
#include <app_easy_timer.h>
#include <ll.h>             /* GLOBAL_INT_DISABLE / GLOBAL_INT_RESTORE */
#include <string.h>

#define UNIT_TU  MS_TO_TIMERUNITS(LED_UNIT_MS)   /* timer units per duration unit */

static const GPIO_PIN led_pin[LED_CHANNELS] = { LED_A_PIN, LED_B_PIN, LED_C_PIN };

static uint8_t pattern[LED_PATTERN_MAX];
static uint8_t pattern_len;
static uint8_t step;
static timer_hnd led_timer = EASY_TIMER_INVALID_TIMER;

/* What led_set last drove: the one piece of LED state that has to outlive a sleep (the
 * build retains all RAM). Also gates the pad writes in led_off and led_reapply, sparing
 * three writes on paths that run often and would change nothing. */
static uint8_t led_mask;

/* Drive the three channels from a 3-bit mask (bit0 = channel A). "Off" is INPUT, not
 * OUTPUT-low, exactly as the ring does it: a high-Z pad neither leaks through the LED
 * nor fights it.
 *
 * A pad's HIGH level is VBAT_HIGH, so brightness is a rail question. Green and blue
 * have Vf around 3 V and barely conduct below it; periph_init brings the DC-DC up in
 * boost at 3.0 V, and on the kit VBAT_HIGH is USB's 3.3 V. On a buck-wired board, where
 * VBAT_HIGH is the raw battery, red might light and green and blue not — a rail
 * symptom, not miswiring. */
static void led_set(uint8_t mask)
{
    led_mask = mask;
    for (uint8_t i = 0; i < LED_CHANNELS; i++) {
        bool on = (mask >> i) & 1;
        GPIO_ConfigurePin(LED_PORT, led_pin[i], on ? OUTPUT : INPUT, PID_GPIO, on);
    }
}

/* Re-drive the lit channels after an extended-sleep wake. The peripheral domain loses
 * its GPIO configuration in extended sleep, and the chip sleeps between advertising
 * events — every few tens of milliseconds — so without this a 300 ms blink shows as a
 * flicker. Same reason the button pull-up lives in set_pad_functions(). */
void led_reapply(void)
{
    /* Guarded like every other led_set caller: a click landing mid-loop would run
     * led_play -> led_set(new mask), and the resumed loop here would then write the OLD
     * mask over the remaining channels. */
    GLOBAL_INT_DISABLE();
    if (led_mask != 0) {
        led_set(led_mask);
    }
    GLOBAL_INT_RESTORE();
}

static void led_stop(void)
{
    if (led_timer != EASY_TIMER_INVALID_TIMER) {
        app_easy_timer_cancel(led_timer);
        led_timer = EASY_TIMER_INVALID_TIMER;
    }
    pattern_len = 0;
    step = 0;
}

/*
 * Play the current step and schedule the next; its own timer callback. Runs in TASK
 * context, which the wkupct ISR can preempt at any line.
 *
 * THIS guard, not the one in led_play, is what closes the race the two share:
 * interrupts preempt task code, never the other way round. Unguarded, a click landing
 * between the handle clear below and the reassignment at the bottom lets the resumed
 * led_run overwrite the timer that click's led_play just scheduled — an orphaned handle
 * led_off can never cancel, firing later against the wrong pattern.
 *
 * One hair-width window remains that no code here can close: a click between kernel
 * dispatch and our first line replaces the pattern, and this stale run then orphans
 * the new timer and truncates the new blink. Bounded and cosmetic — every exit ends
 * dark or scheduled — as long as on_wakeup keeps its cancel-before-allocate order (see
 * handle_click). Closing it needs per-callback identity, which app_easy_timer lacks.
 */
static void led_run(void)
{
    GLOBAL_INT_DISABLE();
    led_timer = EASY_TIMER_INVALID_TIMER;   /* no-op when called from led_play */
    uint8_t s = (step < pattern_len) ? pattern[step++] : 0;
    uint8_t units = s & LED_STEP_DUR_MASK;

    if (units == 0) {
        /* Duration 0 ends the pattern — the same test the ring's step advance makes. */
        led_set(0);
    } else {
        led_set(s >> LED_STEP_CH_SHIFT);
        led_timer = app_easy_timer(units * UNIT_TU, led_run);
        if (led_timer == EASY_TIMER_INVALID_TIMER) {
            /* Out of timer slots. Nothing will advance this step, so go dark rather
             * than hold a channel lit for the rest of the burst. */
            led_set(0);
        }
    }
    /* Single exit on purpose: DISABLE/RESTORE are a brace pair — an early return
     * between them would leave interrupts off for good. */
    GLOBAL_INT_RESTORE();
}

/* led_play runs in INTERRUPT context today (on_wakeup), while led_run and led_off run
 * in task context. The guard that actually closes their shared race lives in led_run;
 * this one costs two instructions and makes led_play safe from ANY context, so a future
 * task-context caller does not silently reopen the race. Nesting over led_run's own
 * guard is fine: each pair keeps its own PRIMASK copy. */
void led_play(const uint8_t *steps, uint8_t len)
{
    if (steps == NULL || len == 0 || len > LED_PATTERN_MAX) {
        return;
    }
    GLOBAL_INT_DISABLE();
    led_stop();
    memcpy(pattern, steps, len);
    pattern_len = len;
    step = 0;
    led_run();
    GLOBAL_INT_RESTORE();
}

void led_hold(uint8_t channels)
{
    GLOBAL_INT_DISABLE();
    led_stop();                         /* no pattern owns the LED any more */
    led_set(channels & LED_CH_MASK);    /* and nothing is scheduled to end this */
    GLOBAL_INT_RESTORE();
}

void led_off(void)
{
    GLOBAL_INT_DISABLE();
    led_stop();
    if (led_mask != 0) {
        led_set(0);
    }
    GLOBAL_INT_RESTORE();
}

void led_cancel(void)
{
    GLOBAL_INT_DISABLE();
    led_stop();
    GLOBAL_INT_RESTORE();
}
