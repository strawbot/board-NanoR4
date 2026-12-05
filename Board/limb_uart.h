// Board/limb_uart.h — Nano R4 pin/peripheral shim for Robot/io/limb_bus.

#ifndef BOARD_LIMB_UART_H
#define BOARD_LIMB_UART_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "tea.h" // Event
#include "limb_bus.h"

// Fires once the most recent send's bytes have all actually gone out on
// the wire -- not an ack, just "the TX buffer is free to reuse." See
// limb_uart.c's own comment and limb_fw_test.c's pipelined-chunk CLI
// word, the reason this exists. Always safe to call when()/never() on;
// limb_uart_init() leaves it at no_action by default so an unrelated
// send (e.g. a plain limb-ping) firing it is harmless.
extern Event limb_uart_tx_complete_event;

// The Nano's one limb bus (valid in env:nano_r4_limb; other environments never use it).
limb_bus_t *limb_uart_bus(void);

// limb_uart_init — reconfigure D11/D12 (P109/P110) for SCI9, open the UART
// at LIMB_UART_BAUD (limb_uart.c), and bind it to limb_bus. Call
// from hal_entry, after g_hal_init(). D11 must not also be claimed by
// sr595_hw in this build -- see platformio.ini's env:nano_r4_limb.
void limb_uart_init(void);

// limb_uart_cli_status — CLI word: print the stored R_SCI_UART_BaudCalculate
// / R_SCI_UART_Open error codes (0 = FSP_SUCCESS) from the last
// limb_uart_init() call.
void limb_uart_cli_status(void);

// limb_uart_cli_sample — CLI word limb-sample: count D12 (P110) edges over ~2 ms (bench diagnostic).
void limb_uart_cli_sample(void);

// limb_uart_cli_txsample — CLI word limb-txsample: send 8x 0x55 and watch D12 over the frame (bench diagnostic).
void limb_uart_cli_txsample(void);

// limb_uart_cli_set_baud — CLI word limb-baud ( n -- ): reopen SCI9 at n baud (bench; node must match).
void limb_uart_cli_set_baud(void);

// ROM-loader mode: reopen SCI9 at the bus baud with EVEN parity and the receiver off, send raw
// bytes (limb_uart_tx_complete_event fires per send), and reopen normally when done. The bleed
// follows the current limb-mode as usual. begin returns false if a send is still in flight.
bool limb_uart_loader_begin(void);
void limb_uart_loader_send(const uint8_t *buf, size_t len);
void limb_uart_loader_end(void);
void limb_uart_loader_set_baud(uint32_t baud); // loader-session baud (default LIMB_LOADER_BAUD, 50000); takes effect at the next begin

// Send raw bytes on the bus UART in normal bus mode (limb_uart_loader_send, after limb_uart_loader_end) and
// receive the reply bytes through a hook (called from an action, not an interrupt) instead of limb_bus.
// NULL restores limb_bus. For the RAM-loader session (Board/limb_loader.c).
void limb_uart_set_rx_hook(void (*hook)(uint8_t));

#endif // BOARD_LIMB_UART_H
