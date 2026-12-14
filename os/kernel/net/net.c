#include "novix.h"
#include "net.h"
#include "vfs.h"
#include "task.h"
#include "sched.h"
#include "spinlock.h"
#include "heap.h"
#include "lib.h"
#include "apic.h"
#include "timer.h"
#include "console.h"
#include "smp.h"

/*
 * v1.3.0 -- minimal IPv4/UDP over QEMU's e1000 (82540EM).
 *
 * Scope, honestly:
 *   - PCI config-space scan (CF8/CFC), e1000 MMIO (the 3-4 GiB boot map),
 *     one 8-entry TX ring and one 8-entry RX ring, polled by `netd`
 *     (no RX interrupt yet -- NAPI/interrupt split is v1.4 work).
 *   - ARP cache + request/reply, IPv4 (no fragmentation, no options),
 *     ICMP echo request/reply, UDP (checksum 0 on TX, ignored on RX).
 *   - UDP sockets are files: socket/bind/sendto/recvfrom syscalls install
 *     a `struct file` whose inode carries a `struct nsock`; dup2/fork/close
 *     ride the existing fd machinery.
 *   - No NIC -> net_init() reports honestly and the kernel boots unchanged;
 *     UDP loopback (dst == our IP) still works.
 *
 * Locking: one leaf `net_lock` protects the socket table, ARP cache, the
 * e1000 rings and the ping state. It is never held across task_sleep or
 * task_wake (the pipe.c discipline: collect a waiter under the lock,
 * release, then wake).
 */

/* ---------------- PCI config access ---------------- */

static uint32_t pci_cfg32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t off) {
    uint32_t addr = 0x80000000u | ((uint32_t)bus << 16) |
                    ((uint32_t)slot << 11) | ((uint32_t)func << 8) |
                    (off & 0xFCu);
    outl(0xCF8, addr);
    return inl(0xCFC);
}

static uint16_t pci_cfg16(uint8_t bus, uint8_t slot, uint8_t func, uint8_t off) {
    uint32_t v = pci_cfg32(bus, slot, func, off & ~3u);
    return (uint16_t)(v >> ((off & 2u) * 8));
}

static void pci_cfg_write16(uint8_t bus, uint8_t slot, uint8_t func,
                            uint8_t off, uint16_t val) {
    uint32_t addr = 0x80000000u | ((uint32_t)bus << 16) |
                    ((uint32_t)slot << 11) | ((uint32_t)func << 8) |
                    (off & 0xFCu);
    outl(0xCF8, addr);
    uint32_t old = inl(0xCFC);
    uint32_t shift = (off & 2u) * 8;
    old = (old & ~(0xFFFFu << shift)) | ((uint32_t)val << shift);
    outl(0xCFC, old);
}

/* ---------------- e1000 registers ---------------- */

#define E1000_CTRL   0x0000
#define E1000_STATUS 0x0008
#define E1000_ICR    0x00C0
#define E1000_IMS    0x00D0
#define E1000_RCTL   0x0100
#define E1000_TCTL   0x0400
#define E1000_RDBAL  0x2800
#define E1000_RDBAH  0x2804
#define E1000_RDLEN  0x2808
#define E1000_RDH    0x2810
#define E1000_RDT    0x2818
#define E1000_TDBAL  0x3800
#define E1000_TDBAH  0x3804
#define E1000_TDLEN  0x3808
#define E1000_TDH    0x3810
#define E1000_TDT    0x3818
#define E1000_MTA    0x5200
#define E1000_RAL    0x5400
#define E1000_RAH    0x5404

#define E1000_CTRL_SLU   (1u << 6)
#define E1000_CTRL_RST   (1u << 26)
/* STATUS: bit0 = FD (full duplex), bit1 = LU (link up) -- the datasheet
 * numbering; the v1.3.0 first cut read bit 2 and always saw "link down". */
#define E1000_STATUS_LU  (1u << 1)
#define E1000_RCTL_EN    (1u << 1)
#define E1000_RCTL_BAM   (1u << 15)
#define E1000_RCTL_SECRC (1u << 26)
#define E1000_TCTL_EN    (1u << 1)
#define E1000_TCTL_PSP   (1u << 3)

#define E1000_RING 8
#define E1000_BUFSZ 2048
#define E1000_TX_BUFSZ 1600

struct e1000_tx_desc {
    uint64_t addr;
    uint16_t len;
    uint8_t  cso;
    uint8_t  cmd;
    uint8_t  status;
    uint8_t  css;
    uint16_t special;
} __attribute__((packed));

struct e1000_rx_desc {
    uint64_t addr;
    uint16_t len;
    uint16_t csum;
    uint8_t  status;
    uint8_t  errors;
    uint16_t special;
} __attribute__((packed));

static volatile uint8_t *e1000_mmio;
static struct e1000_tx_desc *tx_ring;
static struct e1000_rx_desc *rx_ring;
static uint8_t *tx_buf[E1000_RING];
static uint8_t *rx_buf[E1000_RING];
static uint32_t tx_tail, rx_head;
static bool tx_busy[E1000_RING];
static bool nic_present, nic_link;
static uint8_t nic_mac[6];
static uint32_t nic_ip;

static inline uint32_t e1000_read(uint32_t reg) {
    return *(volatile uint32_t *)(e1000_mmio + reg);
}
static inline void e1000_write(uint32_t reg, uint32_t val) {
    *(volatile uint32_t *)(e1000_mmio + reg) = val;
}

/* ---------------- sockets ---------------- */

#define NET_RXQ 4

struct nsock {
    bool used;
    bool bound;
    uint16_t port;
    uint8_t rxq[NET_RXQ][NET_UDP_MAX];
    uint16_t rxlen[NET_RXQ];
    uint32_t rxip[NET_RXQ];
    uint16_t rxport[NET_RXQ];
    int head, tail;
    uint32_t peer_ip;
    uint16_t peer_port;
    struct task *waiter;
    struct inode ino;                 /* inode embedded: f_op/read/write */
};

static struct nsock socks[NET_MAX_SOCKS];
static spinlock_t net_lock = SPINLOCK_INIT;

/* ---------------- ARP / ping state ---------------- */

struct arp_entry {
    uint32_t ip;
    uint8_t mac[6];
    bool valid;
    uint64_t last_req;
};
static struct arp_entry arp_cache[4];

static uint16_t ping_id, ping_seq;
static volatile bool ping_done;            /* written by netd, read by waiter */
static volatile uint64_t ping_rtt_ticks;
static uint64_t ping_start;

/* ---------------- helpers ---------------- */

uint16_t net_checksum(const void *data, int len) {
    const uint8_t *p = data;
    uint32_t sum = 0;
    while (len > 1) {
        sum += ((uint16_t)p[0] << 8) | p[1];
        p += 2;
        len -= 2;
    }
    if (len) sum += (uint16_t)p[0] << 8;
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return (uint16_t)~sum;
}

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)v;
}
static uint16_t get16(const uint8_t *p) { return ((uint16_t)p[0] << 8) | p[1]; }
static uint32_t get32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

static bool mac_eq(const uint8_t *a, const uint8_t *b) {
    for (int i = 0; i < 6; i++) if (a[i] != b[i]) return false;
    return true;
}
static bool mac_broadcast(const uint8_t *a) {
    for (int i = 0; i < 6; i++) if (a[i] != 0xFF) return false;
    return true;
}

/* One interruptible waiting tick. Network waits run inside int 0x80, which
 * enters with IF=0, and a nested kyield() would keep restoring that flag --
 * the serial IRQ (Ctrl-C) and the LAPIC timer would then stay pending for
 * the whole wait (v1.3.0 bug: Ctrl-C could not kill a blocked ping). These
 * waits hold no spinlock, so re-enable interrupts: the timer keeps ticking,
 * IPIs arrive, and the input layer can signal the foreground job. */
static void net_wait_tick(void) {
    __asm__ volatile("sti");
    task_sleep_until(current_task(), timer_ticks() + 1);
    kyield();
}

/* ---------------- e1000 TX/RX ---------------- */

static int e1000_send(const uint8_t *frame, int len) {
    if (!nic_present || len <= 0 || len > E1000_TX_BUFSZ) return -1;
    uint32_t idx = tx_tail;
    struct e1000_tx_desc *d = &tx_ring[idx];
    if (tx_busy[idx]) {
        for (int spins = 0; spins < 1000; spins++) {
            if (d->status & 1) break;
            if (spins == 999) return -1;
            apic_udelay(10);
        }
        d->status = 0;
        tx_busy[idx] = false;
    }
    memcpy(tx_buf[idx], frame, len);
    d->addr = (uint64_t)(uintptr_t)tx_buf[idx];
    d->len = (uint16_t)len;
    d->cso = 0;
    d->cmd = 0x0B;                      /* EOP | IFCS | RS */
    d->status = 0;
    d->css = 0;
    d->special = 0;
    tx_busy[idx] = true;
    tx_tail = (idx + 1) % E1000_RING;
    e1000_write(E1000_TDT, tx_tail);
    return len;
}

static void net_input(const uint8_t *frame, int len);

static void e1000_poll(void) {
    if (!nic_present) return;
    for (int n = 0; n < E1000_RING; n++) {
        struct e1000_rx_desc *d = &rx_ring[rx_head];
        if (!(d->status & 1)) break;
        if (d->status & 2) {             /* EOP */
            int len = d->len;
            if (len > 0 && len <= E1000_BUFSZ) {
                uint8_t frame[E1000_TX_BUFSZ];
                if (len > (int)sizeof(frame)) len = (int)sizeof(frame);
                memcpy(frame, rx_buf[rx_head], len);
                d->status = 0;
                e1000_write(E1000_RDT, rx_head);
                rx_head = (rx_head + 1) % E1000_RING;
                net_input(frame, len);
                continue;
            }
        }
        d->status = 0;
        e1000_write(E1000_RDT, rx_head);
        rx_head = (rx_head + 1) % E1000_RING;
    }
}

/* ---------------- ARP ---------------- */

static struct arp_entry *arp_find(uint32_t ip) {
    for (int i = 0; i < 4; i++)
        if (arp_cache[i].valid && arp_cache[i].ip == ip) return &arp_cache[i];
    return NULL;
}

static void arp_update(uint32_t ip, const uint8_t *mac) {
    struct arp_entry *e = arp_find(ip);
    if (!e) {
        for (int i = 0; i < 4; i++)
            if (!arp_cache[i].valid) { e = &arp_cache[i]; break; }
    }
    if (!e) {
        /* replace the oldest request slot */
        e = &arp_cache[0];
        for (int i = 1; i < 4; i++)
            if (arp_cache[i].last_req < e->last_req) e = &arp_cache[i];
    }
    e->ip = ip;
    memcpy(e->mac, mac, 6);
    e->valid = true;
    e->last_req = timer_ticks();
}

static void arp_request_locked(uint32_t ip) {
    struct arp_entry *e = arp_find(ip);
    uint64_t now = timer_ticks();
    if (e && e->valid) return;
    /* rate-limit: one request per 10 ticks (100 ms) */
    for (int i = 0; i < 4; i++) {
        if (!arp_cache[i].valid && arp_cache[i].ip == ip &&
            now - arp_cache[i].last_req < 10)
            return;
    }
    uint8_t frame[14 + 28];
    memset(frame, 0xFF, 6);
    memcpy(frame + 6, nic_mac, 6);
    put16(frame + 12, 0x0806);
    put16(frame + 14, 1);               /* htype */
    put16(frame + 16, 0x0800);          /* ptype */
    frame[18] = 6; frame[19] = 4;
    put16(frame + 20, 1);               /* request */
    memcpy(frame + 22, nic_mac, 6);
    put32(frame + 28, nic_ip);
    memset(frame + 32, 0, 6);
    put32(frame + 38, ip);
    e1000_send(frame, sizeof(frame));
    for (int i = 0; i < 4; i++) {
        if (!arp_cache[i].valid && arp_cache[i].ip == ip) {
            arp_cache[i].last_req = now;
            return;
        }
    }
    for (int i = 0; i < 4; i++) {
        if (!arp_cache[i].valid) {
            arp_cache[i].ip = ip;
            arp_cache[i].last_req = now;
            return;
        }
    }
}

/* ---------------- IPv4 / UDP / ICMP TX ---------------- */

static int net_send_frame_mac_locked(const uint8_t *dst_mac, uint16_t ethertype,
                                     const uint8_t *payload, int len) {
    uint8_t frame[14 + 1500];
    if (len < 0 || len > 1500) return -1;
    memcpy(frame, dst_mac, 6);
    memcpy(frame + 6, nic_mac, 6);
    put16(frame + 12, ethertype);
    memcpy(frame + 14, payload, len);
    return e1000_send(frame, 14 + len) < 0 ? -1 : len;
}

static int net_send_ipv4_mac_locked(const uint8_t *dst_mac, uint32_t src_ip,
                                    uint32_t dst_ip, uint8_t proto,
                                    const uint8_t *payload, int len) {
    uint8_t pkt[20 + 1500];
    int total = 20 + len;
    if (len < 0 || total > (int)sizeof(pkt)) return -1;
    pkt[0] = 0x45;
    pkt[1] = 0;
    put16(pkt + 2, (uint16_t)total);
    put16(pkt + 4, (uint16_t)(timer_ticks() & 0xFFFF));
    put16(pkt + 6, 0x4000);             /* DF */
    pkt[8] = 64;
    pkt[9] = proto;
    put16(pkt + 10, 0);
    put32(pkt + 12, src_ip);
    put32(pkt + 16, dst_ip);
    put16(pkt + 10, net_checksum(pkt, 20));
    memcpy(pkt + 20, payload, len);
    return net_send_frame_mac_locked(dst_mac, 0x0800, pkt, total);
}

static int net_send_ipv4_locked(uint32_t dst_ip, uint8_t proto,
                                const uint8_t *payload, int len) {
    struct arp_entry *e = arp_find(dst_ip);
    if (!e) {
        arp_request_locked(dst_ip);
        return -2;                      /* ARP pending: caller retries */
    }
    return net_send_ipv4_mac_locked(e->mac, nic_ip, dst_ip, proto, payload, len);
}

/* Queue a datagram to a local socket. Returns the waiter to wake. */
static struct task *net_deliver_locked(uint16_t port, uint32_t src_ip,
                                       uint16_t src_port,
                                       const uint8_t *data, int len) {
    if (len > NET_UDP_MAX) len = NET_UDP_MAX;
    for (int i = 0; i < NET_MAX_SOCKS; i++) {
        struct nsock *s = &socks[i];
        if (!s->used || !s->bound || s->port != port) continue;
        int next = (s->tail + 1) % NET_RXQ;
        if (next == s->head) s->head = (s->head + 1) % NET_RXQ;  /* drop oldest */
        memcpy(s->rxq[s->tail], data, len);
        s->rxlen[s->tail] = (uint16_t)len;
        s->rxip[s->tail] = src_ip;
        s->rxport[s->tail] = src_port;
        s->tail = next;
        return s->waiter;
    }
    return NULL;
}

static int net_send_udp_locked(uint16_t src_port, uint32_t dst_ip,
                               uint16_t dst_port, const uint8_t *data, int len,
                               struct task **wake_out) {
    if (len < 0 || len > NET_UDP_MAX) return -1;
    if (dst_ip == nic_ip || dst_ip == NET_IP(127, 0, 0, 1)) {
        struct task *w = net_deliver_locked(dst_port, nic_ip, src_port, data, len);
        if (wake_out) *wake_out = w;
        return len;
    }
    uint8_t udp[8 + NET_UDP_MAX];
    put16(udp + 0, src_port);
    put16(udp + 2, dst_port);
    put16(udp + 4, (uint16_t)(8 + len));
    put16(udp + 6, 0);                  /* checksum 0 = not computed */
    memcpy(udp + 8, data, len);
    int r = net_send_ipv4_locked(dst_ip, 17, udp, 8 + len);
    if (r >= 0 && wake_out) *wake_out = NULL;
    return r;
}

/* ---------------- packet input ---------------- */

static void net_input(const uint8_t *frame, int len) {
    if (len < 14) return;
    if (!mac_eq(frame, nic_mac) && !mac_broadcast(frame)) return;
    uint16_t et = get16(frame + 12);
    const uint8_t *p = frame + 14;
    int plen = len - 14;

    irq_flags_t fl;
    spin_lock_irqsave(&net_lock, &fl);
    struct task *wake = NULL;

    if (et == 0x0806 && plen >= 28) {                 /* ARP */
        uint16_t op = get16(p + 6);
        uint32_t spa = get32(p + 14);
        uint32_t tpa = get32(p + 24);
        if (op == 1 && tpa == nic_ip) {               /* request for us */
            uint8_t rep[28];
            put16(rep + 0, 1); put16(rep + 2, 0x0800);
            rep[4] = 6; rep[5] = 4;
            put16(rep + 6, 2);
            memcpy(rep + 8, nic_mac, 6);
            put32(rep + 14, nic_ip);
            memcpy(rep + 18, p + 8, 6);               /* requester MAC */
            put32(rep + 24, spa);
            uint8_t dst[6];
            memcpy(dst, p + 8, 6);
            net_send_frame_mac_locked(dst, 0x0806, rep, 28);
        } else if (op == 2) {
            arp_update(spa, p + 8);
        }
    } else if (et == 0x0800 && plen >= 20) {          /* IPv4 */
        int ihl = (p[0] & 0x0F) * 4;
        int total = get16(p + 2);
        if ((p[0] >> 4) != 4 || ihl < 20 || total < ihl || total > plen) {
            spin_unlock_irqrestore(&net_lock, fl);
            return;
        }
        if (net_checksum(p, ihl) != 0) {
            spin_unlock_irqrestore(&net_lock, fl);
            return;
        }
        uint32_t src = get32(p + 12), dst = get32(p + 16);
        if (dst != nic_ip && dst != NET_IP(255, 255, 255, 255)) {
            spin_unlock_irqrestore(&net_lock, fl);
            return;
        }
        uint8_t proto = p[9];
        const uint8_t *payload = p + ihl;
        int paylen = total - ihl;

        if (proto == 1 && paylen >= 8) {              /* ICMP */
            uint8_t type = payload[0];
            if (type == 8) {                          /* echo request -> reply */
                uint8_t rep[8 + NET_UDP_MAX];
                int rlen = paylen > (int)sizeof(rep) ? (int)sizeof(rep) : paylen;
                memcpy(rep, payload, rlen);
                rep[0] = 0;
                put16(rep + 2, 0);
                put16(rep + 2, net_checksum(rep, rlen));
                uint8_t dmac[6];
                struct arp_entry *ae = arp_find(src);
                if (ae) memcpy(dmac, ae->mac, 6);
                else memcpy(dmac, frame + 6, 6);  /* reply to the sender */
                net_send_ipv4_mac_locked(dmac, nic_ip, src, 1, rep, rlen);
            } else if (type == 0 && paylen >= 8) {    /* echo reply */
                uint16_t id = get16(payload + 4), seq = get16(payload + 6);
                if (id == ping_id && seq == ping_seq && !ping_done) {
                    ping_rtt_ticks = timer_ticks() - ping_start;
                    ping_done = true;
                }
            }
        } else if (proto == 17 && paylen >= 8) {      /* UDP */
            uint16_t dport = get16(payload + 2);
            int ulen = get16(payload + 4);
            if (ulen >= 8 && ulen <= paylen) {
                wake = net_deliver_locked(dport, src, get16(payload + 0),
                                          payload + 8, ulen - 8);
            }
        }
    }
    spin_unlock_irqrestore(&net_lock, fl);
    if (wake && task_wake(wake)) smp_resched_others();
}

/* ---------------- netd ---------------- */

static void netd_main(void *arg) {
    (void)arg;
    for (;;) {
        e1000_poll();
        task_sleep_until(current_task(), timer_ticks() + 1);   /* 10 ms */
        kyield();       /* kernel threads need an explicit switch point */
    }
}

/* ---------------- socket file operations ---------------- */

static int sock_recv_common(struct nsock *s, void *buf, uint32_t len,
                            uint32_t *src_ip, uint16_t *src_port) {
    irq_flags_t fl;
    spin_lock_irqsave(&net_lock, &fl);
    if (s->head == s->tail) {
        s->waiter = current_task();
        spin_unlock_irqrestore(&net_lock, fl);
        net_wait_tick();                  /* kernel callers have no return point */
        return -2;                        /* ulib retries */
    }
    int n = s->rxlen[s->head];
    if (n > (int)len) n = (int)len;
    memcpy(buf, s->rxq[s->head], n);
    if (src_ip) *src_ip = s->rxip[s->head];
    if (src_port) *src_port = s->rxport[s->head];
    s->head = (s->head + 1) % NET_RXQ;
    s->waiter = NULL;
    spin_unlock_irqrestore(&net_lock, fl);
    return n;
}

static int sock_read(struct file *f, void *buf, uint32_t len) {
    struct nsock *s = f->inode->i_priv;
    return sock_recv_common(s, buf, len, NULL, NULL);
}

static int sock_write(struct file *f, const void *buf, uint32_t len) {
    struct nsock *s = f->inode->i_priv;
    if (!s || !s->peer_ip) return -1;
    irq_flags_t fl;
    spin_lock_irqsave(&net_lock, &fl);
    struct task *wake = NULL;
    int r = net_send_udp_locked(s->port, s->peer_ip, s->peer_port,
                                buf, (int)len, &wake);
    spin_unlock_irqrestore(&net_lock, fl);
    if (wake && task_wake(wake)) smp_resched_others();
    return r;
}

static void sock_close(struct file *f) {
    struct nsock *s = f->inode->i_priv;
    if (!s) return;
    irq_flags_t fl;
    spin_lock_irqsave(&net_lock, &fl);
    s->used = false;
    s->bound = false;
    s->head = s->tail = 0;
    s->waiter = NULL;
    spin_unlock_irqrestore(&net_lock, fl);
}

static const struct file_operations sock_fops = {
    .read = sock_read,
    .write = sock_write,
    .close = sock_close,
};

static struct nsock *sock_alloc_locked(void) {
    for (int i = 0; i < NET_MAX_SOCKS; i++)
        if (!socks[i].used) {
            struct nsock *s = &socks[i];
            memset(s, 0, sizeof(*s));
            s->used = true;
            s->ino.mode = S_IFCHR | 0666;
            s->ino.f_op = &sock_fops;
            s->ino.i_priv = s;
            return s;
        }
    return NULL;
}

/* ---------------- public/syscall API ---------------- */

bool net_present(void) { return nic_present; }
bool net_link_up(void) { return nic_link; }
const uint8_t *net_mac(void) { return nic_mac; }
uint32_t net_ip(void) { return nic_ip; }

void net_init(void) {
    memset(socks, 0, sizeof(socks));
    memset(arp_cache, 0, sizeof(arp_cache));
    nic_ip = NET_DEFAULT_IP;
    static const uint8_t dflt[6] = { 0x52, 0x54, 0x00, 0x12, 0x34, 0x56 };
    memcpy(nic_mac, dflt, 6);

    uint8_t bus = 0, slot = 0, func = 0;
    bool found = false;
    for (int b = 0; b < 256 && !found; b++) {
        for (int s = 0; s < 32 && !found; s++) {
            for (int f = 0; f < 8; f++) {
                uint32_t id = pci_cfg32((uint8_t)b, (uint8_t)s, (uint8_t)f, 0);
                if ((id & 0xFFFF) == 0xFFFF) continue;
                if ((id & 0xFFFF) == 0x8086 && (id >> 16) == 0x100E) {
                    bus = (uint8_t)b; slot = (uint8_t)s; func = (uint8_t)f;
                    found = true;
                    break;
                }
            }
        }
    }
    if (!found) {
        kprintf("net: no e1000 (PCI 8086:100e) -- network disabled\n");
        return;
    }

    uint32_t bar_raw = pci_cfg32(bus, slot, func, 0x10);
    if (bar_raw & 1u) {                /* I/O-space BAR: this driver wants MMIO */
        kprintf("net: e1000 BAR0 is I/O space -- network disabled\n");
        return;
    }
    uint32_t bar = bar_raw & ~0xFu;
    if (!bar) {
        kprintf("net: e1000 BAR0 missing -- network disabled\n");
        return;
    }
    uint16_t cmd = pci_cfg16(bus, slot, func, 0x04);
    pci_cfg_write16(bus, slot, func, 0x04, (uint16_t)(cmd | 0x0006)); /* MEM|MASTER */

    e1000_mmio = (volatile uint8_t *)(uintptr_t)bar;
    e1000_write(E1000_IMS, 0);
    e1000_write(E1000_ICR, 0xFFFFFFFFu);
    e1000_write(E1000_CTRL, e1000_read(E1000_CTRL) | E1000_CTRL_RST);
    apic_udelay(10000);
    for (int i = 0; i < 100 && (e1000_read(E1000_CTRL) & E1000_CTRL_RST); i++)
        apic_udelay(1000);

    uint32_t ral = e1000_read(E1000_RAL);
    uint32_t rah = e1000_read(E1000_RAH);
    uint8_t mac[6] = { (uint8_t)ral, (uint8_t)(ral >> 8), (uint8_t)(ral >> 16),
                       (uint8_t)(ral >> 24), (uint8_t)rah, (uint8_t)(rah >> 8) };
    bool zero = true, ff = true;
    for (int i = 0; i < 6; i++) { if (mac[i]) zero = false; if (mac[i] != 0xFF) ff = false; }
    if (!zero && !ff) memcpy(nic_mac, mac, 6);
    e1000_write(E1000_RAL, ((uint32_t)nic_mac[0]) | ((uint32_t)nic_mac[1] << 8) |
                            ((uint32_t)nic_mac[2] << 16) | ((uint32_t)nic_mac[3] << 24));
    e1000_write(E1000_RAH, ((uint32_t)nic_mac[4]) | ((uint32_t)nic_mac[5] << 8) |
                           0x80000000u);

    /* rings */
    tx_ring = kmalloc(sizeof(struct e1000_tx_desc) * E1000_RING);
    rx_ring = kmalloc(sizeof(struct e1000_rx_desc) * E1000_RING);
    if (!tx_ring || !rx_ring) {
        kprintf("net: e1000 ring allocation failed -- network disabled\n");
        return;
    }
    memset(tx_ring, 0, sizeof(struct e1000_tx_desc) * E1000_RING);
    memset(rx_ring, 0, sizeof(struct e1000_rx_desc) * E1000_RING);
    for (int i = 0; i < E1000_RING; i++) {
        tx_buf[i] = kmalloc(E1000_TX_BUFSZ);
        rx_buf[i] = kmalloc(E1000_BUFSZ);
        if (!tx_buf[i] || !rx_buf[i]) {
            kprintf("net: e1000 buffer allocation failed -- network disabled\n");
            return;
        }
        memset(tx_buf[i], 0, E1000_TX_BUFSZ);
        memset(rx_buf[i], 0, E1000_BUFSZ);
        rx_ring[i].addr = (uint64_t)(uintptr_t)rx_buf[i];
        rx_ring[i].status = 0;
    }
    for (int i = 0; i < 128; i++) e1000_write(E1000_MTA + i * 4, 0);

    e1000_write(E1000_TDBAL, (uint32_t)(uintptr_t)tx_ring);
    e1000_write(E1000_TDBAH, (uint32_t)((uint64_t)(uintptr_t)tx_ring >> 32));
    e1000_write(E1000_TDLEN, sizeof(struct e1000_tx_desc) * E1000_RING);
    e1000_write(E1000_TDH, 0);
    e1000_write(E1000_TDT, 0);

    e1000_write(E1000_RDBAL, (uint32_t)(uintptr_t)rx_ring);
    e1000_write(E1000_RDBAH, (uint32_t)((uint64_t)(uintptr_t)rx_ring >> 32));
    e1000_write(E1000_RDLEN, sizeof(struct e1000_rx_desc) * E1000_RING);
    e1000_write(E1000_RDH, 0);
    e1000_write(E1000_RDT, E1000_RING - 1);

    e1000_write(E1000_TCTL, E1000_TCTL_EN | E1000_TCTL_PSP |
                             (0x10u << 4) | (0x40u << 12));
    e1000_write(E1000_RCTL, E1000_RCTL_EN | E1000_RCTL_BAM | E1000_RCTL_SECRC);
    /* bring the link up explicitly (CTRL.SLU); the PHY then reports
     * STATUS.LU -- QEMU's user-net is always "connected" */
    e1000_write(E1000_CTRL, e1000_read(E1000_CTRL) | E1000_CTRL_SLU);

    tx_tail = 0;
    rx_head = 0;
    nic_present = true;
    for (int i = 0; i < 100 && !(e1000_read(E1000_STATUS) & E1000_STATUS_LU); i++)
        apic_udelay(1000);
    nic_link = (e1000_read(E1000_STATUS) & E1000_STATUS_LU) != 0;
    kprintf("net: e1000 at %08x, MAC %02x:%02x:%02x:%02x:%02x:%02x, link %s\n",
            bar, nic_mac[0], nic_mac[1], nic_mac[2], nic_mac[3], nic_mac[4],
            nic_mac[5], nic_link ? "up" : "down");
}

void net_start(void) {
    if (!nic_present) return;
    if (!task_create_kernel("netd", netd_main, NULL, 9))
        kprintf("net: failed to start netd\n");
}

long net_sys_socket(uint64_t domain, uint64_t type, uint64_t proto) {
    if (domain != 2 || type != 2 || proto != 0) return -1;   /* AF_INET/SOCK_DGRAM */
    irq_flags_t fl;
    spin_lock_irqsave(&net_lock, &fl);
    struct nsock *s = sock_alloc_locked();
    spin_unlock_irqrestore(&net_lock, fl);
    if (!s) return -1;
    struct file *f = kmalloc(sizeof(*f));
    if (!f) { s->used = false; return -1; }
    memset(f, 0, sizeof(*f));
    f->inode = &s->ino;
    f->flags = O_RDWR;
    f->f_count = 1;
    int fd = fd_alloc();
    if (fd < 0 || fd_install(fd, f) != 0) {
        kfree(f);
        s->used = false;
        return -1;
    }
    return fd;
}

long net_sys_bind(int fd, uint64_t port) {
    if (port == 0 || port > 65535) return -1;
    struct file *f = fd_get(fd);
    if (!f || f->inode->f_op != &sock_fops) return -1;
    struct nsock *s = f->inode->i_priv;
    irq_flags_t fl;
    spin_lock_irqsave(&net_lock, &fl);
    for (int i = 0; i < NET_MAX_SOCKS; i++)
        if (socks[i].used && socks[i].bound && socks[i].port == port &&
            &socks[i] != s) {
            spin_unlock_irqrestore(&net_lock, fl);
            return -1;
        }
    s->port = (uint16_t)port;
    s->bound = true;
    spin_unlock_irqrestore(&net_lock, fl);
    return 0;
}

long net_sys_sendto(int fd, const void *buf, uint64_t len,
                    uint64_t uaddr, uint64_t addrlen) {
    if (len > NET_UDP_MAX || addrlen < 8) return -1;
    struct file *f = fd_get(fd);
    if (!f || f->inode->f_op != &sock_fops) return -1;
    struct nsock *s = f->inode->i_priv;
    uint32_t dst_ip = *(const uint32_t *)(uintptr_t)uaddr;
    uint16_t dst_port = *(const uint16_t *)(uintptr_t)(uaddr + 4);
    if (dst_port == 0) return -1;
    irq_flags_t fl;
    spin_lock_irqsave(&net_lock, &fl);
    if (!s->bound) {
        for (uint16_t p = 49152; p < 65535; p++) {
            bool used = false;
            for (int i = 0; i < NET_MAX_SOCKS; i++)
                if (socks[i].used && socks[i].bound && socks[i].port == p) used = true;
            if (!used) { s->port = p; s->bound = true; break; }
        }
        if (!s->bound) { spin_unlock_irqrestore(&net_lock, fl); return -1; }
    }
    s->peer_ip = dst_ip;
    s->peer_port = dst_port;
    struct task *wake = NULL;
    int r = net_send_udp_locked(s->port, dst_ip, dst_port, buf, (int)len, &wake);
    spin_unlock_irqrestore(&net_lock, fl);
    if (wake && task_wake(wake)) smp_resched_others();
    return r;
}

long net_sys_recvfrom(int fd, void *buf, uint64_t len,
                      uint64_t uaddr, uint64_t uaddrlen) {
    if (len > NET_UDP_MAX) return -1;
    struct file *f = fd_get(fd);
    if (!f || f->inode->f_op != &sock_fops) return -1;
    struct nsock *s = f->inode->i_priv;
    uint32_t src_ip = 0;
    uint16_t src_port = 0;
    int n = sock_recv_common(s, buf, (uint32_t)len, &src_ip, &src_port);
    if (n >= 0 && uaddr && uaddrlen >= 8) {
        *(uint32_t *)(uintptr_t)uaddr = src_ip;
        *(uint16_t *)(uintptr_t)(uaddr + 4) = src_port;
        *(uint16_t *)(uintptr_t)(uaddr + 6) = 0;
    }
    return n;
}

long net_sys_ping(uint64_t ip, uint64_t timeout_ms) {
    uint32_t dst = (uint32_t)ip;
    /* loopback first: self-ping (and 127.0.0.1) never touches the wire,
     * so it keeps working on a NIC-less boot -- honest loopback semantics */
    if (dst == nic_ip || dst == NET_IP(127, 0, 0, 1)) return 0;
    if (!nic_present) return -1;
    uint64_t now = timer_ticks();
    irq_flags_t fl;
    spin_lock_irqsave(&net_lock, &fl);
    if (!arp_find(dst)) {
        arp_request_locked(dst);
        spin_unlock_irqrestore(&net_lock, fl);
        return -2;                        /* ARP pending: ulib retries */
    }
    ping_id = (uint16_t)(current_task() ? current_task()->pid : 1);
    ping_seq++;
    ping_done = false;
    ping_start = now;
    ping_rtt_ticks = 0;
    uint8_t req[8 + 32];
    memset(req, 0, sizeof(req));
    req[0] = 8;
    req[1] = 0;
    put16(req + 4, ping_id);
    put16(req + 6, ping_seq);
    for (int i = 0; i < 32; i++) req[8 + i] = (uint8_t)('a' + (i % 26));
    put16(req + 2, net_checksum(req, sizeof(req)));
    int r = net_send_ipv4_locked(dst, 1, req, sizeof(req));
    spin_unlock_irqrestore(&net_lock, fl);
    if (r < 0) return -1;
    uint64_t deadline = now + (timeout_ms + 9) / 10;
    while (!ping_done && timer_ticks() < deadline)
        net_wait_tick();                  /* IRQs on: netd polls, Ctrl-C works */
    if (!ping_done) return -1;
    return (long)(ping_rtt_ticks * 10);
}

/* ---------------- kernel self-tests ---------------- */

int net_selftest_udp(void) {
    irq_flags_t fl;
    spin_lock_irqsave(&net_lock, &fl);
    struct nsock *a = sock_alloc_locked();
    struct nsock *b = sock_alloc_locked();
    if (!a || !b) { spin_unlock_irqrestore(&net_lock, fl); return -1; }
    a->port = 7001; a->bound = true;
    b->port = 7002; b->bound = true;
    struct task *wake = NULL;
    static const uint8_t payload[8] = { 'u','d','p','-','l','o','o','p' };
    int r = net_send_udp_locked(b->port, nic_ip, a->port, payload, 8, &wake);
    spin_unlock_irqrestore(&net_lock, fl);
    if (r != 8) return -1;
    uint8_t out[NET_UDP_MAX];
    int n = sock_recv_common(a, out, sizeof(out), NULL, NULL);
    bool ok = (n == 8 && memcmp(out, "udp-loop", 8) == 0);
    spin_lock_irqsave(&net_lock, &fl);
    a->used = false; b->used = false;
    spin_unlock_irqrestore(&net_lock, fl);
    return ok ? 0 : -1;
}

int net_selftest_arp(void) {
    if (!nic_present) return 0;           /* no NIC: test skipped */
    for (int i = 0; i < 200; i++) {
        irq_flags_t fl;
        spin_lock_irqsave(&net_lock, &fl);
        bool ok = arp_find(NET_DEFAULT_GW) != NULL;
        if (!ok) arp_request_locked(NET_DEFAULT_GW);
        spin_unlock_irqrestore(&net_lock, fl);
        if (ok) return 0;
        net_wait_tick();                  /* kernel context: explicit switch */
    }
    return -1;
}

int net_selftest_icmp(void) {
    if (!nic_present) return 0;
    for (int i = 0; i < 100; i++) {
        long rtt = net_sys_ping(NET_DEFAULT_GW, 2000);
        if (rtt >= 0) return 0;
        if (rtt == -1) return -1;         /* sent, no reply: a real timeout */
        net_wait_tick();                  /* -2: ARP pending, wait one tick */
    }
    return -1;
}
