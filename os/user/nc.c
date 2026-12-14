#include "ulib.h"

/* nc (v1.3.0): the UDP face of the new stack.
 *
 *   nc                      loopback self-test: bind 7000, send to
 *                           127.0.0.1:7000, receive and compare the
 *                           payload -- proves socket/bind/sendto/recvfrom
 *                           round-trip without needing a live peer.
 *   nc <ip> <port> [text]   one-shot datagram; prints any reply that
 *                           arrives within 1.5 s (the peer is whatever
 *                           the network offers, so no reply is normal).
 */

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

static int parse_port(const char *s) {
    int v = 0;
    if (!*s) return -1;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') return -1;
        v = v * 10 + (*s - '0');
        if (v > 65535) return -1;
    }
    return v;
}

static void print_ip(unsigned int ip) {
    uprintf("%u.%u.%u.%u", (ip >> 24) & 0xFF, (ip >> 16) & 0xFF,
            (ip >> 8) & 0xFF, ip & 0xFF);
}

static int loopback_demo(void) {
    int fd = usocket(U_AF_INET, U_SOCK_DGRAM, 0);
    if (fd < 0) {
        uputs("nc: socket(2) failed\n");
        return 1;
    }
    if (ubind(fd, 7000) != 0) {
        uputs("nc: bind(2) 7000 failed\n");
        uclose(fd);
        return 1;
    }

    char msg[32];
    unsigned long n = 0;
    const char *pre = "novix-nc-";
    while (*pre) msg[n++] = *pre++;
    int pid = ugetpid();
    char tmp[12];
    int t = 0;
    do { tmp[t++] = (char)('0' + pid % 10); pid /= 10; } while (pid);
    while (t) msg[n++] = tmp[--t];
    msg[n] = 0;

    struct usockaddr dst;
    dst.addr = U_IP4(127, 0, 0, 1);
    dst.port = 7000;
    dst.pad = 0;
    int sent = usendto(fd, msg, (int)n, &dst);
    if (sent < 0) {
        uputs("nc: sendto(2) failed\n");
        uclose(fd);
        return 1;
    }
    uputs("nc: sent ");
    uprintf("%d bytes to 127.0.0.1:7000 ('%s')\n", sent, msg);

    char reply[128];
    struct usockaddr src;
    int r = urecvfrom_timeout(fd, reply, (int)sizeof(reply) - 1, &src, 1500);
    uclose(fd);
    if (r < 0) {
        uputs("nc: no loopback reply within 1500 ms\n");
        return 1;
    }
    reply[r] = 0;
    uputs("nc: reply from ");
    print_ip(src.addr);
    uprintf(":%u '%s'\n", src.port, reply);
    int same = r == sent;
    for (int i = 0; same && i < sent; i++) same = msg[i] == reply[i];
    if (!same) {
        uputs("nc: payload mismatch -- NC-ECHO-FAILED\n");
        return 1;
    }
    uputs("NC-ECHO-OK\n");
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) return loopback_demo();

    unsigned int ip;
    if (parse_ip(argv[1], &ip) != 0) {
        uputs("nc: bad address (expected a.b.c.d)\n");
        return 2;
    }
    int port = argc >= 3 ? parse_port(argv[2]) : -1;
    if (port <= 0) {
        uputs("nc: bad port\n");
        return 2;
    }
    const char *text = argc >= 4 ? argv[3] : "novix-nc";

    int fd = usocket(U_AF_INET, U_SOCK_DGRAM, 0);
    if (fd < 0) {
        uputs("nc: socket(2) failed\n");
        return 1;
    }
    struct usockaddr dst;
    dst.addr = ip;
    dst.port = (unsigned short)port;
    dst.pad = 0;
    int sent = usendto(fd, text, (int)ustrlen(text), &dst);
    if (sent < 0) {
        uputs("nc: sendto(2) failed (no NIC, or ARP never resolved)\n");
        uclose(fd);
        return 1;
    }
    uputs("nc: sent ");
    uprintf("%d bytes to ", sent);
    print_ip(ip);
    uprintf(":%d\n", port);

    char reply[128];
    struct usockaddr src;
    int r = urecvfrom_timeout(fd, reply, (int)sizeof(reply) - 1, &src, 1500);
    uclose(fd);
    if (r < 0) {
        uputs("nc: no reply within 1500 ms (one-shot UDP, that is normal)\n");
        return 0;
    }
    reply[r] = 0;
    uputs("nc: reply from ");
    print_ip(src.addr);
    uprintf(":%u '%s'\n", src.port, reply);
    return 0;
}
