// Board/limb_loader.h — Nano glue for Robot/io/stm_loader/node_loader (words ldr-go, ldr2-go, ...).
// Binds the limb UART and the generated node images; call once from hal_entry after limb_uart_init().
#ifndef BOARD_LIMB_LOADER_H
#define BOARD_LIMB_LOADER_H

void limb_loader_init(void);

#endif
