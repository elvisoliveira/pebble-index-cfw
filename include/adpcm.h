#ifndef ADPCM_H_
#define ADPCM_H_

/*
 * IMA ADPCM — 4 bits per sample, about the quality of 12-bit PCM on speech. It is here
 * for range, not for bandwidth: the clip lives in RAM, and at 4 bits a sample the same
 * buffer holds four times the audio. Table-driven and multiply-free.
 */
#include <stdint.h>

/* Zero-init before every clip: a decoder starting from the same zeroed state tracks it. */
typedef struct {
    int16_t predictor;   /* the decoder's running estimate, mirrored here */
    uint8_t index;       /* position in the step table, 0..88 */
} adpcm_state_t;

/* Encode one signed sample into a nibble, advancing the state. */
uint8_t adpcm_encode(adpcm_state_t *st, int16_t sample);

#endif // ADPCM_H_
