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
        /* Released only here, after every chunk was confirmed — so the advertisement
         * stops offering a clip that has already been taken, and a transfer that dies
         * halfway leaves the recording intact to be asked for again. */
        mic_clip_release();
        /* The staged advertisement still offers the clip that was just released; the
         * post-disconnect burst would send it, the phone would fetch-on-sight, and
         * clip_tx_start would refuse in silence — a reconnect loop broken only by a
         * physical click. Re-stage from current state instead, here, where the state
         * changed. */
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
    /*
     * Without the subscription there is nothing to send INTO, and the stack will not say
     * so: custs1_exe_operation skips a connection whose CCCD is clear and then confirms
     * the notification with GAP_ERR_NO_ERROR anyway (custs1_task.c:240-278). Every chunk
     * would "succeed" without reaching the air, at kernel-message speed, and the clip
     * would be released as delivered. There is no status to test afterwards — the test
     * has to happen here, before the clip is spent.
     */
    if (!subscribed) {
        return;
    }
    /* No recording can be running here TODAY: mic_capture blocks the task context this
     * write arrives in, so the two cannot overlap. The day capture goes DMA and stops
     * blocking, that protection evaporates — add a recording check here, or this walks
     * a buffer being overwritten. */
    clip = mic_clip(&samples);
    if (samples == 0) {
        return;
    }

    /* The link's own truth. A client that skipped the MTU exchange sits at ATT 23; the
     * stack truncates every notification to MTU-3 on air with NO error while `sent`
     * advances by the full chunk — the transfer would "complete" and release the clip
     * with ~8% of it delivered. So the chunk is whatever the MTU carries, never more. */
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
    /* The start-time gate, re-checked mid-flight: the peer can clear the CCCD during
     * the transfer (app backgrounded, user toggled), and custs1 then skips-but-confirms
     * every remaining chunk — the rest of the clip would "send" at kernel-message speed
     * without touching the air and be released as delivered. Stop instead; the clip
     * stays held and fetchable. */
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
