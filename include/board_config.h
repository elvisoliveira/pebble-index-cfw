#ifndef BOARD_CONFIG_H_
#define BOARD_CONFIG_H_

/*
 * Device differentiation — the ONE place the ring and the DA14535 kit differ.
 *
 * Default (nothing defined) = the shipping RING (FCGQFN24). Define TARGET_KIT (via
 * -DKIT_DEFS=TARGET_KIT) for the DA14535 USB devkit bench build. Everything else in the
 * CFW is shared between the two boards.
 *
 *                      ring (default)          renesas kit (TARGET_KIT)
 *   button             P0_1                    P0_11 (J4 "INT") — SW2's pin, so an
 *                                              external button there sits in parallel
 *                                              with it and both work
 *   flash CS/CLK/DO/DI  P0_9/P0_0/P0_6/P0_11    P0_1/P0_4/P0_0/P0_3 (the kit's own AT25XE021A)
 *   flash power pins   P0_4, P0_3 driven       none (those pins ARE the kit's SPI CLK/MISO)
 *                      (P0_3 is really the mic's VCC — see the ring branch below)
 *   RGB LED A/B/C      P0_10/P0_8/P0_2        P0_9/P0_8/P0_6 (J4 "PWM"/"SDA"/"RX")
 *                      (red/green/blue on both)
 *   microphone in      P0_7                    P0_7 (J3 "CS") — same pin on both
 *   microphone power   P0_3 driven HIGH        none (bench module runs off J3 "3V3")
 *
 * The pin numbers are the ring's own, measured on hardware. DC-DC is NOT here:
 * periph_init auto-detects buck->boost, same code both boards.
 */
#include <gpio.h>

#define BTN_PORT     GPIO_PORT_0
#define FLASH_PORT   GPIO_PORT_0
#define LED_PORT     GPIO_PORT_0
#define MIC_PORT     GPIO_PORT_0

#ifdef TARGET_KIT
    /* P0_11 is SW2's pin. An external momentary button on J4 "INT" sits in PARALLEL
     * with SW2 — both only close the pin to ground. Nothing on this build drives P0_11
     * as an output, so SW2's 270 R to ground is harmless. */
    #define BTN_PIN        GPIO_PIN_11
    #define FLASH_EN_PIN   GPIO_PIN_1   /* CS   */
    #define FLASH_CLK_PIN  GPIO_PIN_4   /* CLK  */
    #define FLASH_DO_PIN   GPIO_PIN_0   /* MOSI */
    #define FLASH_DI_PIN   GPIO_PIN_3   /* MISO */
    /* no FLASH_HAS_PWR_PINS: on the kit P0_4/P0_3 are the SPI CLK/MISO, not power enables */
    /* RGB LED: every channel lights on a HIGH, same polarity as the ring. P0_9 also
     * drives the kit's own D7, so channel A blinks twice over. P0_5 (J4 "TX") is NOT
     * usable — the J-Link OB's virtual COM port owns it and it reads stuck high; P0_6
     * (J4 "RX") is the VCOM's other half but the OB leaves it alone. That leaves exactly
     * five usable pins for five jobs. */
    #define LED_A_PIN      GPIO_PIN_9   /* J4 "PWM" */
    #define LED_B_PIN      GPIO_PIN_8   /* J4 "SDA" — same channel, same pin as the ring */
    #define LED_C_PIN      GPIO_PIN_6   /* J4 "RX"  */
    /* Microphone: a MAX9814 module on J3 "3V3"/GND, output into P0_7, powered whenever
     * the board is (no enable pin).
     *
     * MICOUT rests at 1.23 V typical (1.14-1.32 V across parts, which is why mic_capture
     * measures the bias instead of assuming one) and swings roughly 0.4-2.0 V, which
     * clears the ring's 0-1.8 V window — hence the wider attenuator here.
     *
     * GAIN and A/R float: 60 dB, and a 1:4000 attack-to-release ratio (1.1 ms attack,
     * 30 ms hold, 4.4 s release with the reference timing cap). Two consequences: the
     * ~4 ms bias burst that opens a capture is four attack times, so it is already
     * AGC-compressed; and after any loud sound the gain stays down for ~4.4 s, so two
     * recordings in a row do not start from comparable levels.
     *
     * THE RING HAS NO AGC AT ALL, so the pumping this module adds to a recording is a
     * property of the BENCH, not of the product. Do not tune the capture path against
     * it; tying TH to MICBIAS disables the AGC if a flat reference is ever wanted. What
     * the two boards DO share is that neither has any anti-aliasing. */
    #define MIC_ADC_ATTN   ADC_INPUT_ATTN_3X   /* 0-2.7 V */
    /* Same as the ring, and for a reason rather than a copy: the rate is set by the
     * capture loop's own timing (see the ring's entry), and both boards run the same
     * loop. The attenuator is a passive divider at the input; a conversion costs the
     * same on both. */
    #define MIC_SOURCE_RATE_HZ  14160
#else
    #define BTN_PIN        GPIO_PIN_1
    #define FLASH_EN_PIN   GPIO_PIN_9   /* SPI CS  — FUNC_SPI_CSN0, cs_pad.pin */
    #define FLASH_CLK_PIN  GPIO_PIN_0   /* SPI CLK — FUNC_SPI_CLK */
    #define FLASH_DO_PIN   GPIO_PIN_6   /* SPI DO  — FUNC_SPI_DO */
    #define FLASH_DI_PIN   GPIO_PIN_11  /* SPI DI  — FUNC_SPI_DI */
    /* Power enables the stock app raises before touching the flash. P0_4 is the flash's
     * own VCC; P0_3 is the MICROPHONE's (the stock app's refcounted rail: 0=LED at
     * 3.0 V, 1=flash at 1.8 V, 2=mic at 1.8 V). Raised here too, to match what the
     * ring's own code does; mic.c drives P0_3 LOW after every recording, so flash_on()
     * is the only other thing that ever raises it. */
    #define FLASH_HAS_PWR_PINS
    #define FLASH_PWR1_PIN GPIO_PIN_4   /* flash VCC */
    #define FLASH_PWR2_PIN GPIO_PIN_3   /* mic VCC — same pin as MIC_PWR_PIN below */
    /* RGB LED: three pins, plain GPIO, HIGH to light. P0_10 is RED, P0_8 GREEN, P0_2
     * BLUE (measured on a real ring). The assignment maps JOB to colour (led.h):
     * recording wants red, so channel A takes P0_10.
     *
     * ⚠ P0_2 and P0_10 are also the SWD pins, and that is a PCB fact: the flex routes
     * the LED to those pads. The LED does NOT cost SWD, though — the CFW already does:
     * periph_init ends with GPIO_set_pad_latch_en(true), the port mode register then
     * wins over the debug mux, and P0x_MODE_REG resets to INPUT/PID_GPIO. So SWD lives
     * only in the window between reset and that latch call, LED or no LED, which is
     * what the bench recovery procedures rely on. */
    #define LED_A_PIN      GPIO_PIN_10  /* RED   — recording.  ⚠ also SWDIO/SWCLK */
    #define LED_B_PIN      GPIO_PIN_8   /* GREEN — sending a clip */
    #define LED_C_PIN      GPIO_PIN_2   /* BLUE  — click.     ⚠ also SWDIO/SWCLK */
    /* Microphone: the analog MEMS marked R61E G31H, powered from P0_3 and read on P0_7.
     * Attenuator and settle time are byte-identical to the stock config.
     *
     * A pad's HIGH is VBAT_HIGH, and this CFW leaves the DC-DC at 3.0 V (the LED needs
     * it, led.c) where the stock app refcounts it down to 1.8 V for the mic. So the MEMS
     * rests near 1.5 V, high in a 0-1.8 V window — and that costs nothing: a bare MEMS
     * has no preamplifier, speech is ~10 mV peak-to-peak, and the bias is measured per
     * capture (mic.c). A wider attenuator would only pay a factor of two in amplitude
     * for headroom nothing uses. If a future part rests above 1.8 V this saturates and
     * the recording goes silent — loud, and one constant to walk back. */
    #define MIC_ADC_ATTN   ADC_INPUT_ATTN_2X   /* 0-1.8 V — the ring's own choice */
    #define MIC_HAS_PWR_PIN
    #define MIC_PWR_PIN    GPIO_PIN_3
    #define MIC_PWR_SETTLE_US 50
    /* The stock app never samples a MEMS that has been powered for less than ~150 ms
     * (it busy-waits that long after raising P0_3, nominally for a flash erase). A bias
     * measured while still rising is subtracted from the whole clip, and the encoder
     * then spends six seconds chasing an offset that was never real. */
    #define MIC_WARMUP_MS  150
    /*
     * The rate the converter free-runs at on THIS board — the capture loop's own timing,
     * not a property of the ADC. The loop converts every iteration but only encodes
     * when it EMITS, and how often it emits is set by this very constant, so the number
     * chases a target it moves. Solved from two measurements with
     * Fs = 1/(Ta + Te/R), R = MIC_SOURCE/8000: Ta = 52.6 us per 64x-oversampled
     * conversion, Te = 32.0 us of encode work (the integer divide, the DC filter, the
     * ADPCM ladder, the store); wanting 8000 Hz out gives R = 1.7699, so 14160.
     *
     * Measure it with a train of 20 ms 400 Hz bursts spaced exactly 1.000 s, played
     * from a phone held against the ring: the envelope's autocorrelation gives the
     * period in labelled seconds, the burst's apparent frequency gives 400/k, and the
     * two must agree. ANY change to the work done per emitted sample moves this
     * constant — drop the divide, change the codec, add a filter, and it must be
     * measured again. Getting it wrong does not fail loudly: the clip is still labelled
     * 8 kHz and simply plays at the wrong speed. The real cure is the stock app's
     * clocked DMA chain, where the rate owes nothing to what the CPU is doing.
     */
    #define MIC_SOURCE_RATE_HZ  14160
#endif

/* The ADC input is the ONE thing the microphone does not differ on: P0_7 is single-ended
 * channel 3 on both boards. Expands to an adc.h enum, so only a file that includes
 * <adc.h> may use it — mic.c does. */
#define MIC_ADC_INPUT      ADC_INPUT_SE_P0_7

#endif // BOARD_CONFIG_H_
