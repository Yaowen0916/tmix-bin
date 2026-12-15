/* MPU-PC98 (MPU-401 compatible UART) for RetroPC98.
 *
 * Guest surface (default jumper setting, relocatable in 800h steps):
 *   E0D0h  data   read: next RX byte / write: TX byte to host MIDI Out
 *   E0D2h  status read / command write
 * Status follows real MPU-401 polarity (this is what guest software polls):
 *   bit 7 = 0 when an RX byte is pending, 1 when the RX queue is empty
 *   bit 6 = 0 when the board is ready to accept a data/command byte
 * Commands: FFh reset (clears RX, leaves UART mode, replies FEh ACK),
 *           3Fh enter UART mode (replies FEh ACK). Other intelligent-mode
 *           commands are not modelled; they are logged and ignored.
 * IRQ: the board is wired to IRQ6 (PC-98 INT2 pin, vector INT 0Eh).
 * pc98.c raises IRQ6 from rt_poll while RX bytes are pending in UART mode;
 * guests that never unmask IRQ6 can simply poll the status port instead.
 *
 * Host side (Windows/WinMM): RETROPC98_MIDI_IN_DEVICE /
 * RETROPC98_MIDI_OUT_DEVICE name a device (exact match first, then
 * case-insensitive substring, e.g. "USB MIDI"); "None" disables that
 * direction. Defaults: In = None, Out = "USB MIDI" (silent if absent).
 * RETROPC98_MIDI_BASE (hex, C0D0h..F8D0h in 800h steps) moves the ports.
 * On non-Windows builds the guest surface still works (RX only via the
 * test injection below, TX counted and dropped), so headless tests run.
 *
 * Honest scope: the current RetroPC98 games (Rusty / Totsugeki! Mix /
 * Uncharted Waters II) are FM (YM2608) titles and never read this board.
 * It exists for future MIDI games / sequencers and for detection code
 * such as Princess Maker 2's E0D0h/E0D2h probe. */
#ifndef MPU_PC98_H
#define MPU_PC98_H

#include <stddef.h>
#include <stdint.h>

void mpu_pc98_init(void);
int mpu_pc98_is_port(uint16_t port);
uint8_t mpu_pc98_read(uint16_t port);          /* data or status port */
void mpu_pc98_write(uint16_t port, uint8_t value);
/* Called from rt_poll: requeues finished SysEx-in buffers and returns
 * nonzero when IRQ6 should be raised (RX pending in UART mode). */
int mpu_pc98_poll(void);
int mpu_pc98_rx_pending(void);
int mpu_pc98_uart_mode(void);
/* Test hook (also the WinMM callback path): queue host bytes for the guest. */
void mpu_pc98_inject_rx(const uint8_t *bytes, size_t count);
unsigned long mpu_pc98_tx_byte_count(void);    /* guest data-port writes */
unsigned long mpu_pc98_rx_byte_count(void);    /* bytes queued to guest */

#endif
