#pragma once

#include <stdint.h>

namespace network
{

void network_entry_point(void* p1, void* p2, void* p3);

void network_thread_init();

/* Read-only copy of one entry of the hub's node table (for diagnostics) */
struct NodeSnapshot
{
    bool     seen;            /* ever heard from this node */
    bool     online;
    int64_t  ms_since_seen;
    int16_t  temp_centi_c;
    uint8_t  outputs;
    bool     command_pending;
    uint8_t  node_type;
    uint8_t  fw_major;
    uint8_t  fw_minor;
};

/* Thread-safe; returns false for an out-of-range node ID */
bool get_node_snapshot(uint8_t node_id, NodeSnapshot& out);

}
