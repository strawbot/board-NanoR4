// Board/limb_bleed.c — see limb_bleed.h.

#include "limb_bleed.h"

#include "cli.h"
#include "printers.h"

#ifdef LIMB_UART_DEV

#include "hal_data.h"
#include "r_ioport.h"

#define LIMB_BLEED_PIN BSP_IO_PORT_01_PIN_12 // D10, P112

// 0 = Muscle (bleed off), 1 = Coms (bleed on all the time), 2 = Coms gated (bleed on only while
// this controller is transmitting, off for the reply). The pin itself is the truth for 0 and 1.
static uint8_t g_mode;

void limb_bleed_init(void) {
    // Level first, then direction: the pin comes up low and stays low.
    R_IOPORT_PinCfg(&g_ioport_ctrl, LIMB_BLEED_PIN,
        (uint32_t)IOPORT_CFG_PORT_DIRECTION_OUTPUT | (uint32_t)IOPORT_CFG_PORT_OUTPUT_LOW);
#ifdef LIMB_ONE_WIRE
    g_mode = 2U; // gated: TRANSMIT_IN low at boot, high only while transmitting
#else
    g_mode = 0U;
#endif
}

static void bleed_pin(bool on) {
    R_IOPORT_PinWrite(&g_ioport_ctrl, LIMB_BLEED_PIN, on ? BSP_IO_LEVEL_HIGH : BSP_IO_LEVEL_LOW);
}

void limb_bleed_set_mode(uint8_t mode) {
    g_mode = (mode > 2U) ? 2U : mode;
#ifdef LIMB_ONE_WIRE
    g_mode = 2U; // D10 is TRANSMIT_IN on the one-wire front end: high for every frame, nothing else
#endif
    bleed_pin(g_mode == 1U); // gated mode starts with the bleed off: it only comes on to transmit
}

void limb_bleed_set_coms(bool coms) { limb_bleed_set_mode(coms ? 1U : 0U); }

bool limb_bleed_is_coms(void) { return g_mode != 0U; }

uint8_t limb_bleed_mode(void) { return g_mode; }

void limb_bleed_tx_begin(void) {
    if (g_mode == 2U) { bleed_pin(true); }
}

void limb_bleed_tx_end(void) {
    if (g_mode == 2U) { bleed_pin(false); }
}

#else // !LIMB_UART_DEV

void limb_bleed_init(void) {}
void limb_bleed_set_mode(uint8_t mode) { (void)mode; }
void limb_bleed_set_coms(bool coms) { (void)coms; }
bool limb_bleed_is_coms(void) { return false; }
uint8_t limb_bleed_mode(void) { return 0U; }
void limb_bleed_tx_begin(void) {}
void limb_bleed_tx_end(void) {}

#endif // LIMB_UART_DEV

void limb_bleed_cli_set(void) {
#ifdef LIMB_UART_DEV
    limb_bleed_set_mode((uint8_t)ret());
    limb_bleed_cli_status();
#else
    (void)ret();
    print("limb-mode: not built in this firmware (needs env:nano_r4_limb)\n");
#endif
}

void limb_bleed_cli_status(void) {
#ifdef LIMB_UART_DEV
    switch (limb_bleed_mode()) {
    case 1U:  print("limb-mode: Coms (bleed on, D10 high)"); break;
    case 2U:  print("limb-mode: Coms, gated (bleed on only while transmitting)"); break;
    default:  print("limb-mode: Muscle (bleed off, D10 low)"); break;
    }
    printCr();
#else
    print("limb-mode: not built in this firmware (needs env:nano_r4_limb)\n");
#endif
}
