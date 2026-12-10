#pragma once

#include <zephyr/kernel.h>
#include <stdint.h>

/* Wakes the display thread: given by the EVE touch ISR and by the network thread */
extern struct k_sem ui_wake_sem;

/*
 * Network -> UI: full snapshot of one node, sent whenever anything about it changes.
 * Only the display thread may touch LVGL, so the network thread never calls into it.
 */
struct NodeUpdate
{
    uint8_t node_id;
    bool    online;
    bool    command_pending;  /* a SET_OUTPUT is in flight, not yet confirmed */
    int16_t temp_centi_c;     /* VAN_TEMP_INVALID if no reading yet */
    uint8_t outputs;          /* bit n = output n is on (as reported by the node) */
};

/* UI -> network: request to set one output on one node */
struct LightCommand
{
    uint8_t node_id;
    uint8_t output;
    uint8_t value;            /* 0 = off, 1 = on */
};

extern struct k_msgq node_update_msgq;
extern struct k_msgq light_cmd_msgq;
