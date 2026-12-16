/*
 * platform/stm32f446ze/console/board_console_stdio.c
 *
 * printf() stack for the USART3 / ST-LINK VCP console:
 *   - board_console_init(): hardware setup + unbuffered stdout;
 *   - _write(): newlib retarget, LF -> CRLF, raw bytes through
 *     board_console_putc() (polled TXE).
 *
 * This file is deliberately separate from board_console.c. Experiments that
 * do not use printf (012 uses its own interrupt TX/RX) link only the
 * hardware layer and do not pull newlib stdio or the nosys syscall stubs into
 * their firmware.
 */

#include "board_console.h"

#include <stdio.h>
#include <sys/unistd.h>

void board_console_init(void)
{
    board_console_hw_init();

    /*
     * printf() through newlib uses stdout. Make it unbuffered so a line is
     * visible immediately and no heap buffer has to be allocated by
     * __smakebuf_r()/_malloc_r(). Must happen before the first printf().
     */
    (void)setvbuf(stdout, NULL, _IONBF, 0);
}

/*
 * Newlib retarget for printf()/fprintf(stdout/stderr).
 *
 * stdout is unbuffered (set up in board_console_init()), so newlib normally
 * calls this once per character. '\n' is expanded to CRLF because serial
 * terminals need the carriage return; board_console_putc() stays raw.
 *
 * The function returns the number of input bytes consumed, which is what
 * newlib's stdio expects. It is intentionally not reentrant-safe against
 * other writers of USART3 and never disables interrupts: the 011 console
 * output comes from the single main loop.
 */
int _write(int fd, const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;

    (void)fd;

    for (size_t i = 0U; i < len; ++i)
    {
        if (p[i] == (uint8_t)'\n')
        {
            board_console_putc('\r');
        }

        board_console_putc((char)p[i]);
    }

    return (int)len;
}
