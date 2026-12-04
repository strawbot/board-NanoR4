// Board/limb_loader.h — drive the STM32 ROM bootloader of a limb node over the limb bus.
//
// The node is put in its loader first (its `loader` CLI word, or nBOOT0=0 and a reset), then
// `ldr-go` sends the embedded node image (Board/node_image.h, made by Scripts/gen_node_image.py)
// blind and paced, ending with the option-byte commit that makes the node boot the new app.
// Replies are never read: see Robot/io/stm_loader/stm_loader.h.

#ifndef BOARD_LIMB_LOADER_H
#define BOARD_LIMB_LOADER_H

void limb_loader_cli_go(void);     // ldr-go  ( -- ) run the whole sequence in the background
void limb_loader_cli_go2(void);    // ldr2-go ( -- ) two-stage load: RAM mini-loader via the ROM loader (blind), then acknowledged, CRC-checked transfer
void limb_loader_cli_commit(void); // ldr-commit ( -- ) sync + the option-byte write only, no erase/image (retry of the final step)
void limb_loader_cli_ramtest(void); // ldr-ramtest ( -- ) bench diagnostic: send the commit block to RAM 0x20005000 instead
void limb_loader_cli_sync(void); // ldr-sync ( -- ) bench diagnostic: only the 0x7F autobaud bytes
void limb_loader_cli_baud(void); // ldr-baud ( n -- ) set the loader-session baud (bench)
void limb_loader_cli_status(void); // ldr-status ( -- )

#endif
