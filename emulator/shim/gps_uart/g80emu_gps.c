/*
 * g80emu_gps.c — Linux 2.6.37.6.10.8.DHAVN.7.65-1.1 kernel module binding QEMU's
 * second 16550A pci-serial (0x1b36:0x0002 at 02:09.0) as /dev/ttyPCH1 on the
 * kernel's pch_uart_driver so DHAVN_GPSset, AppGPS, and AppNavi read real kernel
 * UART traffic backed by host gps_sim.py (SHIMS.md).
 */
#include <stdint.h>

#define NULL ((void *)0)

/* 16550A register offsets and bits */
#define UART_RX   0
#define UART_TX   0
#define UART_IER  1
#define UART_IIR  2
#define UART_FCR  2
#define UART_LCR  3
#define UART_MCR  4
#define UART_LSR  5
#define UART_MSR  6
#define UART_DLL  0
#define UART_DLM  1

#define UART_IER_RDI   0x01
#define UART_IER_THRI  0x02
#define UART_IER_RLSI  0x04

#define UART_IIR_NO_INT 0x01
#define UART_IIR_ID     0x0e
#define UART_IIR_RLSI   0x06
#define UART_IIR_RDI    0x04
#define UART_IIR_CTI    0x0c
#define UART_IIR_THRI   0x02

#define UART_FCR_ENABLE_FIFO 0x01
#define UART_FCR_CLEAR_RCVR  0x02
#define UART_FCR_CLEAR_XMIT  0x04
#define UART_FCR_T_TRIG_08   0x80

#define UART_LCR_WLEN5 0x00
#define UART_LCR_WLEN6 0x01
#define UART_LCR_WLEN7 0x02
#define UART_LCR_WLEN8 0x03
#define UART_LCR_STOP  0x04
#define UART_LCR_PARITY 0x08
#define UART_LCR_EPAR  0x10
#define UART_LCR_SPAR  0x20
#define UART_LCR_SBC   0x40
#define UART_LCR_DLAB  0x80

#define UART_MCR_DTR  0x01
#define UART_MCR_RTS  0x02
#define UART_MCR_OUT2 0x08
#define UART_MCR_LOOP 0x10

#define UART_LSR_DR   0x01
#define UART_LSR_OE   0x02
#define UART_LSR_PE   0x04
#define UART_LSR_FE   0x08
#define UART_LSR_BI   0x10
#define UART_LSR_THRE 0x20
#define UART_LSR_TEMT 0x40

#define TIOCM_DTR  0x002
#define TIOCM_RTS  0x004
#define TIOCM_CTS  0x020
#define TIOCM_CAR  0x040
#define TIOCM_RNG  0x080
#define TIOCM_DSR  0x100
#define TIOCM_LOOP 0x8000

#define CS5    0x0000
#define CS6    0x0010
#define CS7    0x0020
#define CS8    0x0030
#define CSIZE  0x0030
#define CSTOPB 0x0040
#define PARENB 0x0100
#define PARODD 0x0200
#define CMSPAR 010000000000U

#define TTY_NORMAL  0
#define TTY_BREAK   1
#define TTY_PARITY  2
#define TTY_FRAME   3
#define TTY_OVERRUN 4

#define IRQF_SHARED 0x00000080
#define IRQ_NONE    0
#define IRQ_HANDLED 1

#define PORT_16550A 4
#define UPIO_PORT   0
#define UPF_BOOT_AUTOCONF (1U << 28)
#define UPF_SKIP_TEST     (1U << 6)
#define UART_CONFIG_TYPE  1
#define UART_XMIT_SIZE    4096

#define PCI_ANY_ID (~0U)
#define ENODEV 19
#define EINVAL 22

/* Kernel exports verified against System.map & __ksymtab of 2.6.37.6.10.8.DHAVN.7.65-1.1 */
extern int printk(const char *fmt, ...);
extern unsigned long kallsyms_lookup_name(const char *name);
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
extern void *dev_get_drvdata(const void *dev);
extern int request_threaded_irq(unsigned int irq, void *handler, void *thread_fn,
                                unsigned long flags, const char *name, void *dev);
extern void free_irq(unsigned int irq, void *dev_id);
extern unsigned long _raw_spin_lock_irqsave(void *lock);
extern void _raw_spin_unlock_irqrestore(void *lock, unsigned long flags);
extern unsigned int uart_get_baud_rate(void *port, void *termios, void *old,
                                       unsigned int min, unsigned int max);
extern void uart_update_timeout(void *port, unsigned int cflag, unsigned int baud);
extern void uart_write_wakeup(void *port);
extern int uart_add_one_port(void *drv, void *port);
extern int uart_remove_one_port(void *drv, void *port);
extern int uart_register_driver(void *drv);
extern void uart_unregister_driver(void *drv);
extern void *tty_port_tty_get(void *tty_port);
extern void tty_kref_put(void *tty);
extern int tty_insert_flip_string_fixed_flag(void *tty, const unsigned char *chars,
                                             char flag, unsigned int size);
extern void tty_flip_buffer_push(void *tty);

struct module_stub {
    uint8_t pad0[0x0c];
    char    name[60];
    uint8_t pad1[0xbc - (0x0c + 60)];
    int   (*init)(void);
    uint8_t pad2[0x124 - (0xbc + 4)];
    void  (*exit)(void);
    uint8_t pad3[0x134 - (0x124 + 4)];
};

extern struct module_stub __this_module;

/* Offsets inside kernel structs verified directly on vmlinux */
#define PDEV_DEV(pdev)           ((void *)((char *)(pdev) + 0x60))
#define PDEV_IRQ(pdev)           (*(unsigned int *)((char *)(pdev) + 0x118))
#define PDEV_BAR0_START(pdev)    (*(unsigned long *)((char *)(pdev) + 0x11c))

#define STATE_XMIT_BUF(st)       (*(uint8_t **)((char *)(st) + 0x80))
#define STATE_XMIT_HEAD(st)      (*(int *)((char *)(st) + 0x84))
#define STATE_XMIT_TAIL(st)      (*(int *)((char *)(st) + 0x88))

#define TERMIOS_CFLAG(t)         (*(unsigned int *)((char *)(t) + 0x08))

/* struct uart_port layout verified from pch_uart_pci_probe, uart_add_one_port, uart_proc_show */
struct g80_uart_port {
    uint32_t lock;          /* +0x00 */
    uint32_t iobase;        /* +0x04 */
    void    *membase;       /* +0x08 */
    uint32_t pad0[4];       /* +0x0c..+0x18 */
    uint32_t irq;           /* +0x1c */
    uint32_t irqflags;      /* +0x20 */
    uint32_t uartclk;       /* +0x24 */
    uint32_t fifosize;      /* +0x28 */
    uint8_t  x_char;        /* +0x2c */
    uint8_t  regshift;      /* +0x2d */
    uint8_t  iotype;        /* +0x2e */
    uint8_t  unused1;       /* +0x2f */
    uint32_t pad1[2];       /* +0x30..+0x34 */
    void    *state;         /* +0x38 */
    uint32_t pad2[4];       /* +0x3c..+0x48 */
    uint32_t ic_rx;         /* +0x4c */
    uint32_t ic_tx;         /* +0x50 */
    uint32_t ic_frame;      /* +0x54 */
    uint32_t ic_overrun;    /* +0x58 */
    uint32_t ic_parity;     /* +0x5c */
    uint32_t ic_brk;        /* +0x60 */
    uint32_t ic_buf_over;   /* +0x64 */
    void    *cons;          /* +0x68 */
    uint32_t pad3;          /* +0x6c */
    uint32_t flags;         /* +0x70 */
    uint32_t mctrl;         /* +0x74 */
    uint32_t pad4;          /* +0x78 */
    uint32_t type;          /* +0x7c */
    const void *ops;        /* +0x80 */
    uint32_t pad5;          /* +0x84 */
    uint32_t line;          /* +0x88 */
    uint32_t mapbase;       /* +0x8c */
    void    *dev;           /* +0x90 */
    uint8_t  tail_pad[0x100 - 0x94];
    /* driver private fields beyond 0x100 */
    void    *pdev;
    uint8_t  ier;
    uint8_t  lcr;
    int      irq_requested;
};

struct g80_uart_ops {
    unsigned int (*tx_empty)(struct g80_uart_port *port);
    void (*set_mctrl)(struct g80_uart_port *port, unsigned int mctrl);
    unsigned int (*get_mctrl)(struct g80_uart_port *port);
    void (*stop_tx)(struct g80_uart_port *port);
    void (*start_tx)(struct g80_uart_port *port);
    void (*send_xchar)(struct g80_uart_port *port, char ch);
    void (*stop_rx)(struct g80_uart_port *port);
    void (*enable_ms)(struct g80_uart_port *port);
    void (*break_ctl)(struct g80_uart_port *port, int break_state);
    int (*startup)(struct g80_uart_port *port);
    void (*shutdown)(struct g80_uart_port *port);
    void (*flush_buffer)(struct g80_uart_port *port);
    void (*set_termios)(struct g80_uart_port *port, void *termios, void *old);
    void (*set_ldisc)(struct g80_uart_port *port, int new_ldisc);
    void (*pm)(struct g80_uart_port *port, unsigned int state, unsigned int oldstate);
    int (*set_wake)(struct g80_uart_port *port, unsigned int state);
    const char *(*type)(struct g80_uart_port *port);
    void (*release_port)(struct g80_uart_port *port);
    int (*request_port)(struct g80_uart_port *port);
    void (*config_port)(struct g80_uart_port *port, int flags);
    int (*verify_port)(struct g80_uart_port *port, void *serinfo);
    int (*ioctl)(struct g80_uart_port *port, unsigned int cmd, unsigned long arg);
};

struct g80_uart_driver {
    void       *owner;
    const char *driver_name;
    const char *dev_name;
    int         major;
    int         minor;
    int         nr;
    void       *cons;
    void       *state;
    void       *tty_driver;
};

struct g80_pci_device_id {
    uint32_t vendor;
    uint32_t device;
    uint32_t subvendor;
    uint32_t subdevice;
    uint32_t class_id;
    uint32_t class_mask;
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

static inline uint8_t reg_in(struct g80_uart_port *p, int reg) {
    return (uint8_t)ioread8((char *)p->membase + reg);
}

static inline void reg_out(struct g80_uart_port *p, int reg, uint8_t val) {
    iowrite8(val, (char *)p->membase + reg);
}

static void transmit_chars(struct g80_uart_port *p) {
    void *st = p->state;
    if (!st) return;
    if (p->x_char) {
        reg_out(p, UART_TX, p->x_char);
        p->ic_tx++;
        p->x_char = 0;
        return;
    }
    int head = STATE_XMIT_HEAD(st);
    int tail = STATE_XMIT_TAIL(st);
    uint8_t *buf = STATE_XMIT_BUF(st);
    if (!buf || head == tail) {
        p->ier &= (uint8_t)~UART_IER_THRI;
        reg_out(p, UART_IER, p->ier);
        return;
    }
    int count = 16;
    while (count-- > 0 && head != tail) {
        reg_out(p, UART_TX, buf[tail]);
        tail = (tail + 1) & (UART_XMIT_SIZE - 1);
        p->ic_tx++;
    }
    STATE_XMIT_TAIL(st) = tail;
    int pending = (head - tail) & (UART_XMIT_SIZE - 1);
    if (pending < 256) uart_write_wakeup(p);
    if (head == tail) {
        p->ier &= (uint8_t)~UART_IER_THRI;
        reg_out(p, UART_IER, p->ier);
    }
}

static int gps_uart_irq(int irq, void *dev_id) {
    (void)irq;
    struct g80_uart_port *p = (struct g80_uart_port *)dev_id;
    unsigned long flags = _raw_spin_lock_irqsave(&p->lock);
    int handled = 0;
    int pass;
    void *tty = NULL;

    for (pass = 0; pass < 32; pass++) {
        uint8_t iir = reg_in(p, UART_IIR);
        if (iir & UART_IIR_NO_INT) break;
        handled = 1;

        uint8_t lsr = reg_in(p, UART_LSR);
        if (lsr & UART_LSR_DR) {
            uint8_t rxbuf[64];
            unsigned int rxcnt = 0;
            while ((lsr & UART_LSR_DR) && rxcnt < sizeof(rxbuf)) {
                rxbuf[rxcnt++] = reg_in(p, UART_RX);
                p->ic_rx++;
                if (lsr & UART_LSR_OE) p->ic_overrun++;
                if (lsr & UART_LSR_PE) p->ic_parity++;
                if (lsr & UART_LSR_FE) p->ic_frame++;
                lsr = reg_in(p, UART_LSR);
            }
            if (rxcnt > 0 && p->state) {
                if (!tty) tty = tty_port_tty_get(p->state);
                if (tty) tty_insert_flip_string_fixed_flag(tty, rxbuf, TTY_NORMAL, rxcnt);
            }
        }
        if (lsr & UART_LSR_THRE) {
            if (p->ier & UART_IER_THRI) transmit_chars(p);
        }
        if ((iir & UART_IIR_ID) == 0) (void)reg_in(p, UART_MSR);
    }

    _raw_spin_unlock_irqrestore(&p->lock, flags);
    if (tty) {
        tty_flip_buffer_push(tty);
        tty_kref_put(tty);
    }
    return handled ? IRQ_HANDLED : IRQ_NONE;
}

static unsigned int gps_tx_empty(struct g80_uart_port *p) {
    unsigned long flags = _raw_spin_lock_irqsave(&p->lock);
    uint8_t lsr = reg_in(p, UART_LSR);
    _raw_spin_unlock_irqrestore(&p->lock, flags);
    return (lsr & (UART_LSR_TEMT | UART_LSR_THRE)) == (UART_LSR_TEMT | UART_LSR_THRE) ? 1 : 0;
}

static void gps_set_mctrl(struct g80_uart_port *p, unsigned int mctrl) {
    uint8_t mcr = UART_MCR_OUT2; /* Gate UART IRQ to PCI INTA */
    if (mctrl & TIOCM_RTS)  mcr |= UART_MCR_RTS;
    if (mctrl & TIOCM_DTR)  mcr |= UART_MCR_DTR;
    if (mctrl & TIOCM_LOOP) mcr |= UART_MCR_LOOP;
    reg_out(p, UART_MCR, mcr);
}

static unsigned int gps_get_mctrl(struct g80_uart_port *p) {
    (void)p;
    return TIOCM_CAR | TIOCM_DSR | TIOCM_CTS;
}

static void gps_stop_tx(struct g80_uart_port *p) {
    if (p->ier & UART_IER_THRI) {
        p->ier &= (uint8_t)~UART_IER_THRI;
        reg_out(p, UART_IER, p->ier);
    }
}

static void gps_start_tx(struct g80_uart_port *p) {
    if (!(p->ier & UART_IER_THRI)) {
        p->ier |= UART_IER_THRI;
        reg_out(p, UART_IER, p->ier);
    }
    if (reg_in(p, UART_LSR) & UART_LSR_THRE) transmit_chars(p);
}

static void gps_stop_rx(struct g80_uart_port *p) {
    p->ier &= (uint8_t)~(UART_IER_RDI | UART_IER_RLSI);
    reg_out(p, UART_IER, p->ier);
}

static void gps_enable_ms(struct g80_uart_port *p) { (void)p; }

static void gps_break_ctl(struct g80_uart_port *p, int break_state) {
    unsigned long flags = _raw_spin_lock_irqsave(&p->lock);
    if (break_state == -1) p->lcr |= UART_LCR_SBC;
    else p->lcr &= (uint8_t)~UART_LCR_SBC;
    reg_out(p, UART_LCR, p->lcr);
    _raw_spin_unlock_irqrestore(&p->lock, flags);
}

static int gps_startup(struct g80_uart_port *p) {
    unsigned long flags;
    reg_out(p, UART_IER, 0);
    reg_out(p, UART_FCR, UART_FCR_ENABLE_FIFO | UART_FCR_CLEAR_RCVR | UART_FCR_CLEAR_XMIT);
    reg_out(p, UART_FCR, UART_FCR_ENABLE_FIFO | UART_FCR_T_TRIG_08);
    (void)reg_in(p, UART_LSR);
    (void)reg_in(p, UART_RX);
    (void)reg_in(p, UART_IIR);
    (void)reg_in(p, UART_MSR);

    if (!p->irq_requested) {
        int rc = request_threaded_irq(p->irq, (void *)gps_uart_irq, NULL,
                                      IRQF_SHARED, "pch_uart", p);
        if (rc < 0) return rc;
        p->irq_requested = 1;
    }

    flags = _raw_spin_lock_irqsave(&p->lock);
    p->lcr = UART_LCR_WLEN8;
    reg_out(p, UART_LCR, p->lcr);
    gps_set_mctrl(p, p->mctrl | TIOCM_DTR | TIOCM_RTS);
    p->ier = UART_IER_RDI | UART_IER_RLSI;
    reg_out(p, UART_IER, p->ier);
    (void)reg_in(p, UART_LSR);
    _raw_spin_unlock_irqrestore(&p->lock, flags);
    return 0;
}

static void gps_shutdown(struct g80_uart_port *p) {
    unsigned long flags = _raw_spin_lock_irqsave(&p->lock);
    p->ier = 0;
    reg_out(p, UART_IER, 0);
    reg_out(p, UART_MCR, 0);
    reg_out(p, UART_FCR, UART_FCR_ENABLE_FIFO | UART_FCR_CLEAR_RCVR | UART_FCR_CLEAR_XMIT);
    (void)reg_in(p, UART_RX);
    _raw_spin_unlock_irqrestore(&p->lock, flags);

    if (p->irq_requested) {
        free_irq(p->irq, p);
        p->irq_requested = 0;
    }
}

static void gps_set_termios(struct g80_uart_port *p, void *termios, void *old) {
    unsigned int cflag = TERMIOS_CFLAG(termios);
    unsigned int baud = uart_get_baud_rate(p, termios, old, 300, 115200);
    unsigned int quot = baud ? (p->uartclk / (16U * baud)) : 3;
    if (quot == 0) quot = 1;

    uint8_t cval = UART_LCR_WLEN8;
    switch (cflag & CSIZE) {
        case CS5: cval = UART_LCR_WLEN5; break;
        case CS6: cval = UART_LCR_WLEN6; break;
        case CS7: cval = UART_LCR_WLEN7; break;
        default:  cval = UART_LCR_WLEN8; break;
    }
    if (cflag & CSTOPB) cval |= UART_LCR_STOP;
    if (cflag & PARENB) cval |= UART_LCR_PARITY;
    if (!(cflag & PARODD)) cval |= UART_LCR_EPAR;
    if (cflag & CMSPAR) cval |= UART_LCR_SPAR;

    unsigned long flags = _raw_spin_lock_irqsave(&p->lock);
    uart_update_timeout(p, cflag, baud);
    p->lcr = cval;
    reg_out(p, UART_LCR, cval | UART_LCR_DLAB);
    reg_out(p, UART_DLL, (uint8_t)(quot & 0xffU));
    reg_out(p, UART_DLM, (uint8_t)((quot >> 8) & 0xffU));
    reg_out(p, UART_LCR, cval);
    reg_out(p, UART_FCR, UART_FCR_ENABLE_FIFO | UART_FCR_T_TRIG_08);
    _raw_spin_unlock_irqrestore(&p->lock, flags);
}

static const char *gps_type(struct g80_uart_port *p) {
    return (p->type == PORT_16550A) ? "16550A" : NULL;
}

static void gps_release_port(struct g80_uart_port *p) { (void)p; }
static int gps_request_port(struct g80_uart_port *p) { (void)p; return 0; }
static void gps_config_port(struct g80_uart_port *p, int flags) {
    if (flags & UART_CONFIG_TYPE) p->type = PORT_16550A;
}
static int gps_verify_port(struct g80_uart_port *p, void *serinfo) { (void)p; (void)serinfo; return 0; }

static const struct g80_uart_ops g80_gps_ops = {
    .tx_empty     = gps_tx_empty,
    .set_mctrl    = gps_set_mctrl,
    .get_mctrl    = gps_get_mctrl,
    .stop_tx      = gps_stop_tx,
    .start_tx     = gps_start_tx,
    .stop_rx      = gps_stop_rx,
    .enable_ms    = gps_enable_ms,
    .break_ctl    = gps_break_ctl,
    .startup      = gps_startup,
    .shutdown     = gps_shutdown,
    .set_termios  = gps_set_termios,
    .type         = gps_type,
    .release_port = gps_release_port,
    .request_port = gps_request_port,
    .config_port  = gps_config_port,
    .verify_port  = gps_verify_port,
};

static struct g80_uart_port g_gps_port;
static void *g_uart_drv = NULL;
static int g_own_uart_drv = 0;
static struct g80_uart_driver g_fallback_drv = {
    .owner       = &__this_module,
    .driver_name = "pch_uart",
    .dev_name    = "ttyPCH",
    .major       = 0,
    .minor       = 0,
    .nr          = 2,
};

static const struct g80_pci_device_id gps_pci_ids[] = {
    { 0x1b36U, 0x0002U, PCI_ANY_ID, PCI_ANY_ID, 0U, 0U, 0UL },
    { 0U, 0U, 0U, 0U, 0U, 0U, 0UL }
};

static int gps_pci_probe(void *pdev, const struct g80_pci_device_id *id) {
    (void)id;
    if (g_gps_port.pdev) return -ENODEV;

    int rc = pci_enable_device(pdev);
    if (rc < 0) return rc;
    rc = pci_request_regions(pdev, "g80emu_gps");
    if (rc < 0) {
        pci_disable_device(pdev);
        return rc;
    }

    unsigned long iobase = PDEV_BAR0_START(pdev);
    unsigned int irq = PDEV_IRQ(pdev);
    void *mem = ioport_map(iobase, 8);
    if (!iobase || !mem) {
        pci_release_regions(pdev);
        pci_disable_device(pdev);
        return -ENODEV;
    }

    for (unsigned int i = 0; i < sizeof(g_gps_port); i++)
        ((uint8_t *)&g_gps_port)[i] = 0;

    g_gps_port.iobase   = (uint32_t)iobase;
    g_gps_port.membase  = mem;
    g_gps_port.irq      = irq;
    g_gps_port.uartclk  = 1843200U;
    g_gps_port.fifosize = 16U;
    g_gps_port.iotype   = UPIO_PORT;
    g_gps_port.flags    = UPF_BOOT_AUTOCONF | UPF_SKIP_TEST;
    g_gps_port.type     = PORT_16550A;
    g_gps_port.ops      = &g80_gps_ops;
    g_gps_port.line     = 1U; /* /dev/ttyPCH1 */
    g_gps_port.dev      = PDEV_DEV(pdev);
    g_gps_port.pdev     = pdev;

    dev_set_drvdata(PDEV_DEV(pdev), &g_gps_port);
    rc = uart_add_one_port(g_uart_drv, &g_gps_port);
    if (rc < 0) {
        printk("<3>g80emu_gps: uart_add_one_port failed: %d\n", rc);
        ioport_unmap(mem);
        pci_release_regions(pdev);
        pci_disable_device(pdev);
        g_gps_port.pdev = NULL;
        return rc;
    }
    printk("<6>g80emu_gps: registered /dev/ttyPCH1 at I/O 0x%lx irq %u\n", iobase, irq);
    return 0;
}

static void gps_pci_remove(void *pdev) {
    struct g80_uart_port *p = (struct g80_uart_port *)dev_get_drvdata(PDEV_DEV(pdev));
    if (!p) return;
    uart_remove_one_port(g_uart_drv, p);
    if (p->membase) ioport_unmap(p->membase);
    pci_release_regions(pdev);
    pci_disable_device(pdev);
    p->pdev = NULL;
}

static struct g80_pci_driver gps_pci_drv = {
    .name     = "g80emu_gps",
    .id_table = gps_pci_ids,
    .probe    = gps_pci_probe,
    .remove   = gps_pci_remove,
};

int init_module(void) {
    g_uart_drv = (void *)kallsyms_lookup_name("pch_uart_driver");
    if (!g_uart_drv) {
        int rc = uart_register_driver(&g_fallback_drv);
        if (rc < 0) {
            printk("<3>g80emu_gps: uart_register_driver failed: %d\n", rc);
            return rc;
        }
        g_uart_drv = &g_fallback_drv;
        g_own_uart_drv = 1;
    }
    int rc = __pci_register_driver(&gps_pci_drv, &__this_module, "g80emu_gps");
    if (rc < 0) {
        if (g_own_uart_drv) uart_unregister_driver(&g_fallback_drv);
        return rc;
    }
    return 0;
}

void cleanup_module(void) {
    pci_unregister_driver(&gps_pci_drv);
    if (g_own_uart_drv) uart_unregister_driver(&g_fallback_drv);
}

__attribute__((section(".gnu.linkonce.this_module"), used, aligned(32)))
struct module_stub __this_module = {
    .name = "g80emu_gps",
    .init = init_module,
    .exit = cleanup_module,
};

__attribute__((section(".modinfo"), used))
static const char modinfo_str[] =
    "license=GPL\0"
    "description=G80 emulator QEMU pci-serial -> /dev/ttyPCH1 GPS UART driver\0"
    "vermagic=2.6.37.6.10.8.DHAVN.7.65-1.1 SMP mod_unload ATOM \0";
