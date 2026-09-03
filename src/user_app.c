/*
 * Pebble Index CFW — the gestures, the beacon and the recovery nets. The LED player,
 * the microphone, the codec and the clip transfer live in their own files.
 *
 * Beacon: each click bumps a counter in the advertisement (company id 0xFFFF), and the
 * phone accumulates the DIFFERENCE between successive readings. A burst that never
 * reaches the air is therefore not a lost click: the next one carries the higher value
 * and the phone adds the whole jump. The counter is a uint8_t in RAM, so a reboot
 * restarts it at zero and the phone reads that as a bogus jump; accepted, since nothing
 * detects reboots on either side.
 *
 * Model: BURST-FROM-SLEEP — silent when idle (extended sleep, radio off, the wkupct is
 * the only wake source); each click fires a short, fast advertising burst carrying the
 * new counter, then the device idles again.
 *
 * Gestures: a click bumps the counter; a hold records audio for as long as it lasts, up
 * to the 6.1 s the RAM buffer holds (mic.c), and the phone pulls the clip over GATT
 * (clip_tx.c).
 *
 * Recovery nets: 5 fast clicks -> failsafe bootloader; a hold that healthy firmware
 * never acknowledges -> hardware POR reset at ~5 s (por_arm; hold_detected disarms it);
 * GATT Control Point write 0x00 -> failsafe (button-independent, cfw_ctrl.c).
 */
#include <rwip_config.h>
#include <board_config.h>   /* BTN_PIN/PORT + FLASH_* pins — ring vs kit (TARGET_KIT) */
#include <user_app.h>
#include <led.h>
#include <mic.h>
#include <clip_tx.h>
#include <user_periph_setup.h>   /* por_arm / por_disarm */
#include <app_easy_gap.h>
#include <app.h>            /* app_env[].connection_active */
#include <app_easy_timer.h>
#include <app_default_handlers.h>   /* default_advertise_operation, default_app_on_init */
#include <gapm_task.h>              /* struct gapm_start_advertise_cmd */
#include <gapc_task.h>              /* struct gapc_disconnect_ind */
#include <wkupct_quadec.h>
#include <gpio.h>
#include <ll.h>             /* GLOBAL_INT_DISABLE / GLOBAL_INT_RESTORE */
#include <spi.h>
#include <spi_flash.h>
#include <arch.h>
#include <arch_wdg.h>       /* wdg_reload around the boot-log erase */
#include <string.h>

/*
 * Button: active-low on BTN_PIN (board_config.h), wkupct with 20 ms debounce. The
 * wkupct is one-shot, so it is re-armed after every edge for the edge OPPOSITE the
 * pin's CURRENT level, read live. A remembered "waiting for release" flag desyncs from
 * the pin when a fast release lands before the re-arm, and clicks then stop registering
 * until reboot. armed_for_release records which edge was armed, for the count logic.
 */
static bool armed_for_release;

static void button_rearm(void)
{
    bool pressed = GPIO_GetPinStatus(BTN_PORT, BTN_PIN) == 0; /* active-low */
    wkupct_enable_irq(WKUPCT_PIN_SELECT(BTN_PORT, BTN_PIN),
                      WKUPCT_PIN_POLARITY(BTN_PORT, BTN_PIN,
                          pressed ? WKUPCT_PIN_POLARITY_HIGH : WKUPCT_PIN_POLARITY_LOW),
                      1, 20);
    armed_for_release = pressed;
}

/*
 * Advertisement = manufacturer-specific data + the device name, rebuilt in full every
 * time: app_easy_gap_update_adv_data REPLACES the payload wholesale, and the SDK only
 * inserts the name when advertising STARTS, so pushing the counter alone drops the name.
 */
#define ADV_MFR_LEN  9   /* len + type + company(2) + counter + reserved(2) + clip samples(2) */
#define ADV_NAME_LEN (2 + USER_DEVICE_NAME_LEN)

/* Minus 3: the stack reserves the Flags AD for itself, so the host buffer this payload
 * lands in is ADV_DATA_LEN - 3 bytes. */
_Static_assert(ADV_MFR_LEN + ADV_NAME_LEN <= ADV_DATA_LEN - 3,
               "advertisement too long for the host buffer (ADV_DATA_LEN minus Flags)");

static uint8_t build_adv(uint8_t *adv, uint8_t counter)
{
    /* Samples in the clip the ring is HOLDING, read live so a delivered clip stops being
     * advertised: the phone treats non-zero as "audio you have not taken yet". */
    uint16_t clip_samples;
    (void)mic_clip(&clip_samples);

    adv[0] = ADV_MFR_LEN - 1;   /* length of this AD structure */
    adv[1] = 0xFF;              /* manufacturer specific data */
    adv[2] = 0xFF;              /* company id 0xFFFF (dev/unassigned), LSB */
    adv[3] = 0xFF;              /*                                    MSB */
    adv[4] = counter;           /* the click counter the phone watches */
    adv[5] = 0;                 /* reserved, LSB — kept so the clip count keeps its offset */
    adv[6] = 0;                 /*           MSB */
    adv[7] = (uint8_t)clip_samples;        /* samples in the last clip, LSB */
    adv[8] = (uint8_t)(clip_samples >> 8); /*                           MSB */
    adv[9] = USER_DEVICE_NAME_LEN + 1;
    adv[10] = GAP_AD_TYPE_COMPLETE_NAME;
    memcpy(&adv[11], USER_DEVICE_NAME, USER_DEVICE_NAME_LEN);
    return ADV_MFR_LEN + ADV_NAME_LEN;
}

/*
 * Write the payload into the command the SDK sends the next time it starts advertising.
 * app.c keeps that one message until a start consumes it, so staging is durable:
 * whoever starts next carries this — a click, the boot, or default_app_on_disconnect.
 */
static void stage_adv(uint8_t counter)
{
    struct gapm_start_advertise_cmd *cmd = app_easy_gap_undirected_advertise_get_active();
    cmd->info.host.adv_data_len = build_adv(cmd->info.host.adv_data, counter);
}

/* BURST_TU: advertise this long after a click, then stop (timer units, 10 ms each).
 * ADV_BURST_MS is shared with the SDK's boot burst (user_config.h). */
#define BURST_TU  MS_TO_TIMERUNITS(ADV_BURST_MS)

/*
 * "A burst is on the air right now." advertise_click reads it to choose between
 * refreshing the adv data and starting a burst; refreshing an advertiser that is not
 * running drops that count silently.
 *
 * Set at the two places bursts start; cleared in ONE place,
 * user_on_adv_undirect_complete, once the controller has actually stopped — the far
 * edge, the same for our bursts and the SDK's own (boot, post-disconnect). The
 * user_advertise_operation funnel sees every SDK start regardless of its path.
 *
 * Two windows are accepted, both self-healing: a stop in flight (timeout fired, cancel
 * not yet complete, up to one adv interval) reads true and a click there rides out with
 * the next one; at boot, during the GATT database build, the SDK's start is pending
 * with the flag false, and the loser of that collision heals at the burst's far edge.
 *
 * ponytail: the BURST_TU stop timer is allocated inside the SDK helper, out of sight —
 *           on an exhausted pool the burst never stops and the radio stays on until a
 *           connection, the failsafe gesture or a reboot. Own the burst timer (plain
 *           advertise_start + a checked app_easy_timer, like led_run's) if that ever
 *           stops being acceptable.
 */
static bool advertising;

/* A hold that lands on a running burst waits for the burst to END before recording (see
 * hold_detected): the radio is cancelled, and the capture starts from the burst-end
 * handler, the one place that knows the air is quiet. */
static bool capture_pending;
static void capture(void);

/* The advertised counter — up here because the burst-end handler advertises it after a
 * capture it started. */
static uint8_t click_count;

/* Set while a hold is being served. Declared here because the burst-end handler reads
 * it, and that sits above the gesture code that owns it. volatile because the capture
 * loop polls it while the release ISR clears it, and under -flto nothing else forces
 * the reload: without it the read hoists out of the loop and every hold records the
 * full buffer. */
static volatile bool recording;

/*
 * "This press was served as a hold" — which outlives the capture, because the two stop
 * at different moments: the buffer fills after 6.1 s whether or not the finger has
 * moved. Splitting them lets `recording` go false the instant the capture ends, so the
 * ring can sleep again instead of holding ARCH_SLEEP_OFF until the button comes up. No
 * volatile: every access is a single read or store, and no loop polls it.
 */
static bool hold_served;

/* A dropped link mid-transfer would otherwise leave clip_tx believing it was still
 * sending — refusing every later recording and holding its channel lit. */
void user_on_disconnect(struct gapc_disconnect_ind const *param)
{
    clip_tx_abort();    /* ends the transfer AND forgets the peer's CCCD */
    default_app_on_disconnect(param);
}

/* .default_operation_adv — every SDK-initiated start funnels through here. */
void user_advertise_operation(void)
{
    advertising = true;
    default_advertise_operation();
}

static void advertise_click(uint8_t counter)
{
    /* While a link is up the ring is not advertising, and neither branch below is safe:
     * refreshing pushes data at a stopped advertiser, starting asks for a second
     * connectable advertiser with CFG_MAX_CONNECTIONS at 1. So the payload is only
     * staged; default_app_on_disconnect starts its burst from that same command, so the
     * counter is current the moment the ring is audible again. */
    bool connected = app_env[0].connection_active;

    /* Stage FIRST, on every path: the staged command is durable (see stage_adv) and is
     * what the next start — click, boot or post-disconnect — sends. Staging only on the
     * start path leaves an older counter in the command for the post-disconnect burst,
     * a uint8 regression the phone's delta accumulator reads as ~250 phantom clicks. */
    stage_adv(counter);
    if (connected) {
        return;
    }
    if (advertising) {
        /* Refresh the air from the freshly staged command: one build_adv, both current. */
        struct gapm_start_advertise_cmd *cmd = app_easy_gap_undirected_advertise_get_active();
        app_easy_gap_update_adv_data(cmd->info.host.adv_data, cmd->info.host.adv_data_len,
                                     NULL, 0);
        return;
    }
    advertising = true;
    app_easy_gap_undirected_advertise_with_timeout_start(BURST_TU, NULL);
}

/* Burst ended — by its timeout, or by the cancel a hold sent — so go idle, or record.
 * The SDK sets extended sleep here; the device sleeps until the next button press. */
void user_on_adv_undirect_complete(uint8_t status)
{
    (void)status;
    bool run_capture = false;

    /* The ONE place the flag clears (see its comment). Paired with led_off() under one
     * guard so a click cannot land between them, start a burst, light a blink, and
     * have that blink darkened by the led_off() below. */
    GLOBAL_INT_DISABLE();
    advertising = false;
    if (capture_pending) {
        /* A hold cancelled this burst to record in silence. Still a hold — the release
         * clears `recording` — and still ours to record: a capture under a live link
         * would block the host for seconds. */
        capture_pending = false;
        run_capture = recording && !app_env[0].connection_active;
        if (!run_capture) {
            recording = false;      /* nothing to record: released, or a link is up */
        }
    }
    /* Never sleep with a channel lit — the pad latch holds it high through extended
     * sleep, burning ~3 mA until the next click. Two lit channels legitimately outlive
     * a burst and must not be cut here: the recording light, when this completion is
     * the cancel a hold asked for (the capture is about to start and must not sleep
     * either); and a transfer's, when a click during a send started this burst. */
    if (!recording && !clip_tx_busy()) {
        led_off();
    }
    GLOBAL_INT_RESTORE();
    arch_set_sleep_mode(recording ? ARCH_SLEEP_OFF : app_default_sleep_mode);

    if (run_capture) {
        capture();
    }
}

/*
 * Recovery gesture: 5 clicks in quick succession (each gap under CLICK_WINDOW) drop
 * into the failsafe bootloader. enter_failsafe() fires SYNCHRONOUSLY on the 5th click,
 * no timer in the trigger path: a click is a wkupct edge that reliably wakes the
 * system. The gap timer that RESETS a partial run (click_reset) is an app_easy_timer
 * callback, which needs EXCLUDE_DLG_TIMER=0 (user_modules_config.h) or no app timer
 * callback ever runs.
 */
#define CLICKS_TO_FAILSAFE 5
#define CLICK_WINDOW 150   /* 1.5 s in 10 ms units: a longer gap restarts the count */

/* Keep the burst longer than the window, so the gap timer expires during the burst
 * (device awake), never inside extended sleep. */
_Static_assert(BURST_TU > CLICK_WINDOW, "BURST_TU must exceed CLICK_WINDOW");

static timer_hnd click_timer = EASY_TIMER_INVALID_TIMER;
static uint8_t fast_clicks;

/* Cancel a timer if one is pending, and forget its handle. */
static void timer_kill(timer_hnd *h)
{
    if (*h != EASY_TIMER_INVALID_TIMER) {
        app_easy_timer_cancel(*h);
        *h = EASY_TIMER_INVALID_TIMER;
    }
}

/* See user_app.h. Task context (clip_tx's end branch); stages only, starts nothing —
 * the burst that carries it is whichever one starts next. */
void user_beacon_restage(void)
{
    stage_adv(click_count);
}

/* The LED is the only feedback a sealed ring can give. One channel at a time, never a
 * mix; meanings live in led.h, because the transfer lights one too. A click gets a
 * 100 ms flash, long enough to read and short enough to read as an acknowledgement
 * rather than a state; recording is the thing that holds a channel lit. */
#define BLINK_UNITS  2

_Static_assert(MS_TO_TIMERUNITS(BLINK_UNITS * LED_UNIT_MS) <= BURST_TU,
               "a blink that starts a burst must fit in it, or led_off() always truncates");

static void blink(uint8_t channel)
{
    const uint8_t pattern[] = { LED_STEP(channel, BLINK_UNITS), 0x00 };
    led_play(pattern, sizeof pattern);
}

/*
 * Drop into the failsafe by invalidating the primary image, then resetting.
 *
 * There is no product header on this ring: the boot validates a single image header at
 * IMAGE_ADDR — sig 0x7051 + validflag 0xAA at +2 — so clearing that one byte is enough.
 * The offset is the Telesto record 0x40060000, confirmed against a dump of a real ring.
 *
 * FAIL-SAFE: validates the header BEFORE writing. If it does not match we write
 * nothing and do NOT reset — a benign no-op, never a corrupt-the-wrong-bytes brick.
 */
#define IMAGE_ADDR    0x5000  /* physical; == Telesto record 0x40060000 */
#define VALIDFLAG_OFF 2
#define IMG_SIG0      0x70
#define IMG_SIG1      0x51
#define IMG_VALID     0xAA

/* SPI-flash pinout lives in board_config.h. */
#define FLASH_CHIP_SIZE (256 * 1024)

/* Block-protect bits in the flash status register (SR1). If ANY are set the image slot
 * and the boot log are read-only, and every recovery write fails silently. */
#define FLASH_SR_BP_MASK  (SPI_FLASH_SR_BP0 | SPI_FLASH_SR_BP1 | SPI_FLASH_SR_BP2 | \
                           SPI_FLASH_SR_BP3 | SPI_FLASH_SR_BP4)

/* Failsafe boot-attempt log — physical == Telesto record 0x40060002. The failsafe marks
 * one slot here on every boot and, after 4 uncleared attempts, refuses the primary image
 * and stays in recovery. 4 KB-aligned, so a single sector erase clears it. */
#define BOOTLOG_ADDR  0x1F000

static const spi_cfg_t flash_spi_cfg = {
    .spi_ms      = SPI_MS_MODE_MASTER,
    .spi_cp      = SPI_CP_MODE_0,
    .spi_speed   = SPI_SPEED_MODE_4MHz,
    .spi_wsz     = SPI_MODE_8BIT,
    .spi_cs      = SPI_CS_0,
    .cs_pad.port = FLASH_PORT,
    .cs_pad.pin  = FLASH_EN_PIN,
    .spi_capture = SPI_MASTER_EDGE_CAPTURE,
};
static const spi_flash_cfg_t flash_dev_cfg = { .chip_size = FLASH_CHIP_SIZE };

/* Bring the SPI flash up before a read/program. Flash is only touched during recovery
 * and the boot-log clear, so it is brought up on demand. Pair with flash_off() on any
 * path that does NOT reset. */
static void flash_on(void)
{
    /* Power the flash first (ring only — FLASH_HAS_PWR_PINS), then let it settle. */
#ifdef FLASH_HAS_PWR_PINS
    GPIO_ConfigurePin(FLASH_PORT, FLASH_PWR1_PIN, OUTPUT, PID_GPIO, true);
    GPIO_ConfigurePin(FLASH_PORT, FLASH_PWR2_PIN, OUTPUT, PID_GPIO, true);
    arch_asm_delay_us(200);
#endif
    GPIO_ConfigurePin(FLASH_PORT, FLASH_EN_PIN,  OUTPUT, PID_SPI_EN,  true);
    GPIO_ConfigurePin(FLASH_PORT, FLASH_CLK_PIN, OUTPUT, PID_SPI_CLK, false);
    GPIO_ConfigurePin(FLASH_PORT, FLASH_DO_PIN,  OUTPUT, PID_SPI_DO,  false);
    GPIO_ConfigurePin(FLASH_PORT, FLASH_DI_PIN,  INPUT,  PID_SPI_DI,  false);
    spi_flash_configure_env(&flash_dev_cfg);
    spi_initialize(&flash_spi_cfg);
    /* Wake the flash from deep power-down: the stock firmware parks it there after every
     * access, and a Telesto PROGRAM+reset is a software reset that does not power-cycle
     * the chip, so the CFW can inherit a powered-down flash and read only garbage. The
     * SDK's release skips the tRES delay unless UDPD is set, so add it here. */
    spi_flash_release_from_power_down();
    arch_asm_delay_us(30);
    /* Clear block protection only when it is actually set: one reversible WRSR(0), no
     * OTP lock bit. WRSR needs its own WREN, unlike the erase/program helpers. */
    if (spi_flash_read_status_reg() & FLASH_SR_BP_MASK) {
        spi_flash_set_write_enable();
        spi_flash_write_status_reg(0x00);
    }
}

/* Release the flash: only deasserts CS.
 *
 * ponytail: the stock firmware also parks the flash in deep power-down here (0xB9). We
 * do not, and get away with it by accident: extended sleep drops the pad configuration,
 * so the power pins fall back to their reset mode and stop powering the chip — which is
 * what makes flash_on() re-driving those pins on every call load-bearing. Send the 0xB9
 * if the flash ever has to survive a sleep powered. */
static void flash_off(void)
{
    GPIO_ConfigurePin(FLASH_PORT, FLASH_EN_PIN, OUTPUT, PID_GPIO, true);
}

/*
 * Clear the failsafe boot-attempt log — the CFW's half of the anti-brick contract: a
 * CFW that does not clear it self-bricks into the failsafe after 4 boots.
 *
 * Reaching app_on_init means ROM boot, image validation, SDK init and the BLE GAP reset
 * all succeeded, so the contract is stamped here: erase the sector (all 0xFF), then
 * write the 0xDEADDEAD magic. Clean state on the ring is AD DE AD DE + 32x0xFF.
 *
 * ponytail: erases on every healthy boot, no skip-if-clean — the failsafe re-marks a
 * slot each boot, so it is never already clean, and the stock app rewrites the same
 * region on its stable callback (same wear).
 */
static void bootlog_clear(void)
{
    static const uint8_t magic[4] = { 0xAD, 0xDE, 0xAD, 0xDE };  /* 0xDEADDEAD LE */

    flash_on();
    /* The erase blocks for 50-300 ms inside a watchdog window that periph_init armed and
     * the SDK only reloads after app_on_init returns. Reload first: a slow sector must
     * not turn a healthy boot into the NMI path. */
    wdg_reload(WATCHDOG_DEFAULT_PERIOD);
    spi_flash_block_erase(BOOTLOG_ADDR, SPI_FLASH_OP_SE);
    spi_flash_page_program((uint8_t *)magic, BOOTLOG_ADDR, sizeof magic);
    flash_off();
}

void enter_failsafe(void)
{
    uint8_t h[3];  /* sig[2] + validflag */
    uint32_t n;

    flash_on();
    if (spi_flash_read_data(h, IMAGE_ADDR, sizeof h, &n) < 0 || n < sizeof h ||
        h[0] != IMG_SIG0 || h[1] != IMG_SIG1 || h[2] != IMG_VALID) {
        flash_off();   /* nothing valid there -> benign no-op, give the button back */
        return;
    }

    uint8_t zero = 0x00;   /* 0xAA -> 0x00 (bit-clear, no erase needed) */
    spi_flash_page_program(&zero, IMAGE_ADDR + VALIDFLAG_OFF, 1);
    platform_reset(0);
}

/* No new click within CLICK_WINDOW => start the count over. Task context, so the click
 * ISR can preempt it: the guard closes the tear between the two writes. A click landing
 * in the dispatch window before it has its count undone here — bounded and recoverable,
 * the gesture just takes another run. The timer-slot mechanics live at handle_click. */
static void click_reset(void)
{
    GLOBAL_INT_DISABLE();
    click_timer = EASY_TIMER_INVALID_TIMER;
    fast_clicks = 0;
    GLOBAL_INT_RESTORE();
}

/*
 * Hold to record — and the same hold is the last-resort reset when the firmware is not
 * answering. por_disarm() is what separates them: healthy firmware sees the hold,
 * disarms the silicon reset and records; wedged firmware never gets here, the POR keeps
 * counting, and the chip reboots at ~5 s. One gesture, right in both states.
 *
 * HOLD_TICKS is an ergonomics constant: instant on a deliberate hold, clear of a tap
 * (50-150 ms). It cannot go to zero — the red can only appear once the firmware KNOWS
 * the press is a hold, or every click gets a red flicker.
 */
#define HOLD_TICKS 50                   /* 500 ms, in 10 ms timer units */

/* The relation the whole gesture rests on: healthy firmware must see the hold and
 * disarm long before the silicon reset lands. 2x because the POR runs off an
 * uncalibrated RC oscillator, so its window is a range (see POR_HOLD_MS_NOMINAL). */
_Static_assert(HOLD_TICKS * 10 * 2 <= POR_HOLD_MS_NOMINAL,
               "HOLD_TICKS too close to the POR: a hold would reset instead of record");

static timer_hnd hold_timer = EASY_TIMER_INVALID_TIMER;

static void hold_detected(void)
{
    hold_timer = EASY_TIMER_INVALID_TIMER;

    /* The release can land in the dispatch window before this callback's first line,
     * and it settles the press as a CLICK; recording then would capture with no finger
     * on the button until the buffer filled. The pin answers. Checked and set under one
     * guard so a release cannot slip between the two. */
    bool held;   /* outside the guard: DISABLE/RESTORE are a brace pair, its own scope */
    GLOBAL_INT_DISABLE();
    held = GPIO_GetPinStatus(BTN_PORT, BTN_PIN) == 0;   /* active-low */
    /* Refused while a link is up, not only during a transfer: mic_capture owns the task
     * context for up to 6.1 s, so every GATT message would sit undispatched, and the
     * BLE ISRs preempting the poll loop would warp the pitch. */
    recording = held && !clip_tx_busy() && !app_env[0].connection_active;
    hold_served = recording;    /* same condition, so a REFUSED hold still ends as a
                                 * click on release */
    GLOBAL_INT_RESTORE();
    if (!held) {
        return;
    }

    /* Disarmed because the gesture was SEEN, not because a recording succeeded: a
     * legitimate refusal to record must never reboot the device. A release racing past
     * the guard above has already re-armed, so this disarms again and the ring sits
     * net-off until the next wake re-arms it (which is why the arm lives in
     * set_pad_functions). */
    por_disarm();
    fast_clicks = 0;                    /* a hold is not part of a rapid-click run */

    /* A transfer is reading the very buffer a recording would overwrite. Refuse rather
     * than corrupt what is already on its way out. (Also the exit for a release that
     * raced the guard above.) */
    if (!recording) {
        return;
    }
    led_hold(LED_RECORD);          /* stays lit: a pattern would end on its own */

    /* A running burst is stopped before recording, never recorded under: the capture
     * loop's sample clock was measured with the radio off, and an advertiser is also
     * connectable, so a phone could take a link into a host that will not answer for
     * six seconds. The cancel is a kernel message and the kernel runs in this very
     * task context, so it cannot complete while a blocking loop runs here: the capture
     * is handed to the burst-end handler. The SDK's own timeout timer is stopped too,
     * or it fires a second cancel later at nothing. */
    if (advertising) {
        capture_pending = true;
        app_easy_gap_advertise_with_timeout_stop();
        app_easy_gap_advertise_stop();
        return;
    }
    capture();
}

/* The recording itself, and the beacon that announces it. Task context, with the air
 * quiet: straight from hold_detected, or from the burst-end handler once the burst a
 * hold cancelled has actually ended. */
static void capture(void)
{
    /* Blocks here for the whole recording. The release interrupt still runs, and
     * clearing `recording` is what ends the loop. */
    (void)mic_capture(&recording);

    /* The capture is over — by release or by a full buffer — so the reasons to stay
     * awake are too. Idempotent when the release already ran. */
    recording = false;
    arch_set_sleep_mode(app_default_sleep_mode);

    /* The light goes out when RECORDING ends, which is not the moment the button comes
     * up: the buffer can fill while a finger is still down. The POR stays disarmed until
     * the button actually comes up, because a hold should never reset a ring that is
     * plainly alive. */
    led_off();

    /* The advertisement is how the phone learns a clip exists: build_adv reads the new
     * sample count, and non-zero is the whole signal. `advertising` is false here — a
     * hold from idle had no burst, a hold on a burst waited for its end — so this takes
     * the start path and the count gets a full BURST_TU on air. */
    advertise_click(click_count);
}

/*
 * The click itself — counting, the failsafe run, the beacon. Runs on RELEASE, because
 * a press is ambiguous: a click and a hold are the same event until the button comes
 * back up.
 *
 * ORDER IS LOAD-BEARING: every cancel first, every allocation after. app_easy_timer
 * handles carry no identity — cancel acts on a bare slot index, a slot is freed BEFORE
 * its callback runs, and allocation reuses the lowest free slot. So when this ISR
 * preempts a timer callback at dispatch, the handle we still hold points at a free
 * slot: cancelling it is a harmless no-op, but an allocation made first can take that
 * very slot and be cancelled in its place. This is the ONE place that rule is stated;
 * led_run and click_reset point here.
 *
 * ALL OF IT RUNS IN INTERRUPT CONTEXT, allocating kernel messages (app_easy_timer,
 * app_easy_gap_update_adv_data, stage_adv). The SDK's own examples do the same from the
 * wkupct callback (app_easy_wakeup), so this is what the vendor relies on.
 *
 * What does NOT belong here is any peripheral the SDK also drives from task context —
 * the GP_ADC in particular, which conditionally_run_radio_cals polls every 2 s while
 * awake. The microphone is read from task context only (capture).
 */
static void handle_click(void)
{
    click_count++;
    led_cancel();                       /* the LED's cancel, split from its darkness so
                                         * it cannot be "simplified" away as redundant */
    if (++fast_clicks >= CLICKS_TO_FAILSAFE) {
        fast_clicks = 0;
        enter_failsafe();               /* 5 fast taps => recovery (resets; no-op is benign) */
    } else {
        timer_kill(&click_timer);
        click_timer = app_easy_timer(CLICK_WINDOW, click_reset);  // run expires on a gap
        if (click_timer == EASY_TIMER_INVALID_TIMER) {
            /* Out of timer slots, so nothing will ever expire this run. Start the count
             * over rather than let clicks accumulate across arbitrary gaps into an
             * unasked-for failsafe.
             *
             * ponytail: under SUSTAINED exhaustion this disables the gesture outright,
             *           because the reset only ever lands on clicks 1-4. Acceptable
             *           while exhaustion stays a transient: the pool is 10 and a
             *           press-and-release holds at most four. If it ever stops being
             *           transient, keep the count at CLICKS_TO_FAILSAFE - 1 instead. */
            fast_clicks = 0;
        }
    }
    /* Not while a transfer owns the LED: a 100 ms flash would replace the transfer's
     * light and leave it dark for the rest of the send. */
    if (!clip_tx_busy()) {
        blink(LED_CLICK);               /* its own cancel is a no-op: led_cancel led */
    }
    advertise_click(click_count);       /* refresh active burst or start a new one */
    button_rearm();
}

/*
 * A press decides nothing. It starts the clock that tells a click from a hold, and
 * that is all it may do. Keeping this path short nearly closes the race with a fast
 * release; what little window remains is closed below: if the button is already back
 * up when we re-arm, no release wake is coming, so the click is settled here.
 */
static void on_wakeup(void)
{
    if (armed_for_release) {            /* the release: now we know which gesture it was */
        timer_kill(&hold_timer);
        if (hold_served) {              /* the hold clock ran out: it was a hold */
            hold_served = false;
            /* Also the capture's stop signal, and the disarm for a hold_detected still
             * sitting in the dispatch window — its refusal tests this flag. */
            recording = false;
            if (!clip_tx_busy()) {      /* a transfer may own the LED by now: the buffer
                                         * can fill, and the phone start pulling, while
                                         * the finger is still down */
                led_off();
            }
            por_arm();                  /* the net is back before the button is idle */
            button_rearm();                 /* hold_detected advertises once its loop ends */
            return;
        }
        handle_click();                 /* it did not: a click */
        return;
    }

    /* Cancel only, no darkness: a transfer may own the light. */
    led_cancel();
    timer_kill(&hold_timer);
    hold_timer = app_easy_timer(HOLD_TICKS, hold_detected);
    /* ponytail: unchecked on purpose. With the pool exhausted there is no hold
     *           detection, so the POR stays armed and a long hold becomes the silicon
     *           reset at ~5 s — the right failure for a ring too wedged to run timers.
     *           A tap is still a click via the release path below. */
    button_rearm();

    if (!armed_for_release) {
        /* Already back up — too fast for a hold, and no release wake will arrive. */
        timer_kill(&hold_timer);
        handle_click();
    }
}

void app_on_init(void)
{
    default_app_on_init();
    /* Satisfy the anti-brick contract once boot is stable. */
    bootlog_clear();

    /* Without this the boot burst carries flags and the device name and nothing else:
     * the manufacturer data that IDENTIFIES a CFW ring (the phone keys on company
     * 0xFFFF) would first appear on the first click. */
    stage_adv(click_count);

    wkupct_register_callback(on_wakeup);
    button_rearm();                     /* pin idle-high at boot -> arms for the first press */
    /* The button pull-up and the POR are armed from set_pad_functions(), not here:
     * periph_init re-runs on every wake from extended sleep, app_on_init runs once. */
}
