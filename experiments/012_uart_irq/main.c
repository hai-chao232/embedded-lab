#include "board_clock.h"
#include "board_console.h"

#include "stm32f4xx.h"

/*
 * Experiment 012: UART interrupt TX/RX -- the 011 echo loop with the CPU
 * asleep and the USART serviced by its interrupt vector.
 *
 * Hardware path (unchanged from 011): USART3, PD8 TX / PD9 RX, AF7, on-board
 * ST-LINK virtual COM port, 115200 8N1, no flow control. The platform's
 * hardware-only console layer configures pins and BRR; this file owns the
 * interrupt-driven receive and transmit paths.
 *
 *   PC terminal <--USB--> ST-LINK VCP <--> USART3 <--> USART3_IRQHandler()
 *                                                           |
 *                     RXNE/ORE/FE/NE/PE --> 1-byte mailbox --+--> main (WFI)
 *                     TXE / TC          --> write DR / done -+--> main (WFI)
 *
 * What changes versus 011:
 *   - 011 polled USART3->SR in a tight loop and its CPU was always awake.
 *   - 012 enables RXNEIE (+ PEIE) and TXEIE/TCIE, sets NVIC priority 1,
 *     and waits for events in __WFI(). Neither main nor the ISR busy-waits
 *     on TXE or RXNE.
 *   - The ISR now owns the hardware: it reads DR, records error flags,
 *     stores one received byte, and feeds the TX shift register.
 *
 * Buffering is still deliberately absent (that is 013): the RX side is a
 * single-byte mailbox and the TX side is one active job at a time. If the
 * mailbox is full when another byte arrives, the ISR has to read DR anyway
 * (otherwise the hardware would ORE) and counts the new byte as a software
 * drop. Main blocks -- sleeping in WFI -- between echo and status output
 * until the current TX job completes. 013 replaces both with ring buffers.
 *
 * TX job state machine (single producer: main, single consumer: ISR):
 *   main:   fill state; clear TXEIE/TCIE; set tx_busy; enable TXEIE
 *   ISR:    TXE -> write one byte; after the last byte clear TXEIE, set TCIE
 *   ISR:    TC  -> clear TCIE, clear tx_busy
 *   main:   wait in WFI until tx_busy == 0
 * TXEIE and TCIE are kept mutually exclusive. Handling TXE and TC using the
 * stale SR value from the top of the ISR would complete the job too early
 * (the last DR write clears TC), so the ISR re-reads SR before each step.
 *
 * Error policy is the same as 011, but now in the ISR: ORE/FE/NE/PE are
 * counted, ORed into uart_error_bits, the byte is discarded, LD3 stays lit
 * and the receiver keeps running. RXNEIE covers RXNE and ORE; PEIE covers
 * PE; FE/NE arrive together with RXNE in single-buffer mode. CR3.EIE is only
 * for DMA/multibuffer and is not used here.
 *
 * This experiment intentionally does not use printf(): the printf stack in
 * board_console_stdio.c is polled and synchronous, while 012 is about
 * interrupt-driven TX. It links only the hardware console layer, formats the
 * banner/status line with tiny local helpers, and writes explicit CRLF
 * because there is no _write() layer translating '\n'.
 *
 * Behaviour contract: see README "现象".
 */

/* LEDs on NUCLEO-F446ZE: LD1 green PB0, LD2 blue PB7, LD3 red PB14. */
#define LED_READY_PIN           (0U)   /* LD1: console ready                  */
#define LED_RX_PIN              (7U)   /* LD2: toggles on every processed byte*/
#define LED_ERROR_PIN           (14U)  /* LD3: any hardware RX error (sticky) */

#define STAT_COMMAND            (0x3FU) /* '?' */

#define UART_IRQ_PRIORITY       (1U)

#define UART_ERROR_MASK         (USART_SR_PE | USART_SR_FE | \
                                 USART_SR_NE | USART_SR_ORE)

#define STATUS_LINE_SIZE        (192U)

_Static_assert(BOARD_CONSOLE_BAUD_HZ == 115200U,
               "the banner text says 115200; update the banner with the baud rate");
_Static_assert(STATUS_LINE_SIZE >= 160U,
               "status buffer must hold the longest nine-counter line");

/* ------------------------------------------------------------------------- */
/* Shared data                                                                */
/* ------------------------------------------------------------------------- */

/*
 * Result of board_clock_init(). Read it in the debugger when LD3 is on:
 * it tells which step of the clock rebuild failed.
 */
static volatile board_clock_status_t clock_status;

/* Observables for the debugger / README acceptance. */
volatile uint32_t uart_rx_bytes;       /* good bytes accepted into the mailbox */
volatile uint32_t uart_rx_dropped;     /* good bytes lost: mailbox was full     */
volatile uint32_t uart_tx_bytes;       /* bytes written to USART3->DR by ISR    */
volatile uint32_t uart_stat_requests;  /* '?' commands handled by main          */
volatile uint32_t uart_last_byte;      /* last byte handed to main              */
volatile uint32_t uart_ore_count;      /* overrun error events                  */
volatile uint32_t uart_fe_count;       /* framing error events                  */
volatile uint32_t uart_ne_count;       /* noise error events                    */
volatile uint32_t uart_pe_count;       /* parity error events                   */
volatile uint32_t uart_error_bits;     /* OR of observed USART_SR error bits    */

/*
 * ISR -> main: single-byte mailbox. rx_pending is the hand-off flag; main
 * reads rx_byte and clears rx_pending under a brief PRIMASK section.
 */
static volatile uint32_t rx_pending;
static volatile uint8_t rx_byte;

/*
 * main -> ISR: one transmit job. tx_ptr/tx_remaining are shared with the ISR;
 * tx_busy is the completion hand-off back to main. All buffers pointed to by
 * tx_ptr must stay alive and unchanged until tx_busy clears.
 */
static const uint8_t *volatile tx_ptr;
static volatile uint32_t tx_remaining;
static volatile uint32_t tx_busy;

static uint8_t echo_byte;
static char status_line[STATUS_LINE_SIZE];

static const uint8_t start_banner[] =
    "\r\nexp012: USART3 IRQ echo @115200 8N1; send '?' for stats\r\n";

/* ------------------------------------------------------------------------- */
/* Small helpers                                                              */
/* ------------------------------------------------------------------------- */

/*
 * Toggle one GPIOB LED with BSRR. Reading ODR only chooses which half of
 * BSRR to write; the write itself is atomic (the 005-012 convention).
 */
static void led_toggle(uint32_t pin)
{
    if ((GPIOB->ODR & (1U << pin)) != 0U)
    {
        GPIOB->BSRR = (1U << (pin + 16U));
    }
    else
    {
        GPIOB->BSRR = (1U << pin);
    }
}

/* ------------------------------------------------------------------------- */
/* Tiny text builder (no stdio / no heap)                                     */
/* ------------------------------------------------------------------------- */

static uint32_t line_append_str(char *buf, uint32_t len, uint32_t cap,
                                const char *text)
{
    while ((*text != '\0') && ((len + 1U) < cap))
    {
        buf[len] = *text;
        ++len;
        ++text;
    }

    buf[len] = '\0';
    return len;
}

static uint32_t line_append_u32(char *buf, uint32_t len, uint32_t cap,
                                uint32_t value)
{
    char digits[10];
    uint32_t count = 0U;

    do
    {
        digits[count] = (char)('0' + (value % 10U));
        ++count;
        value /= 10U;
    } while (value != 0U);

    while ((count > 0U) && ((len + 1U) < cap))
    {
        --count;
        buf[len] = digits[count];
        ++len;
    }

    buf[len] = '\0';
    return len;
}

static uint32_t line_append_hex_u32(char *buf, uint32_t len, uint32_t cap,
                                    uint32_t value)
{
    static const char hex[] = "0123456789ABCDEF";
    uint32_t started = 0U;

    for (int32_t shift = 28; shift >= 0; shift -= 4)
    {
        uint32_t nibble = (value >> (uint32_t)shift) & 0xFU;

        if ((nibble != 0U) || (started != 0U) || (shift == 0))
        {
            started = 1U;

            if ((len + 1U) < cap)
            {
                buf[len] = hex[nibble];
                ++len;
            }
        }
    }

    buf[len] = '\0';
    return len;
}

/*
 * Build the status line with a consistent snapshot of the counters. The
 * snapshot is taken with interrupts masked so the ISR cannot change the
 * counters in the middle of the copy. The 'tx' value is "bytes written before
 * this status line is sent"; the status line's own bytes are transmitted
 * afterwards by the TX ISR.
 */
static uint32_t build_status_line(char *buf, uint32_t cap)
{
    uint32_t len = 0U;
    uint32_t rx;
    uint32_t drop;
    uint32_t tx;
    uint32_t stat;
    uint32_t ore;
    uint32_t fe;
    uint32_t ne;
    uint32_t pe;
    uint32_t err;

    if (cap == 0U)
    {
        return 0U;
    }

    __disable_irq();
    rx = uart_rx_bytes;
    drop = uart_rx_dropped;
    tx = uart_tx_bytes;
    stat = uart_stat_requests;
    ore = uart_ore_count;
    fe = uart_fe_count;
    ne = uart_ne_count;
    pe = uart_pe_count;
    err = uart_error_bits;
    __enable_irq();

    buf[0] = '\0';

    len = line_append_str(buf, len, cap, "\r\nSTAT rx=");
    len = line_append_u32(buf, len, cap, rx);
    len = line_append_str(buf, len, cap, " drop=");
    len = line_append_u32(buf, len, cap, drop);
    len = line_append_str(buf, len, cap, " tx=");
    len = line_append_u32(buf, len, cap, tx);
    len = line_append_str(buf, len, cap, " stat=");
    len = line_append_u32(buf, len, cap, stat);
    len = line_append_str(buf, len, cap, " ORE=");
    len = line_append_u32(buf, len, cap, ore);
    len = line_append_str(buf, len, cap, " FE=");
    len = line_append_u32(buf, len, cap, fe);
    len = line_append_str(buf, len, cap, " NE=");
    len = line_append_u32(buf, len, cap, ne);
    len = line_append_str(buf, len, cap, " PE=");
    len = line_append_u32(buf, len, cap, pe);
    len = line_append_str(buf, len, cap, " err=0x");
    len = line_append_hex_u32(buf, len, cap, err);
    len = line_append_str(buf, len, cap, "\r\n");

    return len;
}

/* ------------------------------------------------------------------------- */
/* Interrupt-driven TX (single job)                                           */
/* ------------------------------------------------------------------------- */

static void uart_tx_start(const uint8_t *buf, uint32_t len)
{
    /*
     * The caller must ensure the previous job is complete. Clearing the
     * enables first prevents a stale TXE/TC request from touching the state
     * while it is being replaced.
     */
    USART3->CR1 &= ~(USART_CR1_TXEIE | USART_CR1_TCIE);

    tx_ptr = buf;
    tx_remaining = len;
    tx_busy = 1U;

    if (len != 0U)
    {
        __DSB();
        USART3->CR1 |= USART_CR1_TXEIE;
    }
    else
    {
        tx_busy = 0U;
    }
}

/*
 * Sleep until the TX ISR has seen TC for the current job. The check/WFI
 * sequence masks interrupts only around the check so a completion that
 * arrives between the check and WFI cannot be missed (the 008/010 pattern).
 */
static void uart_tx_wait(void)
{
    while (tx_busy != 0U)
    {
        __disable_irq();

        if (tx_busy != 0U)
        {
            __WFI();
        }

        __enable_irq();
    }
}

/* ------------------------------------------------------------------------- */
/* Interrupt-driven RX (single-byte mailbox)                                  */
/* ------------------------------------------------------------------------- */

/*
 * Sleep until the RX ISR has deposited a byte. Error events without a byte
 * only wake the CPU (through the USART interrupt) and do not leave the loop.
 */
static void uart_wait_for_rx(void)
{
    while (rx_pending == 0U)
    {
        __disable_irq();

        if (rx_pending == 0U)
        {
            __WFI();
        }

        __enable_irq();
    }
}

static uint32_t uart_take_rx(void)
{
    uint32_t byte;

    __disable_irq();
    byte = rx_byte;
    rx_pending = 0U;
    __enable_irq();

    return byte;
}

/* ------------------------------------------------------------------------- */
/* USART3 interrupt: RXNE/errors + TXE/TC                                      */
/* ------------------------------------------------------------------------- */

void USART3_IRQHandler(void)
{
    uint32_t sr = USART3->SR;
    uint32_t errors = sr & UART_ERROR_MASK;

    if (errors != 0U)
    {
        if ((errors & USART_SR_ORE) != 0U)
        {
            ++uart_ore_count;
        }

        if ((errors & USART_SR_FE) != 0U)
        {
            ++uart_fe_count;
        }

        if ((errors & USART_SR_NE) != 0U)
        {
            ++uart_ne_count;
        }

        if ((errors & USART_SR_PE) != 0U)
        {
            ++uart_pe_count;
        }

        uart_error_bits |= errors;

        /* SR was read above; this DR read clears RXNE and the error flags. */
        (void)USART3->DR;

        GPIOB->BSRR = (1U << LED_ERROR_PIN);
    }
    else if ((sr & USART_SR_RXNE) != 0U)
    {
        uint8_t byte = (uint8_t)USART3->DR;

        if (rx_pending == 0U)
        {
            rx_byte = byte;
            rx_pending = 1U;
            ++uart_rx_bytes;
        }
        else
        {
            /*
             * Main has not consumed the previous byte yet. DR must still be
             * read (done above) or the receiver would set ORE; count this
             * byte as a software drop. 013's ring buffer removes this limit.
             */
            ++uart_rx_dropped;
        }
    }

    /*
     * TX engine. TXEIE and TCIE are mutually exclusive. Re-read SR for each
     * step: the DR write that queues the last byte clears TC, so a TC flag
     * captured at the top of the ISR would be stale by the time the last byte
     * is queued.
     */
    if ((USART3->CR1 & USART_CR1_TXEIE) != 0U)
    {
        uint32_t sr_tx = USART3->SR;

        if ((sr_tx & USART_SR_TXE) != 0U)
        {
            USART3->DR = *tx_ptr;
            ++tx_ptr;
            --tx_remaining;
            ++uart_tx_bytes;

            if (tx_remaining == 0U)
            {
                USART3->CR1 = (USART3->CR1 & ~USART_CR1_TXEIE)
                            | USART_CR1_TCIE;
            }
        }
    }
    else if ((USART3->CR1 & USART_CR1_TCIE) != 0U)
    {
        uint32_t sr_tx = USART3->SR;

        if ((sr_tx & USART_SR_TC) != 0U)
        {
            USART3->CR1 &= ~USART_CR1_TCIE;
            tx_busy = 0U;
        }
    }
}

/* ------------------------------------------------------------------------- */
/* main                                                                       */
/* ------------------------------------------------------------------------- */

int main(void)
{
    /* Clock checkpoint first: BRR and WFI timing depend on PCLK1 = 45 MHz. */
    clock_status = board_clock_init();

    /* GPIOB holds LD1 (PB0), LD2 (PB7) and LD3 (PB14). */
    RCC->AHB1ENR |= RCC_AHB1ENR_GPIOBEN;
    (void)(RCC->AHB1ENR & RCC_AHB1ENR_GPIOBEN);

    GPIOB->MODER &= ~((3U << (LED_READY_PIN * 2U))
                    | (3U << (LED_RX_PIN * 2U))
                    | (3U << (LED_ERROR_PIN * 2U)));
    GPIOB->MODER |=  ((1U << (LED_READY_PIN * 2U))
                    | (1U << (LED_RX_PIN * 2U))
                    | (1U << (LED_ERROR_PIN * 2U)));
    GPIOB->OTYPER &= ~((1U << LED_READY_PIN)
                     | (1U << LED_RX_PIN)
                     | (1U << LED_ERROR_PIN));
    GPIOB->OSPEEDR &= ~((3U << (LED_READY_PIN * 2U))
                      | (3U << (LED_RX_PIN * 2U))
                      | (3U << (LED_ERROR_PIN * 2U)));
    GPIOB->PUPDR &= ~((3U << (LED_READY_PIN * 2U))
                    | (3U << (LED_RX_PIN * 2U))
                    | (3U << (LED_ERROR_PIN * 2U)));

    /* All LEDs off before anything else happens. */
    GPIOB->BSRR = (1U << (LED_READY_PIN + 16U))
                | (1U << (LED_RX_PIN + 16U))
                | (1U << (LED_ERROR_PIN + 16U));

    if (clock_status != BOARD_CLOCK_OK)
    {
        /* Same failure contract as 005-011: LD3 lit, console not started. */
        GPIOB->BSRR = (1U << LED_ERROR_PIN);

        while (1)
        {
            __WFI();
        }
    }

    /*
     * Setup runs with interrupts masked so the USART cannot fire before all
     * hand-off state and NVIC priorities are initialized.
     */
    __disable_irq();

    board_console_hw_init();

    uart_rx_bytes      = 0U;
    uart_rx_dropped    = 0U;
    uart_tx_bytes      = 0U;
    uart_stat_requests = 0U;
    uart_last_byte     = 0U;
    uart_ore_count     = 0U;
    uart_fe_count      = 0U;
    uart_ne_count      = 0U;
    uart_pe_count      = 0U;
    uart_error_bits    = 0U;
    rx_pending         = 0U;
    rx_byte            = 0U;
    tx_ptr             = 0;
    tx_remaining       = 0U;
    tx_busy            = 0U;

    /*
     * RXNEIE covers RXNE and ORE; PEIE covers a parity error (PCE is 0 in
     * 8N1, so it is a defensive enable); FE/NE accompany RXNE in single-buffer
     * mode. TXEIE/TCIE are enabled only while a transmit job is active.
     */
    USART3->CR1 &= ~(USART_CR1_TXEIE | USART_CR1_TCIE);
    USART3->CR1 |= USART_CR1_RXNEIE | USART_CR1_PEIE;

    NVIC_SetPriority(USART3_IRQn, UART_IRQ_PRIORITY);
    NVIC_ClearPendingIRQ(USART3_IRQn);
    NVIC_EnableIRQ(USART3_IRQn);

    __DSB();
    __enable_irq();

    /* LD1 on = interrupt console ready. Banner is sent by the TX ISR. */
    GPIOB->BSRR = (1U << LED_READY_PIN);
    uart_tx_start(start_banner, (uint32_t)(sizeof(start_banner) - 1U));
    uart_tx_wait();

    for (;;)
    {
        uint32_t byte;
        uint32_t len;

        /* Sleep until the RX ISR deposits a byte in the mailbox. */
        uart_wait_for_rx();
        byte = uart_take_rx();

        uart_last_byte = byte;
        led_toggle(LED_RX_PIN);

        /* Echo the raw byte; then optionally send the status line. */
        echo_byte = (uint8_t)byte;
        uart_tx_start(&echo_byte, 1U);
        uart_tx_wait();

        if (byte == STAT_COMMAND)
        {
            ++uart_stat_requests;
            len = build_status_line(status_line,
                                    (uint32_t)sizeof(status_line));
            uart_tx_start((const uint8_t *)status_line, len);
            uart_tx_wait();
        }
    }
}
