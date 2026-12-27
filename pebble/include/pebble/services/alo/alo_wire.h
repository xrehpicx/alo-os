/* SPDX-FileCopyrightText: 2026 Raj Sharma */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/**
 * @defgroup services_alo_wire alo wire format
 * @ingroup services
 * @brief The bytes of the alo GATT service: frames, messages and the Enso Day payload.
 *
 * Specified in docs/alo-ble-protocol.md, which a change here must follow. Nothing here keeps state
 * or touches the hardware. Every integer is little-endian.
 * @{
 */

/**
 * Versions of the protocol. A watch answers in the version a session was opened with. Version 2
 * adds forward secrecy to the session, and the messages that say so below. Pairing is the same in
 * both, and its frames carry version 1.
 */
#define ALO_PROTO_V1     1
#define ALO_PROTO_V2     2
#define ALO_PROTO_OLDEST ALO_PROTO_V1
#define ALO_PROTO_NEWEST ALO_PROTO_V2

/** Service and characteristics: A1000001-414C-4F4F-5342-4C45000000xx, least significant first. */
#define ALO_UUID128_BYTES(_id) \
  (_id), 0x00, 0x00, 0x00, 0x45, 0x4C, 0x42, 0x53, 0x4F, 0x4F, 0x4C, 0x41, 0x01, 0x00, 0x00, 0xA1
#define ALO_UUID_SERVICE 0x00
#define ALO_UUID_CONTROL 0x01
#define ALO_UUID_AUDIO   0x02
#define ALO_UUID_ENSO    0x03
#define ALO_UUID_INFO    0x04

#define ALO_KEY_LEN         32
#define ALO_PUBKEY_LEN      64
#define ALO_NONCE_LEN       16
#define ALO_X25519_LEN      32
#define ALO_TAG_LEN         16
#define ALO_HASH_LEN        32
#define ALO_SESSION_KEY_LEN 16
#define ALO_GCM_NONCE_LEN   12

/** Longest frame either side sends: what fits in one notification at an ATT MTU of 247. */
#define ALO_FRAME_MAX 244
/** Smallest ATT MTU the service works with. iOS and macOS negotiate 185 or more. */
#define ALO_MIN_MTU 128

#define ALO_CLEAR_HEADER_LEN  3 /* version, kind, opcode */
#define ALO_SEALED_HEADER_LEN 6 /* version, kind, counter */
#define ALO_SEALED_OVERHEAD   (ALO_SEALED_HEADER_LEN + ALO_TAG_LEN)
#define ALO_PLAIN_MAX         (ALO_FRAME_MAX - ALO_SEALED_OVERHEAD)

enum alo_frame_kind {
  ALO_FRAME_CLEAR = 0x00,
  ALO_FRAME_SEALED = 0x01,
};

/** Second byte of the AES-GCM nonce: each characteristic counts its own frames. */
enum alo_channel {
  ALO_CHANNEL_CONTROL = 0x01,
  ALO_CHANNEL_AUDIO = 0x02,
  ALO_CHANNEL_ENSO = 0x03,
};

/** First byte of the AES-GCM nonce. */
enum alo_direction {
  ALO_DIR_TO_WATCH = 0x01,
  ALO_DIR_FROM_WATCH = 0x02,
};

enum alo_opcode {
  /* Clear frames: pairing. */
  ALO_OP_PAIR_START = 0x01,
  ALO_OP_PAIR_KEY = 0x02,
  ALO_OP_PAIR_REVEAL = 0x03,
  ALO_OP_PAIR_CONFIRM = 0x04,
  ALO_OP_PAIR_FINISH = 0x05,
  ALO_OP_PAIR_DONE = 0x06,
  ALO_OP_PAIR_ABORT = 0x07,
  /* Clear frames: opening a session. */
  ALO_OP_AUTH_HELLO = 0x10,
  ALO_OP_AUTH_CHALLENGE = 0x11,
  ALO_OP_AUTH_PROOF = 0x12,
  ALO_OP_AUTH_FAIL = 0x1F,
  /* Sealed frames. */
  ALO_OP_STATUS_REQUEST = 0x20,
  ALO_OP_STATUS = 0x21,
  ALO_OP_PHONE_STATE = 0x22,
  ALO_OP_LOCK = 0x23,
  ALO_OP_UNLOCK = 0x24,
  ALO_OP_GHOST_MODE = 0x25,
  ALO_OP_MARK = 0x26,
  ALO_OP_STRIKE_THAT = 0x27,
  ALO_OP_THE_ASK_STOP = 0x28,
  ALO_OP_HAPTIC_ALERT = 0x29,
  ALO_OP_RECORD_STATE = 0x2A,
  ALO_OP_RECORD_STOP = 0x2B,
  ALO_OP_UNPAIR = 0x2C,
  ALO_OP_EVENT_ACK = 0x2D,
  ALO_OP_RESULT = 0x2E,
  ALO_OP_ENSO = 0x2F, /**< Names an Enso Day write in a RESULT. */
  /* Sealed frames of version 2. In a session of version 1 the watch neither sends nor takes them.
   */
  ALO_OP_OFF_THE_RECORD = 0x30, /**< The wearer asks for a pause. The app confirms, or not. */
  ALO_OP_FELT_ACK = 0x31,       /**< Reserved. */
  ALO_OP_NIGHTSTAND = 0x32,     /**< One calm line for the nightstand or the first light. */
  ALO_OP_CONTEXT = 0x33,        /**< What happened around the wearer, as TLVs. */
};

enum alo_result {
  ALO_RESULT_OK = 0,
  ALO_RESULT_UNSUPPORTED = 1,
  ALO_RESULT_INVALID = 2,
  ALO_RESULT_LOCKED = 3,
  ALO_RESULT_STALE = 4,    /**< UNLOCK for an older lock than the current one. */
  ALO_RESULT_QUIET = 5,    /**< HAPTIC_ALERT held back by Quiet Time. */
  ALO_RESULT_FAILED = 6,   /**< It could not be done or saved. */
  ALO_RESULT_NOT_WORN = 7, /**< Version 2: no text for a watch that nobody wears. */
};

/** ATT error of a sealed write that no open session vouches for: authenticate again. */
#define ALO_ATT_ERR_NO_SESSION 0x80

enum alo_pair_abort_reason {
  ALO_PAIR_ABORT_DECLINED = 1,
  ALO_PAIR_ABORT_TIMEOUT = 2,
  ALO_PAIR_ABORT_LOCKED = 3,
  ALO_PAIR_ABORT_ALREADY_PAIRED = 4,
  ALO_PAIR_ABORT_MISMATCH = 5,
  ALO_PAIR_ABORT_VERSION = 6,
  ALO_PAIR_ABORT_BUSY = 7,
  ALO_PAIR_ABORT_FAILED = 8,
};

enum alo_auth_fail_reason {
  ALO_AUTH_FAIL_NOT_PAIRED = 1,
  ALO_AUTH_FAIL_PROOF = 2,
  ALO_AUTH_FAIL_WAIT = 3, /**< Another device of the user has to wait for the phone's turn. */
  ALO_AUTH_FAIL_VERSION = 4,
};

/** Flags of STATUS. */
#define ALO_STATUS_LOCKED    (1U << 0)
#define ALO_STATUS_GHOST     (1U << 1)
#define ALO_STATUS_RECORDING (1U << 2)
#define ALO_STATUS_CHARGING  (1U << 3)
#define ALO_STATUS_QUIET     (1U << 4)
/** The watch speaks a newer version than this session's: who asked for the newer one was tricked.
 */
#define ALO_STATUS_NEWER (1U << 5)
/** Version 2: the watch takes a line of text, as someone wears it or it is on the charger. */
#define ALO_STATUS_TAKES_LINES (1U << 6)

/** Flags of PHONE_STATE. */
#define ALO_PHONE_AMBIENT (1U << 0)
#define ALO_PHONE_MEETING (1U << 1)
#define ALO_PHONE_ASK     (1U << 2)
/** Version 2: the app paused Ambient. Only this makes the watch say "Paused". */
#define ALO_PHONE_PAUSED (1U << 3)
/** Version 2: with Ambient on, the watch may listen too. */
#define ALO_PHONE_WATCH_MIC (1U << 4)
#define ALO_PHONE_KNOWN_V1  (ALO_PHONE_AMBIENT | ALO_PHONE_MEETING | ALO_PHONE_ASK)
#define ALO_PHONE_KNOWN     (ALO_PHONE_KNOWN_V1 | ALO_PHONE_PAUSED | ALO_PHONE_WATCH_MIC)

enum alo_record_reason {
  ALO_RECORD_REASON_NONE = 0,
  ALO_RECORD_REASON_USER = 1,        /**< Stopped on the watch. */
  ALO_RECORD_REASON_PHONE = 2,       /**< RECORD_STOP. */
  ALO_RECORD_REASON_LOCKED = 3,      /**< Privacy Lock: the phone must discard the stream. */
  ALO_RECORD_REASON_GHOST = 4,       /**< Ghost Mode. */
  ALO_RECORD_REASON_LINK = 5,        /**< The session ended. */
  ALO_RECORD_REASON_INTERRUPTED = 6, /**< The system took the microphone, e.g. for dictation. */
  ALO_RECORD_REASON_STRUCK = 7,   /**< Struck by the wearer: the phone must discard the stream. */
  ALO_RECORD_REASON_QUIET = 8,    /**< Ambient: nobody spoke for a while. */
  ALO_RECORD_REASON_DISARMED = 9, /**< Ambient: the watch may not listen any longer. */
};

/** RECORD_STATE of version 2: what the stream is. */
enum alo_record_kind {
  ALO_RECORD_JOT = 0,     /**< The wearer started it. */
  ALO_RECORD_AMBIENT = 1, /**< Speech the watch heard while Ambient is on. */
};

enum alo_event_source {
  ALO_SOURCE_BUTTON = 0,
  ALO_SOURCE_TOUCH = 1,
  ALO_SOURCE_DOUBLE_TAP = 2, /**< On the glass. */
  /* Version 2. A session of version 1 gets the closest of the above. */
  ALO_SOURCE_PALM = 3,
  ALO_SOURCE_RAISE = 4, /**< The watch was brought to the mouth. */
  ALO_SOURCE_FLICK = 5,
  ALO_SOURCE_KNOCK = 6, /**< Twice on the case. */
  ALO_SOURCE_WATCH = 7, /**< The watch by itself. It does not say why. */
};

/** What the wearer's body is doing. One byte, and never a sample of any sensor. */
enum alo_body {
  ALO_BODY_UNKNOWN = 0,
  ALO_BODY_STILL = 1,
  ALO_BODY_ON_FEET = 2,
  ALO_BODY_WALKING = 3,
  ALO_BODY_IN_TRANSIT = 4,
  ALO_BODY_ASLEEP = 5, /**< Stays on the watch: see alo_wire_body(). */
  ALO_BODY_OFF_WRIST = 6,
  ALO_BODY_ON_CHARGER = 7,
};

/** Whether the watch listens. */
enum alo_listening {
  ALO_LISTENING_OFF = 0,
  ALO_LISTENING_SNIFF = 1, /**< A tenth of each second, for speech. */
  ALO_LISTENING_SPEECH = 2,
};

/** The event happened while no session was open. */
#define ALO_EVENT_LATE (1U << 0)

/** A mark, a strike or a stop, kept on the watch until the phone acknowledges it. */
struct alo_event {
  uint8_t opcode; /**< ALO_OP_MARK, ALO_OP_STRIKE_THAT or ALO_OP_THE_ASK_STOP; 0 for none. */
  uint8_t source; /**< enum alo_event_source */
  uint8_t flags;
  uint8_t reserved;
  uint16_t stream_id; /**< Recording it happened in, 0 for none. */
  uint16_t window_s;  /**< STRIKE_THAT: how far back it reaches. */
  uint32_t id;
  uint32_t audio_seq; /**< Next audio frame of the recording when it happened. */
  uint64_t utc_ms;
  uint64_t mono_ms; /**< Watch uptime. Starts over when the watch restarts. */
};

struct alo_status {
  uint16_t flags;
  uint8_t battery_percent;
  uint8_t pending_events;
  uint32_t lock_epoch;
  uint16_t stream_id;
  uint64_t utc_ms;
  uint64_t mono_ms;
  /* Version 2. */
  uint8_t body;      /**< enum alo_body */
  uint8_t listening; /**< enum alo_listening */
};
#define ALO_STATUS_V1_LEN 26
#define ALO_STATUS_LEN    30

struct alo_record_state {
  uint16_t stream_id;
  bool recording;
  uint8_t reason;
  uint16_t sample_rate;
  uint16_t frame_samples;
  uint8_t speex_bitstream;
  uint64_t utc_ms;
  uint64_t mono_ms;
  /* Version 2. */
  uint8_t kind;   /**< enum alo_record_kind */
  uint8_t source; /**< enum alo_event_source */
};
#define ALO_RECORD_STATE_V1_LEN 26
#define ALO_RECORD_STATE_LEN    28
#define ALO_CODEC_SPEEX_WB      1

#define ALO_HAPTIC_MAX_SEGMENTS   10
#define ALO_HAPTIC_MAX_SEGMENT_MS 1000
#define ALO_HAPTIC_MAX_TOTAL_MS   5000

/** Durations that alternate on and off, starting with on. */
struct alo_haptic {
  bool urgent; /**< Version 2: not softened while the wearer types. */
  uint8_t count;
  uint16_t segments_ms[ALO_HAPTIC_MAX_SEGMENTS];
};

#define ALO_ENSO_BEATS       48
#define ALO_ENSO_FORMAT      1
#define ALO_ENSO_LEN         60
#define ALO_ENSO_MAX_TTL_MIN 1440
#define ALO_ENSO_STYLES      3

/**
 * The day as 48 half hours, from midnight on the watch's clock. Each beat is a tone and a level,
 * both 0 to 15: there is no room for words, names or counts.
 */
struct alo_enso {
  uint8_t style;
  uint8_t accent; /**< GColor8, as argb8. */
  uint32_t day;   /**< Local days since 1970-01-01. */
  uint16_t ttl_min;
  uint8_t beats[ALO_ENSO_BEATS]; /**< Tone in the high nibble, level in the low one. */
};

/** Types of the TLVs of a CONTEXT: type, 1; length, 1; value. */
enum alo_context_type {
  ALO_CONTEXT_BODY = 0x01,      /**< enum alo_body, 1 */
  ALO_CONTEXT_DOORSTEP = 0x02,  /**< enum alo_doorstep, 1 */
  ALO_CONTEXT_TITLE = 0x10,     /**< UTF-8 */
  ALO_CONTEXT_ARTIST = 0x11,    /**< UTF-8 */
  ALO_CONTEXT_ALBUM = 0x12,     /**< UTF-8 */
  ALO_CONTEXT_PLAYING = 0x13,   /**< 1 playing, 0 not; 1 */
  ALO_CONTEXT_UNDIVIDED = 0x20, /**< Notifications left alone, 1; seconds of speech, 2 */
  ALO_CONTEXT_ALARM = 0x21,     /**< Up after an alarm: times it rang, 1; minutes since, 2 */
  ALO_CONTEXT_WORKOUT = 0x22,   /**< enum alo_workout, 1; kind, 1; seconds, 4 */
  ALO_CONTEXT_CALL = 0x23,      /**< enum alo_call, 1; direction, 1 */
};

/** A walk of three minutes or more ended, and the light changed with it. */
enum alo_doorstep {
  ALO_DOORSTEP_DARKER = 1,   /**< Most likely in through a door. */
  ALO_DOORSTEP_BRIGHTER = 2, /**< Most likely out of one. */
};

enum alo_workout {
  ALO_WORKOUT_STARTED = 1,
  ALO_WORKOUT_PAUSED = 2,
  ALO_WORKOUT_RESUMED = 3,
  ALO_WORKOUT_ENDED = 4,
};

enum alo_workout_kind {
  ALO_WORKOUT_OPEN = 0,
  ALO_WORKOUT_WALK = 1,
  ALO_WORKOUT_RUN = 2,
};

enum alo_call {
  ALO_CALL_RINGING = 1,
  ALO_CALL_ANSWERED = 2,
  ALO_CALL_ENDED = 3,
  ALO_CALL_MISSED = 4,
  ALO_CALL_GONE = 5, /**< It stopped ringing. The phone did not say whether it was answered. */
};

enum alo_call_direction {
  ALO_CALL_INCOMING = 0,
  ALO_CALL_OUTGOING = 1,
};

/** Longest text of a TLV, which is what the music service keeps. */
#define ALO_CONTEXT_TEXT_MAX 63
/** Longest list of TLVs of one CONTEXT: a song. */
#define ALO_CONTEXT_TLV_MAX ((3 * (2 + ALO_CONTEXT_TEXT_MAX)) + 3)
#define ALO_CONTEXT_LEN     (8 + ALO_CONTEXT_TLV_MAX)

/** @brief Append a TLV. @return The new length, unchanged if it does not fit. */
size_t alo_wire_put_tlv(uint8_t *out, size_t size, size_t len, enum alo_context_type type,
                        const void *value, size_t value_len);

/** @brief What a body state is called on the wire: sleep is nobody's business. */
static inline enum alo_body alo_wire_body(enum alo_body body) {
  return (body == ALO_BODY_ASLEEP) ? ALO_BODY_STILL : body;
}

/** @brief The closest source that version 1 knows. */
uint8_t alo_wire_source_v1(uint8_t source);

/** OFF_THE_RECORD: minutes, 0 when the watch's own reason is over; source; reserved. */
#define ALO_OFF_THE_RECORD_LEN     4
#define ALO_OFF_THE_RECORD_MINUTES 15
#define ALO_WATCH_PAUSE_MINUTES    60
size_t alo_wire_put_off_the_record(uint8_t out[ALO_OFF_THE_RECORD_LEN], uint16_t minutes,
                                   enum alo_event_source source);

enum alo_line_page {
  ALO_LINE_NIGHTSTAND = 0,
  ALO_LINE_FIRST_LIGHT = 1,
  ALO_NUM_LINES,
};
#define ALO_LINE_MAX_LEN     80
#define ALO_LINE_MAX_TTL_MIN 1440

/** One calm line of text. */
struct alo_line {
  uint8_t page; /**< enum alo_line_page */
  uint16_t ttl_min;
  char text[ALO_LINE_MAX_LEN + 1]; /**< Empty to take the line away. */
};

/** @return false if the payload is malformed: nothing of it is then used. */
bool alo_wire_get_line(const uint8_t *data, size_t len, struct alo_line *line);

/** INFO: what the watch is, readable before pairing. */
struct alo_info {
  uint8_t board; /**< enum alo_board */
  uint8_t hw_platform;
  uint32_t features;
  uint8_t state;
  uint8_t os_version[3];
  char fw_version[32];
};
#define ALO_INFO_LEN 44

enum alo_board {
  ALO_BOARD_UNKNOWN = 0,
  ALO_BOARD_GABBRO = 1, /**< Pebble Round 2 */
  ALO_BOARD_EMERY = 2,  /**< Pebble Time 2 */
};

#define ALO_FEATURE_TOUCH   (1UL << 0)
#define ALO_FEATURE_MIC     (1UL << 1)
#define ALO_FEATURE_SPEAKER (1UL << 2)
#define ALO_FEATURE_HRM     (1UL << 3)
#define ALO_FEATURE_COLOR   (1UL << 4)
#define ALO_FEATURE_ROUND   (1UL << 5)
#define ALO_FEATURE_GLASS   (1UL << 6)  /**< Double tap and palm. */
#define ALO_FEATURE_MOTION  (1UL << 7)  /**< Body state, raise, drop and flick. */
#define ALO_FEATURE_KNOCK   (1UL << 8)  /**< Double knock on the case. */
#define ALO_FEATURE_LISTEN  (1UL << 9)  /**< Ambient on the watch's microphone. */
#define ALO_FEATURE_LIGHT   (1UL << 10) /**< Light sensor. */

#define ALO_INFO_PAIRED   (1U << 0)
#define ALO_INFO_CAN_PAIR (1U << 1)

/** Two bytes the watch puts after its Pebble service UUID while it can be discovered: "al". */
#define ALO_BEACON_MAGIC_0 0x61
#define ALO_BEACON_MAGIC_1 0x6C

/** Audio frames: stream, sequence number of the first one, how many. Each is a length and data. */
#define ALO_AUDIO_HEADER_LEN 7
void alo_wire_put_audio_header(uint8_t out[ALO_AUDIO_HEADER_LEN], uint16_t stream_id, uint32_t seq,
                               uint8_t count);

#define ALO_RESULT_LEN 6
/** @param counter Counter of the frame that is answered. */
size_t alo_wire_put_result(uint8_t out[ALO_RESULT_LEN], uint8_t opcode, enum alo_result result,
                           uint32_t counter);

/** @brief Build the AES-GCM nonce of a frame. Never repeats within a session. */
void alo_wire_nonce(uint8_t nonce[ALO_GCM_NONCE_LEN], enum alo_direction dir,
                    enum alo_channel channel, uint32_t counter);

/** @return Length of the frame, 0 if it does not fit. */
size_t alo_wire_put_clear(uint8_t *frame, size_t size, uint8_t version, uint8_t opcode,
                          const void *payload, size_t len);

/** @return false unless @p frame is a clear frame of a known version. */
bool alo_wire_get_clear(const uint8_t *frame, size_t len, uint8_t *version, uint8_t *opcode,
                        const uint8_t **payload, size_t *payload_len);

/** @brief Write the header of a sealed frame, which is also its additional data. */
void alo_wire_put_sealed_header(uint8_t frame[ALO_SEALED_HEADER_LEN], uint8_t version,
                                uint32_t counter);

/** @return false unless @p frame is long enough to be a sealed frame of @p version. */
bool alo_wire_get_sealed_header(const uint8_t *frame, size_t len, uint8_t version,
                                uint32_t *counter);

/** @param version Version of the session: 1 gets the shorter form. */
size_t alo_wire_put_status(uint8_t out[ALO_STATUS_LEN], uint8_t version,
                           const struct alo_status *status);
/** @param version Version of the session: 1 gets the shorter form. */
size_t alo_wire_put_record_state(uint8_t out[ALO_RECORD_STATE_LEN], uint8_t version,
                                 const struct alo_record_state *state);

#define ALO_EVENT_MAX_LEN 32
/** @return Length, 0 if @p event is not one. */
size_t alo_wire_put_event(uint8_t out[ALO_EVENT_MAX_LEN], uint8_t version,
                          const struct alo_event *event);

size_t alo_wire_put_info(uint8_t out[ALO_INFO_LEN], const struct alo_info *info);

/** @return false if the pattern is malformed or longer than the limits. */
bool alo_wire_get_haptic(const uint8_t *data, size_t len, uint8_t version,
                         struct alo_haptic *haptic);

/** @return false if the payload is malformed: nothing of it is then used. */
bool alo_wire_get_enso(const uint8_t *data, size_t len, struct alo_enso *enso);

static inline uint16_t alo_get_u16(const uint8_t *p) {
  return (uint16_t)(p[0] | (p[1] << 8));
}

static inline uint32_t alo_get_u32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/** @} */
