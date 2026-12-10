/*
 * 'van' shell command: bench-test the hub's protocol handling without node
 * hardware. 'van fake ...' builds real van_proto.h datagrams and sends them to
 * the hub's own UDP port, so they travel the same path as packets from a real
 * node: socket -> network thread -> node table -> UI queue -> display.
 *
 * Enabled by CONFIG_VAN_TEST_SHELL. Not for the production build.
 */
#include <network_thread.hpp>

#include <events.hpp>
#include <van_proto.h>

#include <zephyr/kernel.h>
#include <zephyr/net/socket.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/byteorder.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace
{
    uint16_t m_fake_seq[VAN_MAX_NODE_ID + 1];

    bool parse_node_id(const struct shell* sh, const char* arg, uint8_t& id)
    {
        char* end;
        long v = strtol(arg, &end, 10);
        if (*end != '\0' || v < 1 || v > static_cast<long>(VAN_MAX_NODE_ID)) {
            shell_error(sh, "node id must be 1..%u", VAN_MAX_NODE_ID);
            return false;
        }
        id = static_cast<uint8_t>(v);
        return true;
    }

    bool parse_on_off(const struct shell* sh, const char* arg, uint8_t& value)
    {
        if (strcmp(arg, "on") == 0 || strcmp(arg, "1") == 0) {
            value = 1;
        } else if (strcmp(arg, "off") == 0 || strcmp(arg, "0") == 0) {
            value = 0;
        } else {
            shell_error(sh, "expected on|off, got '%s'", arg);
            return false;
        }
        return true;
    }

    /* "23.5" -> 2350, "-4.25" -> -425, "21" -> 2100 (no float formatting needed) */
    bool parse_temp_centi(const struct shell* sh, const char* arg, int16_t& out)
    {
        const char* p = arg;
        bool negative = false;
        if (*p == '-') {
            negative = true;
            p++;
        }
        if (*p < '0' || *p > '9') {
            shell_error(sh, "bad temperature '%s'", arg);
            return false;
        }

        char* end;
        long whole = strtol(p, &end, 10);
        long frac = 0;
        if (*end == '.') {
            const char* f = end + 1;
            int digits = 0;
            while (*f >= '0' && *f <= '9' && digits < 2) {
                frac = frac * 10 + (*f - '0');
                f++;
                digits++;
            }
            if (digits == 1) {
                frac *= 10;
            }
            end = const_cast<char*>(f);
        }
        if (*end != '\0') {
            shell_error(sh, "bad temperature '%s' (use e.g. 23.5, max 2 decimals)", arg);
            return false;
        }

        long centi = whole * 100 + frac;
        if (negative) {
            centi = -centi;
        }
        if (centi <= INT16_MIN || centi > INT16_MAX) {
            shell_error(sh, "temperature out of range");
            return false;
        }
        out = static_cast<int16_t>(centi);
        return true;
    }

    /* Send a datagram "from" node_id to the hub's own address */
    int send_fake(const struct shell* sh, uint8_t node_id, uint8_t type,
                  const void* payload, uint16_t payload_len)
    {
        uint8_t buf[sizeof(van_hdr_t) + 16];

        van_hdr_t hdr = {
            .magic = VAN_PROTO_MAGIC,
            .version = VAN_PROTO_VERSION,
            .type = type,
            .node_id = node_id,
            .seq = sys_cpu_to_le16(++m_fake_seq[node_id]),
            .len = sys_cpu_to_le16(payload_len),
        };
        memcpy(buf, &hdr, sizeof(hdr));
        memcpy(buf + sizeof(hdr), payload, payload_len);

        int sock = zsock_socket(NET_AF_INET, NET_SOCK_DGRAM, NET_IPPROTO_UDP);
        if (sock < 0) {
            shell_error(sh, "socket() failed: %d", errno);
            return -errno;
        }

        net_sockaddr_in hub = {};
        hub.sin_family = NET_AF_INET;
        hub.sin_port = net_htons(VAN_PROTO_PORT);
        hub.sin_addr.s4_addr[0] = VAN_SUBNET_OCTET0;
        hub.sin_addr.s4_addr[1] = VAN_SUBNET_OCTET1;
        hub.sin_addr.s4_addr[2] = VAN_SUBNET_OCTET2;
        hub.sin_addr.s4_addr[3] = VAN_HUB_HOST_OCTET;

        ssize_t ret = zsock_sendto(sock, buf, sizeof(hdr) + payload_len, 0,
                                   reinterpret_cast<net_sockaddr*>(&hub), sizeof(hub));
        int err = errno;
        zsock_close(sock);

        if (ret < 0) {
            shell_error(sh, "sendto failed: %d", err);
            return -err;
        }
        shell_print(sh, "sent fake type 0x%02x from node %u (seq %u, %u bytes)",
                    type, node_id, m_fake_seq[node_id], (unsigned)ret);
        return 0;
    }

    /* van fake hello <id> */
    int cmd_fake_hello(const struct shell* sh, size_t argc, char** argv)
    {
        uint8_t id;
        if (!parse_node_id(sh, argv[1], id)) {
            return -EINVAL;
        }
        van_hello_t hello = {
            .node_type = VAN_NODE_TYPE_LIGHT_TEMP,
            .fw_major = 0,
            .fw_minor = 1,
            .num_outputs = 1,
        };
        return send_fake(sh, id, VAN_MSG_HELLO, &hello, sizeof(hello));
    }

    /* van fake status <id> <temp> <on|off> [ack_seq] */
    int cmd_fake_status(const struct shell* sh, size_t argc, char** argv)
    {
        uint8_t id;
        int16_t temp;
        uint8_t light;
        if (!parse_node_id(sh, argv[1], id) ||
            !parse_temp_centi(sh, argv[2], temp) ||
            !parse_on_off(sh, argv[3], light)) {
            return -EINVAL;
        }
        uint16_t ack_seq = 0;
        if (argc > 4) {
            ack_seq = static_cast<uint16_t>(strtoul(argv[4], nullptr, 10));
        }

        van_status_t status = {
            .ack_seq = sys_cpu_to_le16(ack_seq),
            .temp_centi_c = static_cast<int16_t>(sys_cpu_to_le16(static_cast<uint16_t>(temp))),
            .outputs = light,
            .flags = 0,
        };
        return send_fake(sh, id, VAN_MSG_STATUS, &status, sizeof(status));
    }

    /* van set <id> <on|off>: same as pressing the node's light button */
    int cmd_set(const struct shell* sh, size_t argc, char** argv)
    {
        uint8_t id;
        uint8_t value;
        if (!parse_node_id(sh, argv[1], id) || !parse_on_off(sh, argv[2], value)) {
            return -EINVAL;
        }
        LightCommand cmd = { .node_id = id, .output = 0, .value = value };
        if (k_msgq_put(&light_cmd_msgq, &cmd, K_NO_WAIT) != 0) {
            shell_error(sh, "command queue full");
            return -EBUSY;
        }
        shell_print(sh, "queued: node %u light %s", id, value ? "on" : "off");
        return 0;
    }

    /* van nodes */
    int cmd_nodes(const struct shell* sh, size_t argc, char** argv)
    {
        shell_print(sh, "id  state    last seen  temp C    outputs  pending  type  fw");
        for (uint8_t id = 1; id <= VAN_MAX_NODE_ID; id++) {
            network::NodeSnapshot s;
            if (!network::get_node_snapshot(id, s) || !s.seen) {
                continue;
            }

            char temp[12];
            if (s.temp_centi_c == VAN_TEMP_INVALID) {
                strcpy(temp, "--");
            } else {
                int t = s.temp_centi_c;
                snprintf(temp, sizeof(temp), "%s%d.%02d", t < 0 ? "-" : "",
                         abs(t) / 100, abs(t) % 100);
            }

            shell_print(sh, "%-3u %-8s %7lld ms  %-8s  0x%02x     %-7s  %-4u  %u.%u",
                        id, s.online ? "online" : "offline", (long long)s.ms_since_seen, temp,
                        s.outputs, s.command_pending ? "yes" : "no",
                        s.node_type, s.fw_major, s.fw_minor);
        }
        return 0;
    }
}

SHELL_STATIC_SUBCMD_SET_CREATE(sub_van_fake,
    SHELL_CMD_ARG(hello, NULL, "Fake HELLO: van fake hello <id>", cmd_fake_hello, 2, 0),
    SHELL_CMD_ARG(status, NULL,
                  "Fake STATUS: van fake status <id> <temp> <on|off> [ack_seq]",
                  cmd_fake_status, 4, 1),
    SHELL_SUBCMD_SET_END
);

SHELL_STATIC_SUBCMD_SET_CREATE(sub_van,
    SHELL_CMD(fake, &sub_van_fake, "Inject fake node packets into the hub", NULL),
    SHELL_CMD_ARG(set, NULL, "Request a light change: van set <id> <on|off>", cmd_set, 3, 0),
    SHELL_CMD_ARG(nodes, NULL, "Show the hub's node table", cmd_nodes, 1, 0),
    SHELL_SUBCMD_SET_END
);

SHELL_CMD_REGISTER(van, &sub_van, "Camper-van protocol test commands", NULL);
