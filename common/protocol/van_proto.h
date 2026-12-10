/*
 * van_proto.h - Camper-van hub <-> node protocol over UDP/IPv4 on 10BASE-T1S.
 *
 * Shared by the hub (Zephyr, C++) and the nodes (AVR128DB48, C/C++). Plain C so
 * both toolchains can include it.
 *
 * Wire format
 *   - Every datagram is a van_hdr_t followed by hdr.len bytes of payload.
 *   - Multi-byte fields are little-endian. Both the Cortex-M hub and the AVR
 *     nodes are little-endian, so the packed structs can be copied to/from the
 *     wire directly.
 *   - Receivers must ignore datagrams with the wrong magic or version, and must
 *     accept payloads LONGER than the struct they expect (newer senders may
 *     append fields); only shorter payloads are invalid.
 *
 * Addressing (node ID N comes from the node's EEPROM, 1..VAN_MAX_NODE_ID)
 *   - Hub:    192.168.10.1,          node ID 0, PLCA coordinator (PLCA ID 0)
 *   - Node N: 192.168.10.(10 + N),   PLCA ID N, MAC 02:00:00:00:01:N
 *   - Everyone listens on UDP port VAN_PROTO_PORT.
 *
 * Message flow
 *   - Node boots, sends HELLO to the hub every VAN_HELLO_RETRY_MS until it
 *     receives HELLO_ACK.
 *   - Node sends STATUS every VAN_STATUS_PERIOD_MS (this is also the heartbeat;
 *     the hub marks a node offline after VAN_OFFLINE_MISSED_STATUS misses).
 *   - Hub sends SET_OUTPUT; node applies it and immediately replies with STATUS
 *     where ack_seq = the SET_OUTPUT's seq. SET_OUTPUT is idempotent (absolute
 *     value, not a toggle), so the hub may resend it safely.
 */
#ifndef VAN_PROTO_H
#define VAN_PROTO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#define VAN_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#else
#define VAN_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#endif

/* ---- Constants --------------------------------------------------------- */

#define VAN_PROTO_PORT            47000u
#define VAN_PROTO_MAGIC           0x56u     /* 'V' */
#define VAN_PROTO_VERSION         1u

#define VAN_HUB_NODE_ID           0u
#define VAN_MAX_NODE_ID           7u        /* PLCA node count is 8 (IDs 0..7) */

/* IPv4 addressing: 192.168.10.x */
#define VAN_SUBNET_OCTET0         192u
#define VAN_SUBNET_OCTET1         168u
#define VAN_SUBNET_OCTET2         10u
#define VAN_HUB_HOST_OCTET        1u
#define VAN_NODE_HOST_OCTET_BASE  10u       /* node N is .(10 + N) */

/* Timing */
#define VAN_STATUS_PERIOD_MS      1000u
#define VAN_OFFLINE_MISSED_STATUS 3u
#define VAN_HELLO_RETRY_MS        1000u

/* STATUS.temp_centi_c value when the node has no valid temperature */
#define VAN_TEMP_INVALID          INT16_MIN

/* ---- Message types ----------------------------------------------------- */

enum van_msg_type {
    VAN_MSG_HELLO      = 0x01,  /* node -> hub, payload van_hello_t      */
    VAN_MSG_HELLO_ACK  = 0x02,  /* hub -> node, no payload               */
    VAN_MSG_STATUS     = 0x10,  /* node -> hub, payload van_status_t     */
    VAN_MSG_SET_OUTPUT = 0x20,  /* hub -> node, payload van_set_output_t */
};

enum van_node_type {
    VAN_NODE_TYPE_UNKNOWN    = 0,
    VAN_NODE_TYPE_LIGHT_TEMP = 1,   /* demo node: light outputs + temperature */
};

/* ---- Structures -------------------------------------------------------- */

typedef struct __attribute__((packed)) {
    uint8_t  magic;      /* VAN_PROTO_MAGIC */
    uint8_t  version;    /* VAN_PROTO_VERSION */
    uint8_t  type;       /* enum van_msg_type */
    uint8_t  node_id;    /* sender's node ID (VAN_HUB_NODE_ID for the hub) */
    uint16_t seq;        /* per-sender counter, incremented for every message */
    uint16_t len;        /* payload length in bytes, after this header */
} van_hdr_t;

typedef struct __attribute__((packed)) {
    uint8_t node_type;   /* enum van_node_type */
    uint8_t fw_major;
    uint8_t fw_minor;
    uint8_t num_outputs; /* number of controllable outputs (lights) */
} van_hello_t;

typedef struct __attribute__((packed)) {
    uint16_t ack_seq;      /* seq of the SET_OUTPUT this answers, 0 if periodic */
    int16_t  temp_centi_c; /* 2350 = 23.50 C; VAN_TEMP_INVALID if no reading */
    uint8_t  outputs;      /* bitmask: bit n set = output n is on */
    uint8_t  flags;        /* reserved, send 0 */
} van_status_t;

typedef struct __attribute__((packed)) {
    uint8_t output;      /* output index (0-based) */
    uint8_t value;       /* 0 = off, 1 = on (1..255 reserved for PWM later) */
} van_set_output_t;

VAN_STATIC_ASSERT(sizeof(van_hdr_t) == 8, "van_hdr_t must be 8 bytes");
VAN_STATIC_ASSERT(sizeof(van_hello_t) == 4, "van_hello_t must be 4 bytes");
VAN_STATIC_ASSERT(sizeof(van_status_t) == 6, "van_status_t must be 6 bytes");
VAN_STATIC_ASSERT(sizeof(van_set_output_t) == 2, "van_set_output_t must be 2 bytes");

/* Largest datagram defined by this version of the protocol */
#define VAN_MAX_DATAGRAM (sizeof(van_hdr_t) + 16u)

#ifdef __cplusplus
}
#endif

#endif /* VAN_PROTO_H */
