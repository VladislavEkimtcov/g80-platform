/*
 * g80emu_can.c — Linux 2.6.37.6.10.8.DHAVN.7.65-1.1 kernel module that gives the emulated head unit
 * the SocketCAN netdev `can0` its micomspi SPI driver creates on the car (docs/41 §9, SHIMS.md R14).
 *
 * One module, two roles:
 *   1. a vcan-style CAN netdev named can0 (alloc_candev/register_candev from the built-in can-dev,
 *      ARPHRD_CAN). IFF_ECHO is NOT set, so the CAN core loops every sent frame back to the other
 *      local sockets itself (CAN_RAW_LOOPBACK semantics, which DHAVN_QCANController asks for);
 *      ndo_start_xmit only forwards the frame to the host.
 *   2. a driver for its own QEMU 16550 pci-serial (1b36:0002) at 0000:02:0a.0, carrying an ASCII
 *      line protocol to the host (emulator/can_sim.py):
 *          guest -> host   T <id-hex> <dlc> <data-hex>\n   per frame transmitted on can0
 *          host  -> guest  R <id-hex> <dlc> <data-hex>\n   received: netif_rx() onto can0
 *      id: 3 hex digits = 11-bit, 8 hex digits (or a value > 0x7FF) = 29-bit; data: 2*dlc hex
 *      digits (spaces allowed on input), omitted when dlc is 0, "R" for a remote frame.
 *
 * Built freestanding on the Mac like g80emu_gps.c (build.sh). Every struct offset below was read
 * from the guest kernel's own code (vmlinux disassembly, names from System.map):
 *   net_device: name +0x000, state +0x048, features +0x064, stats +0x070, netdev_ops +0x0d0,
 *               flags +0x0dc, mtu +0x0ec, type +0x0f0, rtnl_link_ops +0x304, priv +0x340
 *               (can_setup, register_candev, alloc_candev, __dev_open, can_restart)
 *   can_priv (at +0x340): bittiming.bitrate +0x358, bittiming.tq +0x360, state +0x380
 *               (alloc_candev, open_candev, can_changelink)
 *   net_device_ops: ndo_open +0x08, ndo_stop +0x0c, ndo_start_xmit +0x10 (__dev_open, dev_hard_start_xmit)
 *   sk_buff: len +0x50, pkt_type = byte +0x65 & 7, data +0x98 (skb_pull, can_put_echo_skb)
 *   pci_dev: bus +0x08, devfn +0x1c, dev +0x60, irq +0x118, BAR0 start +0x11c; pci_bus.number +0x4c
 *               (pci_get_slot, pci_read; dev/irq/BAR0 as in g80emu_gps.c)
 */
#include <stdint.h>

#define NULL ((void *)0)

/* 16550A registers and bits */
#define UART_RX   0
#define UART_TX   0
#define UART_DLL  0
#define UART_DLM  1
#define UART_IER  1
#define UART_IIR  2
#define UART_FCR  2
#define UART_LCR  3
#define UART_MCR  4
#define UART_LSR  5
#define UART_MSR  6

#define UART_IER_RDI   0x01
#define UART_IER_THRI  0x02
#define UART_IER_RLSI  0x04
#define UART_IIR_NO_INT 0x01
#define UART_FCR_ENABLE_FIFO 0x01
#define UART_FCR_CLEAR_RCVR  0x02
#define UART_FCR_CLEAR_XMIT  0x04
#define UART_LCR_WLEN8 0x03
#define UART_LCR_DLAB  0x80
#define UART_MCR_DTR   0x01
#define UART_MCR_RTS   0x02
#define UART_MCR_OUT2  0x08
#define UART_LSR_DR    0x01
#define UART_LSR_THRE  0x20

#define IRQF_SHARED 0x00000080
#define IRQ_NONE    0
#define IRQ_HANDLED 1
#define PCI_ANY_ID  (~0U)
#define ENODEV 19
#define ENOMEM 12

/* SocketCAN */
#define CAN_EFF_FLAG 0x80000000U
#define CAN_RTR_FLAG 0x40000000U
#define CAN_ERR_FLAG 0x20000000U
#define CAN_SFF_MASK 0x000007FFU
#define CAN_EFF_MASK 0x1FFFFFFFU
#define IFF_UP       0x1
#define PACKET_LOOPBACK 5
#define CAN_STATE_ERROR_ACTIVE 0
#define CAN_STATE_STOPPED      4

struct can_frame {
    uint32_t can_id;
    uint8_t  can_dlc;
    uint8_t  pad[3];
    uint8_t  data[8];
};

/* net_device / can_priv / sk_buff / pci_dev offsets (see the header comment) */
#define ND_U32(d, off)        (*(uint32_t *)((char *)(d) + (off)))
#define ND_NAME(d)            ((const char *)(d))
#define ND_STATS_RX_PACKETS   0x070
#define ND_STATS_TX_PACKETS   0x074
#define ND_STATS_RX_BYTES     0x078
#define ND_STATS_TX_BYTES     0x07c
#define ND_STATS_RX_ERRORS    0x080
#define ND_STATS_TX_ERRORS    0x084
#define ND_STATS_RX_DROPPED   0x088
#define ND_STATS_TX_DROPPED   0x08c
#define ND_NETDEV_OPS(d)      (*(const void **)((char *)(d) + 0x0d0))
#define ND_FLAGS(d)           ND_U32(d, 0x0dc)
#define ND_TYPE(d)            (*(uint16_t *)((char *)(d) + 0x0f0))
#define CANPRIV_BITRATE(d)    ND_U32(d, 0x358)
#define CANPRIV_TQ(d)         ND_U32(d, 0x360)
#define CANPRIV_STATE(d)      ND_U32(d, 0x380)
#define CANPRIV_SIZE          0xa0        /* sizeof(struct can_priv) = 0x9c (echo_skb ends at +0x3dc) */
#define ARPHRD_CAN            280

#define SKB_LEN(s)            (*(uint32_t *)((char *)(s) + 0x50))
#define SKB_PKT_TYPE(s)       (*((uint8_t *)(s) + 0x65) & 7)
#define SKB_DATA(s)           (*(uint8_t **)((char *)(s) + 0x98))

#define PDEV_BUSNR(pdev)      (*(uint8_t *)((char *)(*(void **)((char *)(pdev) + 0x08)) + 0x4c))
#define PDEV_DEVFN(pdev)      (*(uint32_t *)((char *)(pdev) + 0x1c))
#define PDEV_DEV(pdev)        ((void *)((char *)(pdev) + 0x60))
#define PDEV_IRQ(pdev)        (*(unsigned int *)((char *)(pdev) + 0x118))
#define PDEV_BAR0_START(pdev) (*(unsigned long *)((char *)(pdev) + 0x11c))

#define CAN_UART_BUS   2
#define CAN_UART_DEVFN ((0x0a << 3) | 0)      /* 02:0a.0 (GPS owns 02:09.0) */

/* Kernel exports (all in __ksymtab of 2.6.37.6.10.8.DHAVN.7.65-1.1; CONFIG_MODVERSIONS is off) */
extern int printk(const char *fmt, ...);
extern void *alloc_candev(int sizeof_priv, unsigned int echo_skb_max);
extern void free_candev(void *dev);
extern int register_candev(void *dev);
extern void unregister_candev(void *dev);
extern int open_candev(void *dev);
extern void close_candev(void *dev);
extern void *alloc_can_skb(void *dev, struct can_frame **cf);
extern int netif_rx(void *skb);
extern void consume_skb(void *skb);
extern void kfree_skb(void *skb);
extern int __pci_register_driver(void *drv, void *owner, const char *mod_name);
extern void pci_unregister_driver(void *drv);
extern int pci_enable_device(void *pdev);
extern void pci_disable_device(void *pdev);
extern int pci_request_regions(void *pdev, const char *res_name);
extern void pci_release_regions(void *pdev);
extern void *ioport_map(unsigned long port, unsigned int nr);
extern void ioport_unmap(void *addr);
extern unsigned int ioread8(void *addr);
extern void iowrite8(uint8_t val, void *addr);
extern void dev_set_drvdata(void *dev, void *data);
extern int request_threaded_irq(unsigned int irq, void *handler, void *thread_fn,
                                unsigned long flags, const char *name, void *dev);
extern void free_irq(unsigned int irq, void *dev_id);
extern unsigned long _raw_spin_lock_irqsave(void *lock);
extern void _raw_spin_unlock_irqrestore(void *lock, unsigned long flags);

struct module_stub {                 /* struct module, as in g80emu_gps.c */
    uint8_t pad0[0x0c];
    char    name[60];
    uint8_t pad1[0xbc - (0x0c + 60)];
    int   (*init)(void);
    uint8_t pad2[0x124 - (0xbc + 4)];
    void  (*exit)(void);
    uint8_t pad3[0x134 - (0x124 + 4)];
};
extern struct module_stub __this_module;

struct g80_pci_device_id {
    uint32_t vendor, device, subvendor, subdevice, class_id, class_mask;
    unsigned long driver_data;
};

struct g80_pci_driver {
    void       *node_next;
    void       *node_prev;
    const char *name;
    const struct g80_pci_device_id *id_table;
    int       (*probe)(void *pdev, const struct g80_pci_device_id *id);
    void      (*remove)(void *pdev);
    uint8_t     pad[128 - 24];
};

/* ------------------------------------------------------------------ state */
#define TXRING 8192                      /* power of two */
#define RXLINE 128

static struct {
    uint32_t lock;                       /* raw spinlock: 0 = unlocked */
    void    *ndev;                       /* can0 */
    void    *pdev;                       /* 02:0a.0 once probed */
    void    *io;
    unsigned int irq;
    int      irq_requested;
    uint8_t  ier;
    uint8_t  tx[TXRING];
    unsigned int tx_head, tx_tail;       /* head = write, tail = read */
    char     rx[RXLINE];
    unsigned int rx_len;
    int      rx_overflow;
} g;

static inline uint8_t reg_in(int reg) { return (uint8_t)ioread8((char *)g.io + reg); }
static inline void reg_out(int reg, uint8_t v) { iowrite8(v, (char *)g.io + reg); }

/* ------------------------------------------------------------------ UART transmit (lock held) */
static void uart_push(void) {
    if (!g.io) { g.tx_tail = g.tx_head; return; }
    if (reg_in(UART_LSR) & UART_LSR_THRE) {
        int n = 16;                      /* FIFO depth */
        while (n-- > 0 && g.tx_tail != g.tx_head) {
            reg_out(UART_TX, g.tx[g.tx_tail]);
            g.tx_tail = (g.tx_tail + 1) & (TXRING - 1);
        }
    }
    uint8_t want = (g.tx_tail != g.tx_head) ? (g.ier | UART_IER_THRI) : (g.ier & (uint8_t)~UART_IER_THRI);
    if (want != g.ier) { g.ier = want; reg_out(UART_IER, g.ier); }
}

static const char HEXD[] = "0123456789ABCDEF";

/* Queue "T <id> <dlc> <data>\n"; returns 0 when the ring has no room (frame dropped). */
static int queue_frame_line(const struct can_frame *cf) {
    char line[48];
    unsigned int n = 0, i;
    uint32_t id = cf->can_id;
    unsigned int dlc = cf->can_dlc > 8 ? 8 : cf->can_dlc;
    line[n++] = 'T'; line[n++] = ' ';
    if (id & CAN_EFF_FLAG) {
        uint32_t v = id & CAN_EFF_MASK;
        for (i = 0; i < 8; i++) line[n++] = HEXD[(v >> (28 - 4 * i)) & 0xf];
    } else {
        uint32_t v = id & CAN_SFF_MASK;
        for (i = 0; i < 3; i++) line[n++] = HEXD[(v >> (8 - 4 * i)) & 0xf];
    }
    line[n++] = ' ';
    line[n++] = (char)('0' + dlc);
    if (id & CAN_RTR_FLAG) {
        line[n++] = ' '; line[n++] = 'R';
    } else if (dlc) {
        line[n++] = ' ';
        for (i = 0; i < dlc; i++) { line[n++] = HEXD[cf->data[i] >> 4]; line[n++] = HEXD[cf->data[i] & 0xf]; }
    }
    line[n++] = '\n';
    unsigned int used = (g.tx_head - g.tx_tail) & (TXRING - 1);
    if (TXRING - 1 - used < n) return 0;
    for (i = 0; i < n; i++) { g.tx[g.tx_head] = (uint8_t)line[i]; g.tx_head = (g.tx_head + 1) & (TXRING - 1); }
    return 1;
}

/* ------------------------------------------------------------------ can0 netdev ops */
static int can0_xmit(void *skb, void *dev) {
    if (SKB_LEN(skb) != sizeof(struct can_frame)) {        /* can_dropped_invalid_skb() */
        kfree_skb(skb);
        ND_U32(dev, ND_STATS_TX_DROPPED)++;
        return 0;                                          /* NETDEV_TX_OK */
    }
    struct can_frame *cf = (struct can_frame *)SKB_DATA(skb);
    unsigned int dlc = cf->can_dlc > 8 ? 8 : cf->can_dlc;
    unsigned long flags = _raw_spin_lock_irqsave(&g.lock);
    int ok = g.io ? queue_frame_line(cf) : 1;              /* no UART: nothing to forward */
    if (ok) uart_push();
    _raw_spin_unlock_irqrestore(&g.lock, flags);
    if (ok) {
        ND_U32(dev, ND_STATS_TX_PACKETS)++;
        ND_U32(dev, ND_STATS_TX_BYTES) += dlc;
        if (SKB_PKT_TYPE(skb) == PACKET_LOOPBACK) {        /* the core already echoed it (vcan, echo=0) */
            ND_U32(dev, ND_STATS_RX_PACKETS)++;
            ND_U32(dev, ND_STATS_RX_BYTES) += dlc;
        }
    } else {
        ND_U32(dev, ND_STATS_TX_DROPPED)++;
    }
    consume_skb(skb);
    return 0;
}

static int can0_open(void *dev) {
    int rc = open_candev(dev);           /* needs a bit-timing: preset to 1 Mbit/s at init */
    if (rc) return rc;
    CANPRIV_STATE(dev) = CAN_STATE_ERROR_ACTIVE;
    return 0;
}

static int can0_stop(void *dev) {
    close_candev(dev);
    CANPRIV_STATE(dev) = CAN_STATE_STOPPED;
    return 0;
}

/* struct net_device_ops: every other hook stays NULL (as vcan, which only has ndo_start_xmit) */
static const void *can0_ops[64] = {
    [2] = (const void *)can0_open,       /* ndo_open       +0x08 */
    [3] = (const void *)can0_stop,       /* ndo_stop       +0x0c */
    [4] = (const void *)can0_xmit,       /* ndo_start_xmit +0x10 */
};

/* ------------------------------------------------------------------ host -> guest lines */
static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void rx_line(char *s, unsigned int n) {     /* lock held, IRQ context */
    unsigned int i = 0, idlen = 0;
    uint32_t id = 0, dlc = 0;
    int rtr = 0, v;
    struct can_frame *cf;
    uint8_t data[8] = {0};
    unsigned int nd = 0, half = 0;

    while (i < n && s[i] == ' ') i++;
    if (i >= n || s[i] != 'R') return;              /* only R lines; anything else ignored */
    i++;
    while (i < n && s[i] == ' ') i++;
    while (i < n && (v = hexval(s[i])) >= 0) { id = (id << 4) | (uint32_t)v; idlen++; i++; }
    if (!idlen || idlen > 8) return;
    while (i < n && s[i] == ' ') i++;
    if (i >= n || (v = hexval(s[i])) < 0 || v > 8) return;
    dlc = (uint32_t)v; i++;
    while (i < n) {
        if (s[i] == 'R' || s[i] == 'r') { rtr = 1; break; }
        if ((v = hexval(s[i])) >= 0 && nd < 8) {
            if (!half) data[nd] = (uint8_t)(v << 4); else data[nd++] |= (uint8_t)v;
            half ^= 1;
        }
        i++;
    }
    if (idlen > 3 || id > CAN_SFF_MASK) id = (id & CAN_EFF_MASK) | CAN_EFF_FLAG;
    if (rtr) id |= CAN_RTR_FLAG;

    void *dev = g.ndev;
    if (!dev) return;
    if (!(ND_FLAGS(dev) & IFF_UP)) {                  /* a down controller receives nothing */
        ND_U32(dev, ND_STATS_RX_DROPPED)++;
        return;
    }
    void *skb = alloc_can_skb(dev, &cf);
    if (!skb) { ND_U32(dev, ND_STATS_RX_DROPPED)++; return; }
    cf->can_id = id;
    cf->can_dlc = (uint8_t)dlc;
    for (i = 0; i < 8; i++) cf->data[i] = rtr ? 0 : data[i];
    netif_rx(skb);
    ND_U32(dev, ND_STATS_RX_PACKETS)++;
    ND_U32(dev, ND_STATS_RX_BYTES) += dlc;
}

static int can_uart_irq(int irq, void *dev_id) {
    (void)irq; (void)dev_id;
    if (!g.io) return IRQ_NONE;
    unsigned long flags = _raw_spin_lock_irqsave(&g.lock);
    int handled = 0, pass;
    for (pass = 0; pass < 64; pass++) {
        uint8_t iir = reg_in(UART_IIR);
        if (iir & UART_IIR_NO_INT) break;
        handled = 1;
        uint8_t lsr = reg_in(UART_LSR);
        int budget = 256;
        while ((lsr & UART_LSR_DR) && budget-- > 0) {
            char c = (char)reg_in(UART_RX);
            if (c == '\n' || c == '\r') {
                if (!g.rx_overflow && g.rx_len) rx_line(g.rx, g.rx_len);
                g.rx_len = 0; g.rx_overflow = 0;
            } else if (g.rx_len < RXLINE) {
                g.rx[g.rx_len++] = c;
            } else {
                g.rx_overflow = 1;                   /* drop the whole over-long line */
            }
            lsr = reg_in(UART_LSR);
        }
        if (lsr & UART_LSR_THRE) uart_push();
        (void)reg_in(UART_MSR);
    }
    _raw_spin_unlock_irqrestore(&g.lock, flags);
    return handled ? IRQ_HANDLED : IRQ_NONE;
}

/* ------------------------------------------------------------------ PCI UART at 02:0a.0 */
static const struct g80_pci_device_id can_pci_ids[] = {
    { 0x1b36U, 0x0002U, PCI_ANY_ID, PCI_ANY_ID, 0U, 0U, 0UL },   /* QEMU pci-serial */
    { 0U, 0U, 0U, 0U, 0U, 0U, 0UL }
};

static int can_pci_probe(void *pdev, const struct g80_pci_device_id *id) {
    (void)id;
    /* The ID matches every QEMU pci-serial (MICOM, GPS): take only our slot. */
    if (PDEV_BUSNR(pdev) != CAN_UART_BUS || PDEV_DEVFN(pdev) != CAN_UART_DEVFN) return -ENODEV;
    if (g.pdev) return -ENODEV;
    int rc = pci_enable_device(pdev);
    if (rc < 0) return rc;
    rc = pci_request_regions(pdev, "g80emu_can");
    if (rc < 0) { pci_disable_device(pdev); return rc; }
    unsigned long iobase = PDEV_BAR0_START(pdev);
    void *io = iobase ? ioport_map(iobase, 8) : NULL;
    if (!io) { pci_release_regions(pdev); pci_disable_device(pdev); return -ENODEV; }

    unsigned long flags = _raw_spin_lock_irqsave(&g.lock);
    g.io = io;
    g.irq = PDEV_IRQ(pdev);
    g.ier = 0;
    g.tx_head = g.tx_tail = 0;
    g.rx_len = 0; g.rx_overflow = 0;
    reg_out(UART_IER, 0);
    reg_out(UART_LCR, UART_LCR_WLEN8 | UART_LCR_DLAB);
    reg_out(UART_DLL, 1);                            /* 115200 (QEMU ignores the rate) */
    reg_out(UART_DLM, 0);
    reg_out(UART_LCR, UART_LCR_WLEN8);               /* 8N1 */
    reg_out(UART_FCR, UART_FCR_ENABLE_FIFO | UART_FCR_CLEAR_RCVR | UART_FCR_CLEAR_XMIT);
    reg_out(UART_FCR, UART_FCR_ENABLE_FIFO);
    reg_out(UART_MCR, UART_MCR_DTR | UART_MCR_RTS | UART_MCR_OUT2);
    (void)reg_in(UART_LSR); (void)reg_in(UART_RX); (void)reg_in(UART_IIR); (void)reg_in(UART_MSR);
    _raw_spin_unlock_irqrestore(&g.lock, flags);

    rc = request_threaded_irq(g.irq, (void *)can_uart_irq, NULL, IRQF_SHARED, "g80emu_can", &g);
    if (rc < 0) {
        printk("<3>g80emu_can: request_irq %u failed: %d\n", g.irq, rc);
        g.io = NULL;
        ioport_unmap(io); pci_release_regions(pdev); pci_disable_device(pdev);
        return rc;
    }
    g.irq_requested = 1;
    flags = _raw_spin_lock_irqsave(&g.lock);
    g.ier = UART_IER_RDI;
    reg_out(UART_IER, g.ier);
    _raw_spin_unlock_irqrestore(&g.lock, flags);
    g.pdev = pdev;
    dev_set_drvdata(PDEV_DEV(pdev), &g);
    printk("<6>g80emu_can: host link on 0000:02:0a.0 (I/O 0x%lx irq %u)\n", iobase, g.irq);
    return 0;
}

static void can_pci_remove(void *pdev) {
    if (pdev != g.pdev) return;
    unsigned long flags = _raw_spin_lock_irqsave(&g.lock);
    g.ier = 0;
    reg_out(UART_IER, 0);
    reg_out(UART_MCR, 0);
    _raw_spin_unlock_irqrestore(&g.lock, flags);
    if (g.irq_requested) { free_irq(g.irq, &g); g.irq_requested = 0; }
    flags = _raw_spin_lock_irqsave(&g.lock);
    void *io = g.io;
    g.io = NULL;
    _raw_spin_unlock_irqrestore(&g.lock, flags);
    if (io) ioport_unmap(io);
    pci_release_regions(pdev);
    pci_disable_device(pdev);
    g.pdev = NULL;
}

static struct g80_pci_driver can_pci_drv = {
    .name     = "g80emu_can",
    .id_table = can_pci_ids,
    .probe    = can_pci_probe,
    .remove   = can_pci_remove,
};

/* ------------------------------------------------------------------ module */
int init_module(void) {
    void *dev = alloc_candev(CANPRIV_SIZE, 0);      /* "can%d" -> can0; can_setup: ARPHRD_CAN, IFF_NOARP */
    if (!dev) return -ENOMEM;
    ND_NETDEV_OPS(dev) = can0_ops;
    /* MM-CAN runs at 1 Mbit/s (rc.local sets it again). A preset bit-timing keeps a plain
     * `ifconfig can0 up` working; open_candev() refuses a device without one. */
    CANPRIV_BITRATE(dev) = 1000000;
    int rc = register_candev(dev);
    if (rc) {
        printk("<3>g80emu_can: register_candev failed: %d\n", rc);
        free_candev(dev);
        return rc;
    }
    g.ndev = dev;
    printk("<6>g80emu_can: registered %s (type %u, loopback by the CAN core)\n", ND_NAME(dev), ND_TYPE(dev));
    rc = __pci_register_driver(&can_pci_drv, &__this_module, "g80emu_can");
    if (rc < 0) {
        g.ndev = NULL;
        unregister_candev(dev);
        free_candev(dev);
        return rc;
    }
    if (!g.pdev) printk("<6>g80emu_can: 0000:02:0a.0 not bound yet (echo it to .../drivers/g80emu_can/bind)\n");
    return 0;
}

void cleanup_module(void) {
    pci_unregister_driver(&can_pci_drv);
    if (g.ndev) {
        void *dev = g.ndev;
        g.ndev = NULL;
        unregister_candev(dev);
        free_candev(dev);
    }
}

__attribute__((section(".gnu.linkonce.this_module"), used, aligned(32)))
struct module_stub __this_module = {
    .name = "g80emu_can",
    .init = init_module,
    .exit = cleanup_module,
};

__attribute__((section(".modinfo"), used))
static const char modinfo_str[] =
    "license=GPL\0"
    "description=G80 emulator can0 (loopback CAN netdev) bridged to the host over QEMU pci-serial 02:0a.0\0"
    "vermagic=2.6.37.6.10.8.DHAVN.7.65-1.1 SMP mod_unload ATOM \0";
