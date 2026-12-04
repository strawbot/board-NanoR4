// Board/limb_loader.c — binds Robot/io/stm_loader/node_loader (the limb-node image loader) to the
// Nano's limb UART (Board/limb_uart.c) and to the generated node images (Board/node_image.h).

#include "limb_loader.h"

#ifdef LIMB_UART_DEV

#include "node_loader.h"
#include "limb_uart.h"

#if __has_include("node_image.h")
#include "node_image.h" // node_stub[], node_app[], node_ram[] (+ _len), made by Scripts/gen_node_image.py; not committed
static const node_loader_image_t image = {
    .stub = node_stub, .stub_len = node_stub_len,
    .app = node_app, .app_len = node_app_len,
    .ram = node_ram, .ram_len = node_ram_len,
};
#define HAVE_NODE_IMAGE 1
#endif

static const node_loader_hw_t hw = {
    .loader_begin = limb_uart_loader_begin,
    .loader_end = limb_uart_loader_end,
    .loader_set_baud = limb_uart_loader_set_baud,
    .send = limb_uart_loader_send,
    .tx_complete = limb_uart_tx_complete_event,
    .set_rx_hook = limb_uart_set_rx_hook,
};

void limb_loader_init(void) {
    node_loader_bind_hw(&hw);
#ifdef HAVE_NODE_IMAGE
    node_loader_bind_image(&image);
#endif
}

#else // !LIMB_UART_DEV: the ldr words resolve but report that no loader UART is bound

void limb_loader_init(void) {}

#endif
