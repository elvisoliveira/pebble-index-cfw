#ifndef MIC_H_
#define MIC_H_

/*
 * Microphone — the ring has an analog MEMS on P0_7, read by the GP_ADC. Not a PDM part:
 * the DA14535 has no audio peripheral at all. The stock app converts single-ended on
 * channel 3 with chopping on and 64x oversampling; board_config.h has what differs per
 * board.
 *
 * One thing lives here: a RECORDING, as a blocking poll loop (mic_capture) in task
 * context. Nothing here may run from the button ISR: the SDK polls this same GP_ADC
 * from task context for its radio temperature calibration (conditionally_run_radio_cals,
 * every 2 s while awake), and an ISR reconfiguring the converter under that poll hands
 * it a microphone sample as a temperature, or leaves it spinning on a converter the ISR
 * just disabled.
 *
 * The stock firmware instead streams at 10 kHz by putting UART2 in internal loopback
 * and chaining three DMA channels, so the character rate clocks the conversions. That
 * is the way to go the day capture has to share the chip with a live radio; the loop
 * here owns the CPU while it runs.
 */
#include <stdbool.h>
#include <stdint.h>

/*
 * The clip's sample rate. The ADC free-runs at MIC_SOURCE_RATE_HZ (board_config.h, a
 * MEASURED per-board number), and the loop averages that down to 8 kHz — the telephone
 * standard, plenty for voice, and 77% more recording out of the same buffer. Averaging
 * rather than dropping, because dropping folds everything above 4 kHz back into the
 * band. Whoever plays the clip has to use this rate or the pitch comes out wrong.
 */
#define MIC_SAMPLE_RATE_HZ  8000

/*
 * Record until told to stop, ADPCM-encoded as it goes: adc_get_sample() in a loop. The
 * conversion time sets the rate — deterministic, so it can be measured once. The caller
 * keeps the radio off for the duration, because BLE interrupts preempting this loop
 * would stretch that clock and warp the pitch.
 *
 * The ADC's own continuous mode does NOT work for this: without an interval it does not
 * sustain conversions at all, and the interval register's 1.024 ms resolution caps it
 * near 976 Hz. That is why the stock firmware clocks conversions from UART2 + DMA.
 *
 * *keep is polled every sample and ends the recording once it reads false.
 */
uint16_t mic_capture(const volatile bool *keep);

/* The clip: one ADPCM nibble per sample, low nibble first. */
const uint8_t *mic_clip(uint16_t *samples);

/* Drop the clip once it has been delivered. This is what makes "samples > 0" mean
 * "there is audio you have not taken" rather than merely "there is audio", so the
 * phone can fetch on sight instead of guessing whether it already has this clip. */
void mic_clip_release(void);

#endif // MIC_H_
