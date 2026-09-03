#ifndef CLIP_TX_H_
#define CLIP_TX_H_

/*
 * Sending a recorded clip to the phone, over GATT notifications on the Control Point.
 *
 * Protocol, all of it:
 *
 *   advertisement    the clip's sample count is already in the beacon, and non-zero
 *                    IS "a clip is waiting" — no extra flag was needed
 *   app -> ring      enable notifications on the Control Point (REQUIRED: a send with
 *                    the CCCD clear is discarded and still reported as delivered — see
 *                    clip_tx_start)
 *   app -> ring      write {0x01}
 *   ring -> app      notify {0x01, samples_lo, samples_hi}      the header
 *   ring -> app      notify <chunk>, one per SEND CONFIRMATION, until (samples + 1) / 2
 *                    bytes have arrived. The app counts; there is no end marker, since
 *                    the header already says how much is coming.
 *
 * The chunk is what the link's MTU carries (MTU - 3), capped by the characteristic
 * length. A client that never asked for a bigger MTU gets 20-byte chunks — slow, but
 * every byte lands.
 *
 * One chunk per confirmation is the whole flow control, and it is not optional: pushing
 * notifications in a loop exhausts the kernel message heap. CUSTS1_VAL_NTF_CFM is the
 * clock.
 *
 * No per-chunk header. The link delivers in order and retransmits, and the header's
 * count frames the transfer; offsets would buy detection of a firmware bug, not of a
 * radio one. Add them if a bug ever asks.
 */
#include <stdbool.h>
#include <stdint.h>

/* Begin sending. Ignored when there is nothing to send, a transfer is already up, or
 * the peer has not subscribed. */
void clip_tx_start(uint8_t conidx);

/*
 * The peer wrote the Control Point's CCCD.
 *
 * Tracked rather than read back because the SDK exposes no accessor for a CCC value, and
 * a write to one arrives here as an ordinary CUSTS1_VAL_WRITE_IND on the descriptor's
 * own handle (custs1_task.c:603-618). Wired in ble_handlers.c; a dropped link clears it
 * via clip_tx_abort. Re-checked mid-transfer: an unsubscribe stops the send with the
 * clip still held.
 */
void clip_tx_set_subscribed(bool on);

/* A notification completed — send the next chunk. Wired to CUSTS1_VAL_NTF_CFM. */
void clip_tx_on_sent(void);

/*
 * The link dropped: give up on a transfer that will never finish, and forget the
 * peer's subscription with it (a CCCD belongs to a connection, not to the ring).
 * Without it clip_tx would stay "busy" forever: refusing every later recording, and
 * holding its channel lit with nothing left to turn it off.
 */
void clip_tx_abort(void);

/* True while a transfer is in flight. Recording refuses during one: the sender is
 * reading the very buffer a new recording would overwrite. */
bool clip_tx_busy(void);

#endif // CLIP_TX_H_
