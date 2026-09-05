/* Clip transfer over GATT notifications — see include/clip_tx.h for the protocol. */
#include <clip_tx.h>
#include <mic.h>
#include <led.h>
#include <user_app.h>       /* user_beacon_restage — the beacon must follow the state */
#include <user_custs1_def.h>
#include <custs1_task.h>
#include <gattc.h>          /* gattc_get_mtu */
#include <prf.h>
#include <ke_msg.h>
#include <string.h>

#define CHUNK_MAX DEF_SVC1_CTRL_POINT_CHAR_LEN

#define CMD_SEND  0x01

static const uint8_t *clip;
static uint16_t total;      /* bytes to send */
static uint16_t sent;
static uint16_t chunk_len;
static uint8_t  conn;
static bool     active;
static bool     subscribed; /* the Control Point CCCD, as the peer last wrote it */

/* End the transfer WITHOUT releasing the clip: it was not delivered, so it stays held
 * and fetchable. The delivered path lives in send_next's end branch alone. */
static void stop_transfer(void)
{
    active = false;
    led_off();
}

static void notify(const uint8_t *data, uint16_t len)
{
    struct custs1_val_ntf_ind_req *req = KE_MSG_ALLOC_DYN(CUSTS1_VAL_NTF_REQ,
        prf_get_task_from_id(TASK_ID_CUSTS1), TASK_APP, custs1_val_ntf_ind_req, len);

    req->conidx       = conn;
    req->notification = true;
    req->handle       = SVC1_IDX_CONTROL_POINT_VAL;
    req->length       = len;
    memcpy(req->value, data, len);
    KE_MSG_SEND(req);
}

static void send_next(void)
{
    uint16_t left = total - sent;

    if (left == 0) {
        active = false;
        led_off();
        /* Release only after every chunk is confirmed; interrupted sends retain the clip. */
        mic_clip_release();
        /* Re-stage from current state: the staged advertisement still offers the
         * released clip, the post-disconnect burst would send it, the phone would
         * fetch-on-sight and clip_tx_start would refuse in silence, a reconnect
         * loop broken only by a physical click. */
        user_beacon_restage();
        return;
    }
    if (left > chunk_len) {
        left = chunk_len;
    }
    notify(&clip[sent], left);
    sent += left;
}

void clip_tx_start(uint8_t conidx)
{
    uint16_t samples;

    if (active) {
        return;
    }
    /* A clear CCCD makes the SDK skip sending but still confirm GAP_ERR_NO_ERROR
     * (custs1_task.c:240-278). Check before sending or an undelivered clip is released. */
    if (!subscribed) {
        return;
    }
    /* Blocking capture shares this task context, so it cannot overwrite the buffer
     * during a send. If capture becomes asynchronous, add an explicit recording guard. */
    clip = mic_clip(&samples);
    if (samples == 0) {
        return;
    }

    /* The SDK silently truncates at MTU-3. Use the negotiated MTU (default 23) so
     * `sent` advances only by the bytes carried on air. */
    chunk_len = gattc_get_mtu(conidx) - 3;
    if (chunk_len > CHUNK_MAX) chunk_len = CHUNK_MAX;

    conn      = conidx;
    total     = (samples + 1) / 2;      /* two 4-bit samples per byte */
    sent      = 0;
    active    = true;

    led_hold(LED_TRANSFER);     /* lit for the whole send, dark when it ends either way */

    const uint8_t hdr[3] = { CMD_SEND, (uint8_t)samples, (uint8_t)(samples >> 8) };
    notify(hdr, sizeof hdr);
    /* The first chunk waits for THIS notification's confirmation, so the header and the
     * data cannot race each other out of order. */
}

void clip_tx_on_sent(void)
{
    if (!active) {
        return;
    }
    /* Re-check the CCCD: the peer can unsubscribe mid-transfer. Preserve the clip
     * instead of accepting skipped notifications as delivery (see clip_tx_start). */
    if (!subscribed) {
        stop_transfer();
        return;
    }
    /* The header's confirmation releases the first chunk, each chunk's the next. */
    send_next();
}

void clip_tx_set_subscribed(bool on)
{
    subscribed = on;
}

void clip_tx_abort(void)
{
    if (active) {
        stop_transfer();
    }
    /* The CCCD belongs to the connection that just dropped, not to the ring. */
    subscribed = false;
}

bool clip_tx_busy(void)
{
    return active;
}
