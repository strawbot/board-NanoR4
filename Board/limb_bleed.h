// Board/limb_bleed.h — the limb-bus port stage's Coms/Muscle switch.
//
// Nano D10 (P112) gates an N-FET that connects a bleed resistor (4.7 kohm) across the
// limb bus (limb_board/bench_bringup/BRINGUP_PLAN.md, Stage 2, "Controller port stage").
//   Coms   (1): bleed ON  -- gives the bus a defined DC load so the falling edge of each
//                            current pulse is quick; the sense baseline rises a little.
//   Muscle (0): bleed OFF -- no extra load while the limbs drive their muscle wires.
// The gate has its own 100 kohm pulldown, so the bleed is off whenever D10 is not driven.
//
// Real only in env:nano_r4_limb (LIMB_UART_DEV); inert elsewhere, like limb_uart.c.

#ifndef BOARD_LIMB_BLEED_H
#define BOARD_LIMB_BLEED_H

#include <stdbool.h>
#include <stdint.h>

// Claim P112 as a plain GPIO output and start in Muscle mode (bleed off). Call from
// hal_entry after the scheduler is up. P112 was the adc_sync scope marker; that is no
// longer started (see hal_entry.c), so nothing else drives it.
void limb_bleed_init(void);

void limb_bleed_set_coms(bool coms); // true = Coms (bleed on), false = Muscle (bleed off)
bool limb_bleed_is_coms(void);       // any Coms mode (1 or 2)

// Mode 2, "Coms gated": the bleed is on only while this controller transmits (it speeds the
// bus's falling edge) and off for the node's reply, so the reply's sense baseline is ~0 instead
// of the bleed's ~4 mA. limb_uart.c calls tx_begin / tx_end around each transmission; both do
// nothing in modes 0 and 1.
void limb_bleed_set_mode(uint8_t mode); // 0 Muscle, 1 Coms, 2 Coms gated
uint8_t limb_bleed_mode(void);
void limb_bleed_tx_begin(void);
void limb_bleed_tx_end(void);

// CLI words.
void limb_bleed_cli_set(void);       // limb-mode   ( n -- )  0 = Muscle, 1 = Coms, 2 = Coms gated
void limb_bleed_cli_status(void);    // limb-mode?  ( -- )    print the current mode

#endif // BOARD_LIMB_BLEED_H
