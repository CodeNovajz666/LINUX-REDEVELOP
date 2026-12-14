#include "ulib.h"

/* ping (v1.3.0): ICMP echo through SYS_PING. The kernel builds the echo
 * request, waits for the matching reply and returns the RTT in
 * milliseconds (the chip's tick is 10 ms, so the granularity is honest).
 * Default target is the QEMU user-net gateway. */

static int parse_ip(const char *s, unsigned int *out) {
    unsigned int ip = 0;
    int part = 0, digits = 0, octets = 0;
    for (;; s++) {
        if (*s >= '0' && *s <= '9') {
            part = part * 10 + (*s - '0');
            if (part > 255 || ++digits > 3) return -1;
        } else if (*s == '.' || *s == 0) {
            if (digits == 0) return -1;
            ip = (ip << 8) | (unsigned int)part;
            part = 0;
            digits = 0;
            octets++;
            if (*s == 0) break;
        } else {
            return -1;
        }
    }
    if (octets != 4) return -1;
    *out = ip;
    return 0;
}

static int parse_int(const char *s) {
    int v = 0;
    if (!*s) return -1;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') return -1;
        v = v * 10 + (*s - '0');
        if (v > 1000) return -1;
    }
    return v;
}

static void print_ip(unsigned int ip) {
    uprintf("%u.%u.%u.%u", (ip >> 24) & 0xFF, (ip >> 16) & 0xFF,
            (ip >> 8) & 0xFF, ip & 0xFF);
}

int main(int argc, char **argv) {
    unsigned int ip = U_IP4(10, 0, 2, 2);       /* QEMU slirp gateway */
    int count = 3;

    if (argc >= 2 && parse_ip(argv[1], &ip) != 0) {
        uputs("ping: bad address (expected a.b.c.d)\n");
        return 2;
    }
    if (argc >= 3) {
        count = parse_int(argv[2]);
        if (count < 1) count = 1;
        if (count > 10) {
            count = 10;
            uputs("ping: count capped at 10\n");
        }
    }

    uputs("PING ");
    print_ip(ip);
    uprintf(": 40 data bytes\n");

    int received = 0;
    for (int seq = 1; seq <= count; seq++) {
        int rtt = uping(ip, 1000);
        if (rtt < 0) {
            uprintf("ping: seq=%d timeout\n", seq);
        } else {
            received++;
            uputs("40 bytes from ");
            print_ip(ip);
            uprintf(": seq=%d time=%d ms\n", seq, rtt);
        }
        if (seq < count) usleep(200);
    }

    uputs("--- ");
    print_ip(ip);
    uputs(" ping statistics ---\n");
    uprintf("%d packets transmitted, %d received, %d%% loss\n",
            count, received, (count - received) * 100 / count);
    if (received == 0)
        uputs("ping: no reply (no NIC, or the host/user-net refused ICMP)\n");
    return received > 0 ? 0 : 1;
}
