#ifndef NET_H
#define NET_H

#include <stdint.h>
#include <stdbool.h>

/* v1.3.0 minimal IPv4/UDP stack over QEMU's e1000.
 *
 * Teaching scope: Ethernet II + ARP + IPv4 (no fragmentation) + ICMP echo
 * + UDP. The NIC is polled by the `netd` kernel thread (no RX interrupt
 * yet; the interrupt/NAPI split is v1.4 work), so the stack never runs in
 * interrupt context. Devices are optional: if PCI finds no e1000 the
 * kernel boots exactly as before, and UDP loopback still works. */

#define NET_IP(a, b, c, d) \
    (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | \
     ((uint32_t)(c) << 8) | (uint32_t)(d))

#define NET_DEFAULT_IP    NET_IP(10, 0, 2, 15)   /* QEMU user-net guest */
#define NET_DEFAULT_GW    NET_IP(10, 0, 2, 2)    /* slirp gateway */
#define NET_DEFAULT_MASK  NET_IP(255, 255, 255, 0)
#define NET_UDP_MAX       512                    /* payload per datagram */
#define NET_MAX_SOCKS     8

/* boot-time probe (after driver_bus_init) and daemon start (after sched_init) */
void net_init(void);
void net_start(void);

bool net_present(void);
bool net_link_up(void);
const uint8_t *net_mac(void);
uint32_t net_ip(void);

/* syscall entry points -- callers validate user pointers first */
long net_sys_socket(uint64_t domain, uint64_t type, uint64_t proto);
long net_sys_bind(int fd, uint64_t port);
long net_sys_sendto(int fd, const void *buf, uint64_t len,
                    uint64_t uaddr, uint64_t addrlen);
long net_sys_recvfrom(int fd, void *buf, uint64_t len,
                      uint64_t uaddr, uint64_t uaddrlen);
long net_sys_ping(uint64_t ip, uint64_t timeout_ms);

/* kernel self-test hooks (ktest) */
uint16_t net_checksum(const void *data, int len);
int net_selftest_udp(void);
int net_selftest_arp(void);
int net_selftest_icmp(void);

#endif /* NET_H */
