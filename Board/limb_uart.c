// Board/limb_uart.c — SCI9 as the limb-bus controller UART.
//
// Compiles in every environment (not excluded from nano_r4's
// build_src_filter, so limb_bus's CLI word always resolves), but the
// body that actually opens SCI9 is behind LIMB_UART_DEV (only defined
// for env:nano_r4_limb) -- in env:nano_r4 this is an inert stub,
// referencing nothing from hal_data.h/r_sci_uart.h (not even included
// there), so this file can never be what breaks the working firmware
// build. Same structure as usb_native_test.c's USE_NATIVE_USB_STACK
// split; see that file.
//
//   Nano D11  TX  (P109, PSEL=SCI-odd per architecture SS15.4)
//   Nano D12  RX  (P110, PSEL=SCI-odd)
//
// No RASC instance exists for SCI9 in this project (only SCI2, for the
// CLI) -- this driver hand-builds its uart_cfg_t/baud_setting_t the same
// way Board/frame_timer.c hand-builds GPT7's timer_cfg_t, and
// ra_gen/vector_data.c's slots 17-20 (added by hand, same file) point
// SCI9's interrupts at FSP's own generic SCI UART ISRs -- the same ones
// SCI2 already uses at slots 0-3, see Board/cli_transport_usart.c.
//
// D11 = P109 is also sr595_hw's SER line (port-power shift register) in
// the normal firmware. env:nano_r4_limb skips sr595_hw_init() in
// hal_entry.c instead of resolving that pin conflict for real -- see
// limb_board/bench_bringup/BRINGUP_PLAN.md's "Hardware finding" and the
// architecture doc, both still open on which pins the real board uses.

#include "limb_uart.h"
#include "limb_bleed.h"

#ifdef LIMB_UART_DEV

#include "hal_data.h"
#include "r_ioport.h"
#include "r_sci_uart.h"
#include "vector_data.h"

#include "tea.h"
#include "cli.h"
#include "byteq.h"
#include "printers.h"
#include "limb_bus.h"

// 1000000 -- 4x the architecture's SS2/SS15.1 downstream rate of 250000,
// chosen as the bench default. What backs it: with the node's RX on DMA
// (limb_uart_usart1.c) the full transfer suite passes at 500000 and
// 1000000 (data verified), 2000000 does not (small pings work, a 21-byte
// BEGIN doesn't, the link wedges until reset). What does NOT back it:
// this is a direct GPIO-to-GPIO breadboard bench, not the real
// current-sink/comparator signal path (still uncharacterized,
// SMA_Limb_Bus_Protocol.md §9) -- a rate that works here says nothing
// about what that path can carry, so revisit before this ships on real
// hardware (250000 is the architecture's number). Both ends must match:
// change this and board-Nucleo446's together. Write-up:
// limb_board/SMA_Limb_Bus_Firmware_Update.md §9.10-9.14.
#ifndef LIMB_UART_BAUD // the analog bus (Stage 2) builds with -DLIMB_UART_BAUD=250000U; see BRINGUP_PLAN.md
#define LIMB_UART_BAUD 1000000U
#endif

// Half duplex: the receiver is off while the controller transmits and comes on when the last
// byte has gone out (the TX-complete interrupt). On the analog bus the request itself leaks into
// the reply path as edge glitches; a receiver that is off during the request never sees them.
// -DLIMB_HALF_DUPLEX=0 restores an always-on receiver.
#ifndef LIMB_HALF_DUPLEX
#define LIMB_HALF_DUPLEX 1
#endif

// Microseconds between TX-complete (bleed off) and the receiver coming on.
#ifndef LIMB_RX_SETTLE_US
#define LIMB_RX_SETTLE_US 40U
#endif

#define LIMB_TX_PIN BSP_IO_PORT_01_PIN_09 // D11, P109
#define LIMB_RX_PIN BSP_IO_PORT_01_PIN_10 // D12, P110

// One-wire front end (the limb PCB's UART_IO): D11 (TX) and D12 (RX) are tied together on one net.
// That net is the comparator output (open collector, R107 1k to 3V3: the reply path) and Q101's gate
// (the controller's transmit path). A push-pull TXD that idles high would fight every reply the
// comparator pulls low, so D11 belongs to SCI9 only for the length of a frame: it is released to a
// plain input (Hi-Z; R107 holds the idle level, which also keeps the limb power latched) between
// frames. D10 is TRANSMIT_IN, high for the frame: limb_bleed.c is forced to its gated mode 2.
// Build with -DLIMB_ONE_WIRE (env:nano_r4_limb1w). Without it D11 stays a TXD pin, for the older
// breadboards where D11 and D12 go to separate nets.
#ifdef LIMB_ONE_WIRE
static void tx_pin_drive(void) { // hand D11 to SCI9: TXD idles high, so the net does not move
    R_IOPORT_PinCfg(&g_ioport_ctrl, LIMB_TX_PIN,
        (uint32_t)IOPORT_CFG_PERIPHERAL_PIN | (uint32_t)IOPORT_PERIPHERAL_SCI1_3_5_7_9);
}
static void tx_pin_release(void) { // D11 Hi-Z: the comparator output owns the net
    R_IOPORT_PinCfg(&g_ioport_ctrl, LIMB_TX_PIN, (uint32_t)IOPORT_CFG_PORT_DIRECTION_INPUT);
}
#else
#define tx_pin_drive() ((void)0)
#define tx_pin_release() ((void)0)
#endif

static sci_uart_instance_ctrl_t g_limb_uart_ctrl;
static baud_setting_t g_limb_baud_setting; // filled by R_SCI_UART_BaudCalculate() before Open()
static fsp_err_t g_limb_baud_err, g_limb_open_err; // queryable via limb_uart_cli_status

static const sci_uart_extended_cfg_t g_limb_cfg_extend = {
    .clock = SCI_UART_CLOCK_INT,
#if defined(LIMB_RX_LOWLEVEL)
    // The analog bus's reply path (current sink -> shunt -> amp -> comparator) glitches at bus
    // edges; a falling-edge start bit takes each glitch as a frame. Low-level detection rejects
    // anything shorter than half a bit.
    .rx_edge_start = SCI_UART_START_BIT_LOW_LEVEL,
#else
    .rx_edge_start = SCI_UART_START_BIT_FALLING_EDGE,
#endif
#if defined(LIMB_RX_NOISEFILTER)
    .noise_cancel = SCI_UART_NOISE_CANCELLATION_ENABLE,
#else
    .noise_cancel = SCI_UART_NOISE_CANCELLATION_DISABLE,
#endif
    .rx_fifo_trigger = SCI_UART_RX_FIFO_TRIGGER_1,
    .p_baud_setting = &g_limb_baud_setting,
    .flow_control = SCI_UART_FLOW_CONTROL_RTS, // unused -- flow_control_pin below is the invalid sentinel, same as g_uart2_cfg_extend
    .flow_control_pin = (bsp_io_port_pin_t)UINT16_MAX,
    .rs485_setting = {
        .enable = SCI_UART_RS485_DISABLE,
        .polarity = SCI_UART_RS485_DE_POLARITY_HIGH,
        .de_control_pin = (bsp_io_port_pin_t)UINT16_MAX,
    },
    .irda_setting = {
        .ircr_bits_b.ire = 0,
        .ircr_bits_b.irrxinv = 0,
        .ircr_bits_b.irtxinv = 0,
    },
};

static void limb_uart_callback(uart_callback_args_t *p_args);

// Same priority as SCI2/everything else in this project (frame_timer.c's
// GPT7 is the one exception, at 1/3 -- nothing here is that time-critical).
static const uart_cfg_t g_limb_cfg = {
    .channel = 9,
    .data_bits = UART_DATA_BITS_8,
    .parity = UART_PARITY_OFF,
    .stop_bits = UART_STOP_BITS_1,
    .p_callback = limb_uart_callback,
    .p_context = NULL,
    .p_extend = &g_limb_cfg_extend,
    .p_transfer_tx = NULL,
    .p_transfer_rx = NULL,
    .rxi_ipl = 12,
    .txi_ipl = 12,
    .tei_ipl = 12,
    .eri_ipl = 12,
    .rxi_irq = VECTOR_NUMBER_SCI9_RXI,
    .txi_irq = VECTOR_NUMBER_SCI9_TXI,
    .tei_irq = VECTOR_NUMBER_SCI9_TEI,
    .eri_irq = VECTOR_NUMBER_SCI9_ERI,
};

// ── RX queue + drain action ──────────────────────────────────────
// 256, not 32: byteq.c's pushbq() has no overflow check (it just wraps
// and silently overwrites unconsumed bytes), and maintenance frames can
// now be over 1000 bytes (LIMB_MAINT_CHUNK_MAX, limb_bus.h) trickling in
// one byte at a time between later()-scheduled drains of
// limb_uart_rx_action() below. 32 was sized for the original 7-byte
// bus-mode frames and happened to still work for 141-byte ones only
// because drains keep up with arrival in practice -- not because
// anything bounds the backlog. 256 is headroom, not a guarantee the
// drain cadence can't ever fall behind; it has no overflow check either.
static BQUEUE(256, limb_rxq);

static void (*volatile g_rx_hook)(uint8_t); // raw byte consumer instead of limb_bus (the RAM-loader session)
void limb_uart_set_rx_hook(void (*hook)(uint8_t)) { g_rx_hook = hook; }

static limb_bus_t g_bus; // the Nano's one limb bus (D11/D12, SCI9)
limb_bus_t *limb_uart_bus(void) { return &g_bus; }

static void limb_uart_rx_action(void) {
    while (qbq(limb_rxq) > 0) {
        uint8_t b = pullbq(limb_rxq);
        void (*hook)(uint8_t) = g_rx_hook;
        if (hook != NULL) { hook(b); } else { limb_bus_feed_rx(&g_bus, b); }
    }
}

static uint32_t g_limb_evt_rx, g_limb_evt_txc, g_limb_evt_other;
// RX line errors, split out so "D12 never moves" and "D12 moves but the bytes are damaged" differ.
static uint32_t g_limb_err_frame, g_limb_err_over, g_limb_err_parity, g_limb_err_break;
static uint32_t g_limb_other_ev_or, g_limb_other_ev_last; // events that matched none of the above: OR of all seen, and the latest

// Fires once per frame, when that frame's last byte has actually gone out
// -- not when a reply ack arrives, just "a TX buffer just became free."
// limb_fw_test.c's pipelined sender uses it as its pacing signal; with
// the two-deep TX below, it is the cue to queue the *next-next* frame
// while one is already on the wire and one already waiting. See
// limb_board/SMA_Limb_Bus_Firmware_Update.md §9.8, §9.14.
Event limb_uart_tx_complete_event;

// ── TX: one frame in flight, at most one queued behind it ────────────
// R_SCI_UART_Write() refuses a second write while one is in progress
// (FSP_ERR_IN_USE) and the FSP driver only keeps a *pointer* to the
// buffer, so a frame queued behind the active one is held here and
// started from the TX-complete interrupt itself -- no scheduler hop, so
// the line has only the ISR + Write() setup (a fraction of a byte time)
// between frames instead of the ~2 ms a later()-driven handoff cost per
// chunk. Depth is two on purpose, matching limb_bus.c's two alternating
// maintenance buffers; a third send() while both slots are busy is
// dropped and counted (g_limb_tx_drop, limb-status) rather than allowed
// to overwrite a buffer the hardware is still reading.
static volatile bool g_loader_mode; // ROM-loader download (limb_loader.c): 8E1, receiver stays off
static volatile bool g_tx_busy;
static const uint8_t *volatile g_tx_pending_buf;
static volatile size_t g_tx_pending_len;
static uint32_t g_limb_tx_drop, g_limb_tx_err;

static void limb_uart_callback(uart_callback_args_t *p_args) {
    if (p_args->event == UART_EVENT_RX_CHAR) {
        g_limb_evt_rx++;
        bool was_empty = (qbq(limb_rxq) == 0);
        pushbq((uint8_t)p_args->data, limb_rxq);
        if (was_empty) {
            later(limb_uart_rx_action);
        }
    } else if (p_args->event == UART_EVENT_TX_COMPLETE) {
        g_limb_evt_txc++;
        const uint8_t *next = g_tx_pending_buf;
        if (next != NULL) {
            size_t n = g_tx_pending_len;
            g_tx_pending_buf = NULL;
            // Chain: stays busy. tx_src_bytes is already 0 at TEI, so
            // Write() is allowed from here (checked in r_sci_uart.c).
            if (R_SCI_UART_Write((uart_ctrl_t *)&g_limb_uart_ctrl, next, (uint32_t)n) != FSP_SUCCESS) {
                g_limb_tx_err++;
                g_tx_busy = false;
            }
        } else {
            g_tx_busy = false;
            tx_pin_release(); // one-wire: let go of the net before TRANSMIT_IN drops
            limb_bleed_tx_end(); // bleed off for the reply (gated mode only)
#if LIMB_HALF_DUPLEX
            // The bleed switching off (and the bus recharging) makes a current step that the sense amp
            // turns into a comparator glitch; let it settle before the receiver can see it.
            R_BSP_SoftwareDelay(LIMB_RX_SETTLE_US, BSP_DELAY_UNITS_MICROSECONDS);
            if (!g_loader_mode) {
                R_SCI9->SCR_b.RE = 1U; // transmit done: listen for the reply
            }
#endif
        }
        later(*limb_uart_tx_complete_event); // ISR context -- defer to the action queue
        later(*g_bus.tx_complete_event); // the Robot sender's TX credit (limb_bus.h)
    } else if ((p_args->event & (UART_EVENT_ERR_FRAMING | UART_EVENT_ERR_OVERFLOW |
                                 UART_EVENT_ERR_PARITY | UART_EVENT_BREAK_DETECT)) != 0U) {
        // The FSP event is a bit mask: a break arrives as FRAMING|BREAK together, so test bits,
        // not equality.
        if ((p_args->event & UART_EVENT_ERR_FRAMING) != 0U) { g_limb_err_frame++; }
        if ((p_args->event & UART_EVENT_ERR_OVERFLOW) != 0U) { g_limb_err_over++; }
        if ((p_args->event & UART_EVENT_ERR_PARITY) != 0U) { g_limb_err_parity++; }
        if ((p_args->event & UART_EVENT_BREAK_DETECT) != 0U) { g_limb_err_break++; }
    } else {
        g_limb_evt_other++;
        g_limb_other_ev_or |= (uint32_t)p_args->event;
        g_limb_other_ev_last = (uint32_t)p_args->event;
    }
}

static void limb_uart_send(const uint8_t *buf, size_t len) {
    bool start = false;
    safe(
        if (!g_tx_busy) {
            g_tx_busy = true;
            start = true;
        } else if (g_tx_pending_buf == NULL) {
            g_tx_pending_buf = buf;
            g_tx_pending_len = len;
        } else {
            g_limb_tx_drop++;
        }
    )
    if (start) {
#if LIMB_HALF_DUPLEX
        R_SCI9->SCR_b.RE = 0U; // stop listening while we talk (and through any chained frame)
#endif
        limb_bleed_tx_begin(); // TRANSMIT_IN high first (the net still idles high), then take the net
        tx_pin_drive();
        if (R_SCI_UART_Write((uart_ctrl_t *)&g_limb_uart_ctrl, (uint8_t const *)buf, (uint32_t)len) != FSP_SUCCESS) {
            g_limb_tx_err++;
            g_tx_busy = false;
            tx_pin_release();
            limb_bleed_tx_end();
        }
    }
}

static const limb_bus_hw_t hw = { .send = limb_uart_send };

void limb_uart_init(void) {
    R_IOPORT_PinCfg(&g_ioport_ctrl, LIMB_TX_PIN,
        (uint32_t)IOPORT_CFG_PERIPHERAL_PIN | (uint32_t)IOPORT_PERIPHERAL_SCI1_3_5_7_9);
    R_IOPORT_PinCfg(&g_ioport_ctrl, LIMB_RX_PIN,
        (uint32_t)IOPORT_CFG_PERIPHERAL_PIN | (uint32_t)IOPORT_PERIPHERAL_SCI1_3_5_7_9);

    g_limb_baud_err = R_SCI_UART_BaudCalculate(LIMB_UART_BAUD, false, 5000U, &g_limb_baud_setting);
    g_limb_open_err = R_SCI_UART_Open((uart_ctrl_t *)&g_limb_uart_ctrl, (uart_cfg_t *)&g_limb_cfg);
    tx_pin_release(); // one-wire: idle Hi-Z until the first frame

    // never(), not left zero-initialized: limb_uart_tx_complete_event
    // fires on every TX completion, including a plain limb-ping's --
    // later(NULL) is a fatal error (tea.h), so this must never be an
    // unset Event by the time the first send happens.
    never(limb_uart_tx_complete_event);

    limb_bus_init(&g_bus, &hw, false);
}

// ── ROM-loader mode (Board/limb_loader.c) ───────────────────────────────────
// The STM32 ROM bootloader talks 8E1. Same pins, baud and bleed handling as the bus, but even
// parity and a receiver that stays off (its replies cannot be received over the analog bus, see
// Robot/io/stm_loader/stm_loader.h). Not for use while limb_bus traffic is in flight.
// The ROM loader's autobaud is much less forgiving than the app's receiver: on the analog bus every
// low pulse comes out ~4 us shorter than sent (PA10 capture: 6 us for a 10 us bit at 100 kbaud, 16 us
// at 50 kbaud) and the loader's 0x7F detection fails at 50 kbaud and above (bench: BRR stays 0, ABRE set)
// but syncs at 38400, 19200 and 9600. 19200 keeps margin; the loader keeps whatever rate it measured.
#ifndef LIMB_LOADER_BAUD
#define LIMB_LOADER_BAUD 19200U
#endif
static uint32_t g_loader_baud_req = LIMB_LOADER_BAUD;
void limb_uart_loader_set_baud(uint32_t b) { g_loader_baud_req = b; }
static uart_cfg_t g_loader_cfg;
static sci_uart_extended_cfg_t g_loader_ext;
static baud_setting_t g_loader_baud;

bool limb_uart_loader_begin(void) {
    if (g_tx_busy) { return false; }
    R_SCI_UART_Close((uart_ctrl_t *)&g_limb_uart_ctrl);
    if (R_SCI_UART_BaudCalculate(g_loader_baud_req, false, 5000U, &g_loader_baud) != FSP_SUCCESS) {
        R_SCI_UART_Open((uart_ctrl_t *)&g_limb_uart_ctrl, (uart_cfg_t *)&g_limb_cfg);
        return false;
    }
    g_loader_ext = g_limb_cfg_extend;
    g_loader_ext.p_baud_setting = &g_loader_baud;
    g_loader_cfg = g_limb_cfg;
    g_loader_cfg.parity = UART_PARITY_EVEN;
    g_loader_cfg.p_extend = &g_loader_ext;
    g_loader_mode = true;
    g_tx_pending_buf = NULL;
    if (R_SCI_UART_Open((uart_ctrl_t *)&g_limb_uart_ctrl, &g_loader_cfg) != FSP_SUCCESS) {
        g_loader_mode = false;
        R_SCI_UART_Open((uart_ctrl_t *)&g_limb_uart_ctrl, (uart_cfg_t *)&g_limb_cfg);
        return false;
    }
    R_SCI9->SCR_b.RE = 0U;
    return true;
}

void limb_uart_loader_end(void) {
    R_SCI_UART_Close((uart_ctrl_t *)&g_limb_uart_ctrl);
    g_loader_mode = false;
    g_tx_busy = false;
    g_tx_pending_buf = NULL;
    R_SCI_UART_Open((uart_ctrl_t *)&g_limb_uart_ctrl, (uart_cfg_t *)&g_limb_cfg);
    tx_pin_release();
}

void limb_uart_loader_send(const uint8_t *buf, size_t len) {
    limb_uart_send(buf, len);
}

// limb-baud ( n -- ): bench diagnostic. Reopen SCI9 at another baud (the node must be switched to
// the same rate). Only while the link is idle. The next limb_uart_init (reboot) restores LIMB_UART_BAUD.
void limb_uart_cli_set_baud(void) {
    uint32_t b = (uint32_t)ret();
    if (g_tx_busy || g_loader_mode) { print("limb-baud: busy\n"); return; }
    R_SCI_UART_Close((uart_ctrl_t *)&g_limb_uart_ctrl);
    g_limb_baud_err = R_SCI_UART_BaudCalculate(b, false, 5000U, &g_limb_baud_setting);
    g_limb_open_err = R_SCI_UART_Open((uart_ctrl_t *)&g_limb_uart_ctrl, (uart_cfg_t *)&g_limb_cfg);
    print("limb-baud: "); printDec0(b); print(" baud err="); printDec0((unsigned)g_limb_baud_err); printCr();
}

void limb_uart_cli_status(void) {
    print("limb_uart: baud="); printDec0((unsigned)LIMB_UART_BAUD);
    print(" baud err=");
    printDec0((unsigned)g_limb_baud_err);
    print(" open err=");
    printDec0((unsigned)g_limb_open_err);
    print(" evt rx=");
    printDec0(g_limb_evt_rx);
    print(" txc=");
    printDec0(g_limb_evt_txc);
    print(" other=");
    printDec0(g_limb_evt_other);
    print(" rxerr frame=");
    printDec0(g_limb_err_frame);
    print(" over=");
    printDec0(g_limb_err_over);
    print(" parity=");
    printDec0(g_limb_err_parity);
    print(" break=");
    printDec0(g_limb_err_break);
    print(" other_ev or=0x");
    printHex(g_limb_other_ev_or);
    print(" last=0x");
    printHex(g_limb_other_ev_last);
    print(" tx_drop=");
    printDec0(g_limb_tx_drop);
    print(" tx_err=");
    printDec0(g_limb_tx_err);
    printCr();
}

// limb-sample ( -- ): bench diagnostic. Watches D12 (P110) as a plain input for ~2 ms in a tight
// loop and prints how many times it changed and how many samples were low, so "what the pin sees"
// can be compared with "what the SCI decoded" while a far end is sending.
void limb_uart_cli_sample(void) {
    enum { N = 20000 };
    uint32_t edges = 0, lows = 0;
    uint32_t prev = (R_PORT1->PIDR >> 10) & 1U;
    for (uint32_t i = 0; i < N; i++) {
        uint32_t v = (R_PORT1->PIDR >> 10) & 1U;
        edges += (v != prev);
        lows += (v == 0U);
        prev = v;
    }
    print("limb-sample: samples=");
    printDec0(N);
    print(" edges=");
    printDec0(edges);
    print(" low=");
    printDec0(lows);
    printCr();
}

// limb-txsample ( -- ): bench diagnostic. Sends eight 0x55 bytes through the normal transmit path and
// samples D12 (P110, the net in one-wire builds) as a plain input over the frame: edges and low
// samples say whether TXD actually reached the net, and the pin modes show what the driver left behind.
void limb_uart_cli_txsample(void) {
    static const uint8_t pat[8] = { 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55 };
    enum { N = 20000 };
    uint32_t edges = 0, lows = 0, d10_hi = 0;
    uint32_t prev = (R_PORT1->PIDR >> 10) & 1U;
    limb_uart_send(pat, sizeof pat);
    for (uint32_t i = 0; i < N; i++) {
        uint32_t pidr = R_PORT1->PIDR;
        uint32_t v = (pidr >> 10) & 1U;
        edges += (v != prev);
        lows += (v == 0U);
        d10_hi += (pidr >> 12) & 1U; // D10 (P112) = TRANSMIT_IN
        prev = v;
    }
    print("limb-txsample: edges=");
    printDec0(edges);
    print(" low=");
    printDec0(lows);
    print(" D10-high=");
    printDec0(d10_hi);
    print(" txc=");
    printDec0(g_limb_evt_txc);
    print(" busy=");
    printDec0(g_tx_busy ? 1U : 0U);
    print(" TXD pin PFS=0x");
    printHex(R_PFS->PORT[1].PIN[9].PmnPFS);
    printCr();
}

#else // !LIMB_UART_DEV

#include "cli.h"
#include "printers.h"

void limb_uart_init(void) {
    // Inert in every other environment -- limb_bus stays unbound, so its
    // CLI word (limb-ping) resolves but has no hardware to talk to.
}

void limb_uart_cli_status(void) {
    print("limb_uart: not built in this firmware (needs env:nano_r4_limb)\n");
}

bool limb_uart_loader_begin(void) { return false; }
void limb_uart_loader_set_baud(uint32_t b) { (void)b; }
void limb_uart_set_rx_hook(void (*hook)(uint8_t)) { (void)hook; }
void limb_uart_loader_end(void) {}
void limb_uart_loader_send(const uint8_t *buf, size_t len) { (void)buf; (void)len; }

void limb_uart_cli_set_baud(void) { (void)ret(); }

void limb_uart_cli_txsample(void) { print("limb-txsample: not built in this firmware (needs env:nano_r4_limb)\n"); }

void limb_uart_cli_sample(void) {
    print("limb-sample: not built in this firmware (needs env:nano_r4_limb)\n");
}

#endif // LIMB_UART_DEV
