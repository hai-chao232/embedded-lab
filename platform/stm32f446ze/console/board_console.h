/*
 * platform/stm32f446ze/console/board_console.h
 *
 * NUCLEO-F446ZE console: USART3 (PD8/PD9, AF7) to the on-board ST-LINK
 * Virtual COM Port. 115200 baud, 8 data bits, no parity, 1 stop bit (8N1),
 * no hardware flow control.
 *
 * The module is split in two layers so experiments can choose how much they
 * want:
 *   - board_console_hw_init() configures GPIOD, USART3 and BRR from the real
 *     APB1 clock (board_clock_pclk1_hz()) and enables TX/RX. It does NOT touch
 *     stdio, printf or the heap. 012 (interrupt UART) uses this and drives the
 *     USART with its own RXNE/TXE/TC interrupts.
 *   - board_console_init() calls board_console_hw_init() and makes stdout
 *     unbuffered, so printf() can be used without a heap buffer. This is the
 *     printf-ready stack used by 011.
 *   - board_console_putc() polls TXE and writes USART3->DR (raw TX).
 *   - _write(), in board_console_stdio.c, retargets newlib stdout/stderr to
 *     USART3 and translates '\n' to CRLF for a serial terminal.
 *
 * RX is intentionally left to the experiments: 011 polls RXNE and handles
 * ORE/FE/NE/PE itself; 012 owns RXNE/TXE/TC in its own USART3_IRQHandler.
 * Later experiments build buffered/DMA receive paths on the same initialized
 * USART3.
 *
 * Call board_console_hw_init() (012+) or board_console_init() (011) after
 * board_clock_init() succeeded (the baud divider is derived from PCLK1 =
 * 45 MHz); when using printf, call board_console_init() before the first
 * printf().
 */

#ifndef BOARD_CONSOLE_H
#define BOARD_CONSOLE_H

#include <stdint.h>

/* Nominal line rate. BRR is computed from PCLK1 at runtime. */
#define BOARD_CONSOLE_BAUD_HZ (115200U)

/*
 * Hardware-only setup: PD8 (USART3_TX) / PD9 (USART3_RX), USART3 clock, BRR
 * from the real PCLK1, and UE/TE/RE. No stdio and no heap are touched.
 * Requires the platform clock baseline (PCLK1 = 45 MHz) to be active.
 */
void board_console_hw_init(void);

/*
 * Hardware setup above plus setvbuf(stdout, NULL, _IONBF, 0). Use this when
 * the experiment drives printf through the newlib _write retarget (011).
 */
void board_console_init(void);

/*
 * Send one raw byte, polling TXE. Does not wait for TC: the byte is in the
 * transmit register when this returns and will be shifted out by hardware.
 * '\n' is NOT translated here; only the printf/_write path does CRLF.
 */
void board_console_putc(char c);

#endif /* BOARD_CONSOLE_H */
