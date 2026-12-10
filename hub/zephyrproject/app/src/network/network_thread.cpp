#include <network_thread.hpp>

#include <events.hpp>
#include <van_proto.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/socket.h>
#include <zephyr/sys/byteorder.h>

#include <errno.h>
#include <string.h>

LOG_MODULE_REGISTER(van_net, LOG_LEVEL_INF);

K_THREAD_STACK_DEFINE(network_stack_area, 4096);
struct k_thread network_thread_data;

namespace
{
    constexpr int     POLL_TIMEOUT_MS   = 50;   /* also bounds UI->network command latency */
    constexpr int64_t RETRY_INTERVAL_MS = 200;
    constexpr int     MAX_SEND_TRIES    = 3;
    constexpr int64_t OFFLINE_TIMEOUT_MS =
        VAN_OFFLINE_MISSED_STATUS * VAN_STATUS_PERIOD_MS + VAN_STATUS_PERIOD_MS / 2;
    /* Bigger than any current message so newer nodes may append fields */
    constexpr size_t  RX_BUF_SIZE = 64;

    struct PendingCommand
    {
        bool     active;
        uint8_t  output;
        uint8_t  value;
        uint16_t seq;
        int      tries;
        int64_t  next_send_ms;
    };

    struct NodeState
    {
        bool     seen;
        bool     online;
        int64_t  last_seen_ms;
        int16_t  temp_centi_c;
        uint8_t  outputs;
        uint8_t  node_type;
        uint8_t  fw_major;
        uint8_t  fw_minor;
        PendingCommand pending;
    };

    /* Indexed by node ID; entry 0 (the hub) is unused */
    NodeState m_nodes[VAN_MAX_NODE_ID + 1];
    K_MUTEX_DEFINE(m_nodes_lock);

    int      m_sock = -1;
    uint16_t m_tx_seq = 0;

    bool valid_node_id(uint8_t id)
    {
        return id >= 1 && id <= VAN_MAX_NODE_ID;
    }

    net_sockaddr_in node_addr(uint8_t node_id)
    {
        net_sockaddr_in addr = {};
        addr.sin_family = NET_AF_INET;
        addr.sin_port = net_htons(VAN_PROTO_PORT);
        addr.sin_addr.s4_addr[0] = VAN_SUBNET_OCTET0;
        addr.sin_addr.s4_addr[1] = VAN_SUBNET_OCTET1;
        addr.sin_addr.s4_addr[2] = VAN_SUBNET_OCTET2;
        addr.sin_addr.s4_addr[3] = VAN_NODE_HOST_OCTET_BASE + node_id;
        return addr;
    }

    /* Caller holds m_nodes_lock */
    void notify_ui(uint8_t node_id)
    {
        const NodeState& n = m_nodes[node_id];
        NodeUpdate update = {
            .node_id = node_id,
            .online = n.online,
            .command_pending = n.pending.active,
            .temp_centi_c = n.temp_centi_c,
            .outputs = n.outputs,
        };

        if (k_msgq_put(&node_update_msgq, &update, K_NO_WAIT) != 0) {
            /* UI is behind; it will get the next snapshot for this node */
            LOG_WRN("UI update queue full, dropped update for node %u", node_id);
        }
        k_sem_give(&ui_wake_sem);
    }

    /* Builds header + payload and sends it to node_id. Returns the seq used. */
    uint16_t send_to_node(uint8_t node_id, uint8_t type, const void* payload, uint16_t payload_len)
    {
        uint8_t buf[sizeof(van_hdr_t) + 16];
        if (payload_len > sizeof(buf) - sizeof(van_hdr_t)) {
            LOG_ERR("payload too large (%u)", payload_len);
            return 0;
        }

        uint16_t seq = ++m_tx_seq;
        if (seq == 0) {
            seq = ++m_tx_seq;   /* 0 means "not an ack" in STATUS.ack_seq; never use it */
        }

        van_hdr_t hdr = {
            .magic = VAN_PROTO_MAGIC,
            .version = VAN_PROTO_VERSION,
            .type = type,
            .node_id = VAN_HUB_NODE_ID,
            .seq = sys_cpu_to_le16(seq),
            .len = sys_cpu_to_le16(payload_len),
        };
        memcpy(buf, &hdr, sizeof(hdr));
        if (payload_len > 0) {
            memcpy(buf + sizeof(hdr), payload, payload_len);
        }

        net_sockaddr_in dst = node_addr(node_id);
        ssize_t ret = zsock_sendto(m_sock, buf, sizeof(hdr) + payload_len, 0,
                                   reinterpret_cast<net_sockaddr*>(&dst), sizeof(dst));
        if (ret < 0) {
            LOG_WRN("send type 0x%02x to node %u failed: %d", type, node_id, errno);
        }
        return seq;
    }

    /* Caller holds m_nodes_lock */
    void mark_seen(uint8_t node_id, bool& changed)
    {
        NodeState& n = m_nodes[node_id];
        n.last_seen_ms = k_uptime_get();
        if (!n.seen) {
            n.seen = true;
            n.temp_centi_c = VAN_TEMP_INVALID;
        }
        if (!n.online) {
            n.online = true;
            changed = true;
            LOG_INF("node %u online", node_id);
        }
    }

    void handle_hello(uint8_t node_id, const uint8_t* payload, uint16_t len)
    {
        if (len < sizeof(van_hello_t)) {
            LOG_WRN("node %u: short HELLO (%u bytes)", node_id, len);
            return;
        }
        van_hello_t hello;
        memcpy(&hello, payload, sizeof(hello));

        k_mutex_lock(&m_nodes_lock, K_FOREVER);
        bool changed = false;
        mark_seen(node_id, changed);
        NodeState& n = m_nodes[node_id];
        n.node_type = hello.node_type;
        n.fw_major = hello.fw_major;
        n.fw_minor = hello.fw_minor;
        LOG_INF("node %u HELLO: type %u fw %u.%u, %u outputs", node_id,
                hello.node_type, hello.fw_major, hello.fw_minor, hello.num_outputs);
        send_to_node(node_id, VAN_MSG_HELLO_ACK, nullptr, 0);
        if (changed) {
            notify_ui(node_id);
        }
        k_mutex_unlock(&m_nodes_lock);
    }

    void handle_status(uint8_t node_id, const uint8_t* payload, uint16_t len)
    {
        if (len < sizeof(van_status_t)) {
            LOG_WRN("node %u: short STATUS (%u bytes)", node_id, len);
            return;
        }
        van_status_t status;
        memcpy(&status, payload, sizeof(status));
        const uint16_t ack_seq = sys_le16_to_cpu(status.ack_seq);
        const int16_t  temp = static_cast<int16_t>(sys_le16_to_cpu(status.temp_centi_c));

        k_mutex_lock(&m_nodes_lock, K_FOREVER);
        bool changed = false;
        mark_seen(node_id, changed);
        NodeState& n = m_nodes[node_id];

        if (n.temp_centi_c != temp || n.outputs != status.outputs) {
            n.temp_centi_c = temp;
            n.outputs = status.outputs;
            changed = true;
        }

        /* Confirmed by an explicit ack, or by the node reporting the requested state */
        PendingCommand& p = n.pending;
        if (p.active) {
            const bool reported_on = (status.outputs >> p.output) & 1u;
            if ((ack_seq != 0 && ack_seq == p.seq) || reported_on == (p.value != 0)) {
                LOG_INF("node %u confirmed output %u = %u", node_id, p.output, p.value);
                p.active = false;
                changed = true;
            }
        }

        if (changed) {
            notify_ui(node_id);
        }
        k_mutex_unlock(&m_nodes_lock);
    }

    void process_datagram(const uint8_t* buf, size_t n)
    {
        if (n < sizeof(van_hdr_t)) {
            LOG_WRN("runt datagram (%u bytes)", (unsigned)n);
            return;
        }
        van_hdr_t hdr;
        memcpy(&hdr, buf, sizeof(hdr));
        const uint16_t len = sys_le16_to_cpu(hdr.len);

        if (hdr.magic != VAN_PROTO_MAGIC || hdr.version != VAN_PROTO_VERSION) {
            LOG_WRN("bad magic/version 0x%02x/%u", hdr.magic, hdr.version);
            return;
        }
        if (sizeof(hdr) + len > n) {
            LOG_WRN("node %u: len %u exceeds datagram", hdr.node_id, len);
            return;
        }
        if (!valid_node_id(hdr.node_id)) {
            LOG_WRN("invalid node id %u", hdr.node_id);
            return;
        }

        const uint8_t* payload = buf + sizeof(hdr);
        switch (hdr.type) {
        case VAN_MSG_HELLO:
            handle_hello(hdr.node_id, payload, len);
            break;
        case VAN_MSG_STATUS:
            handle_status(hdr.node_id, payload, len);
            break;
        default:
            LOG_WRN("node %u: unexpected message type 0x%02x", hdr.node_id, hdr.type);
            break;
        }
    }

    void receive_all()
    {
        uint8_t buf[RX_BUF_SIZE];
        while (true) {
            ssize_t n = zsock_recvfrom(m_sock, buf, sizeof(buf), ZSOCK_MSG_DONTWAIT,
                                       nullptr, nullptr);
            if (n < 0) {
                if (errno != EAGAIN && errno != EWOULDBLOCK) {
                    LOG_WRN("recvfrom failed: %d", errno);
                }
                return;
            }
            process_datagram(buf, static_cast<size_t>(n));
        }
    }

    void accept_ui_commands()
    {
        LightCommand cmd;
        while (k_msgq_get(&light_cmd_msgq, &cmd, K_NO_WAIT) == 0) {
            if (!valid_node_id(cmd.node_id) || cmd.output >= 8) {
                LOG_WRN("ignoring command for node %u output %u", cmd.node_id, cmd.output);
                continue;
            }
            k_mutex_lock(&m_nodes_lock, K_FOREVER);
            PendingCommand& p = m_nodes[cmd.node_id].pending;
            /* A newer request replaces any in-flight one for the same node */
            p = PendingCommand{
                .active = true,
                .output = cmd.output,
                .value = cmd.value,
                .seq = 0,
                .tries = 0,
                .next_send_ms = 0,   /* send now */
            };
            LOG_INF("UI: node %u output %u -> %u", cmd.node_id, cmd.output, cmd.value);
            notify_ui(cmd.node_id);
            k_mutex_unlock(&m_nodes_lock);
        }
    }

    void service_pending_and_timeouts()
    {
        const int64_t now = k_uptime_get();

        k_mutex_lock(&m_nodes_lock, K_FOREVER);
        for (uint8_t id = 1; id <= VAN_MAX_NODE_ID; id++) {
            NodeState& n = m_nodes[id];
            PendingCommand& p = n.pending;

            if (p.active && now >= p.next_send_ms) {
                if (p.tries >= MAX_SEND_TRIES) {
                    LOG_WRN("node %u: SET_OUTPUT %u=%u not confirmed after %d tries",
                            id, p.output, p.value, MAX_SEND_TRIES);
                    p.active = false;
                    notify_ui(id);
                } else {
                    van_set_output_t set = { .output = p.output, .value = p.value };
                    p.seq = send_to_node(id, VAN_MSG_SET_OUTPUT, &set, sizeof(set));
                    p.tries++;
                    p.next_send_ms = now + RETRY_INTERVAL_MS;
                }
            }

            if (n.online && now - n.last_seen_ms > OFFLINE_TIMEOUT_MS) {
                LOG_WRN("node %u offline (no STATUS for %lld ms)", id, now - n.last_seen_ms);
                n.online = false;
                notify_ui(id);
            }
        }
        k_mutex_unlock(&m_nodes_lock);
    }

    bool open_socket()
    {
        m_sock = zsock_socket(NET_AF_INET, NET_SOCK_DGRAM, NET_IPPROTO_UDP);
        if (m_sock < 0) {
            LOG_ERR("socket() failed: %d", errno);
            return false;
        }

        net_sockaddr_in local = {};
        local.sin_family = NET_AF_INET;
        local.sin_port = net_htons(VAN_PROTO_PORT);
        local.sin_addr.s_addr = NET_INADDR_ANY;

        if (zsock_bind(m_sock, reinterpret_cast<net_sockaddr*>(&local), sizeof(local)) < 0) {
            LOG_ERR("bind(%u) failed: %d", VAN_PROTO_PORT, errno);
            zsock_close(m_sock);
            m_sock = -1;
            return false;
        }
        LOG_INF("listening on UDP port %u", VAN_PROTO_PORT);
        return true;
    }
}

bool network::get_node_snapshot(uint8_t node_id, NodeSnapshot& out)
{
    if (!valid_node_id(node_id)) {
        return false;
    }
    k_mutex_lock(&m_nodes_lock, K_FOREVER);
    const NodeState& n = m_nodes[node_id];
    out = NodeSnapshot{
        .seen = n.seen,
        .online = n.online,
        .ms_since_seen = n.seen ? k_uptime_get() - n.last_seen_ms : -1,
        .temp_centi_c = n.temp_centi_c,
        .outputs = n.outputs,
        .command_pending = n.pending.active,
        .node_type = n.node_type,
        .fw_major = n.fw_major,
        .fw_minor = n.fw_minor,
    };
    k_mutex_unlock(&m_nodes_lock);
    return true;
}

void network::network_entry_point(void* p1, void* p2, void* p3)
{
    for (auto& n : m_nodes) {
        n.temp_centi_c = VAN_TEMP_INVALID;
    }

    while (!open_socket()) {
        k_msleep(1000);
    }

    zsock_pollfd fds[1] = {};
    fds[0].fd = m_sock;
    fds[0].events = ZSOCK_POLLIN;

    while (true)
    {
        int ret = zsock_poll(fds, 1, POLL_TIMEOUT_MS);
        if (ret > 0 && (fds[0].revents & ZSOCK_POLLIN)) {
            receive_all();
        } else if (ret < 0) {
            LOG_WRN("poll failed: %d", errno);
            k_msleep(POLL_TIMEOUT_MS);
        }

        accept_ui_commands();
        service_pending_and_timeouts();
    }
}

void network::network_thread_init()
{
    k_thread_create(&network_thread_data, network_stack_area,
                    K_THREAD_STACK_SIZEOF(network_stack_area),
                    network_entry_point,
                    NULL, NULL, NULL,
                    6, 0, K_NO_WAIT);
}
