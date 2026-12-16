#include "board_clock.h"
#include "board_console.h"

#include "fifo.h"

#include "stm32f4xx.h"

/*
 * Experiment 013: UART ring buffer -- RX and TX FIFOs between the USART3
 * interrupt and main, so bursts no longer collide with a one-byte mailbox
 * and main no longer waits for each transmit job to finish.
 *
 * Hardware path (unchanged from 011/012): USART3, PD8 TX / PD9 RX, AF7,
 * on-board ST-LINK virtual COM port, 115200 8N1, no flow control. The
 * platform hardware-only console layer configures pins and BRR; this file
 * owns the interrupt binding and the two ring buffers.
 *
 *   PC terminal <--USB--> ST-LINK VCP <--PD8/PD9--> USART3
 *                                                       |
 *                    RXNE/ORE/FE/NE/PE --> USART3_IRQHandler --> fifo_push(rx_fifo)
 *                    TXE               --> USART3_IRQHandler --> fifo_pop(tx_fifo)
 *                                                       |
 *                                     main: fifo_pop(rx_fifo) ... fifo_push(tx_fifo)
 *
 * versus 012:
 *   - RX was a single-byte mailbox and main processed one byte per WFI wake;
 *     now the ISR queues bytes into an RX ring buffer (128 B) and main drains
 *     the buffer at its own pace.
 *   - TX was one job at a time and main waited for TC of every job; now main
 *     appends bytes/status responses to a TX ring buffer (256 B), the TXE ISR
 *     drains it, and main returns immediately unless the FIFO is full. When
 *     full, main sleeps in WFI (not a busy wait) while the TX ISR frees space;
 *     the RX ISR keeps filling the RX FIFO meanwhile.
 *   - No TCIE is used: the USART is never disabled and main does not need to
 *     know when the last bit shifted out. TXEIE is enabled only while the TX
 *     FIFO has data; the ISR turns it off when the FIFO becomes empty.
 *
 * Both FIFOs are the pure, hardware-independent common/fifo component.
 * RX is single-producer (ISR) / single-consumer (main); TX is the reverse.
 * head/tail are volatile monotonic uint32_t indices, capacity is a power of
 * two, and the queues are lock-free for this SPSC use. No heap is used.
 *
 * Error policy is unchanged from 012: ORE/FE/NE/PE are counted in the ISR,
 * ORed into uart_error_bits, the byte is discarded, LD3 stays lit, and the
 * receiver keeps running. A full RX FIFO is a software drop (uart_rx_dropped)
 * and does not light LD3; hardware ORE (ISR late) is separate. RXNEIE covers
 * RXNE and ORE, PEIE covers PE, FE/NE arrive with RXNE in single-buffer mode;
 * CR3.EIE stays 0.
 *
 * The experiment still does not use printf: the console's printf layer is
 * synchronous and would blur the interrupt/FIFO lesson. The banner and the
 * '?' response are built with tiny local helpers and explicit CRLF; the
 * response is queued as one piece (echo '?' + status line) so ordering is
 * preserved and the '?' snapshot is taken before that response is enqueued.
 *
 * Behaviour contract: see README "现象".
 */

/* LEDs on NUCLEO-F446ZE: LD1 green PB0, LD2 blue PB7, LD3 red PB14. */
#define LED_READY_PIN           (0U)   /* LD1: console ready                  */
#define LED_RX_PIN              (7U)   /* LD2: toggles on every processed byte */
#define LED_ERROR_PIN           (14U)  /* LD3: any hardware RX error (sticky) */

#define STAT_COMMAND            (0x3FU) /* '?' */

#define UART_IRQ_PRIORITY       (1U)

#define UART_ERROR_MASK         (USART_SR_PE | USART_SR_FE | \
                                 USART_SR_NE | USART_SR_ORE)

/*
 * Buffer sizing is part of the experiment: the RX buffer absorbs incoming
 * bytes while main is busy or asleep, and the TX buffer holds queued output.
 * Both must be powers of two for common/fifo. 128 B RX is about 11 ms at
 * 115200 baud; 256 B TX holds one complete stats response (the longest
 * response is below 160 B) even when the queue is otherwise empty.
 */
#define RX_FIFO_SIZE            (128U)
#define TX_FIFO_SIZE            (256U)
#define RESPONSE_LINE_SIZE      (192U)

_Static_assert(BOARD_CONSOLE_BAUD_HZ == 115200U,
               "the banner text says 115200; update the banner with the baud rate");
_Static_assert((RX_FIFO_SIZE != 0U) &&
               ((RX_FIFO_SIZE & (RX_FIFO_SIZE - 1U)) == 0U),
               "RX FIFO capacity must be a non-zero power of two");
_Static_assert((TX_FIFO_SIZE != 0U) &&
               ((TX_FIFO_SIZE & (TX_FIFO_SIZE - 1U)) == 0U),
               "TX FIFO capacity must be a non-zero power of two");
_Static_assert((RX_FIFO_SIZE <= 999U) && (TX_FIFO_SIZE <= 999U),
               "STAT rxq/txq fields assume at most three digits");
_Static_assert(RESPONSE_LINE_SIZE >= 160U,
               "status buffer must hold the longest response line");
_Static_assert(TX_FIFO_SIZE >= RESPONSE_LINE_SIZE,
               "a complete status response must fit an empty TX FIFO");

/* ------------------------------------------------------------------------- */
/* Shared data                                                                */
/* ------------------------------------------------------------------------- */

/*
 * Result of board_clock_init(). Read it in the debugger when LD3 is on:
 * it tells which step of the clock rebuild failed.
 */
static volatile board_clock_status_t clock_status;

/* Observables for the debugger / README acceptance. */
volatile uint32_t uart_rx_bytes;       /* good bytes accepted into RX FIFO       */
volatile uint32_t uart_rx_dropped;     /* good bytes lost: RX FIFO was full      */
volatile uint32_t uart_tx_bytes;       /* bytes written to USART3->DR by the ISR */
volatile uint32_t uart_stat_requests;  /* '?' responses built by main            */
volatile uint32_t uart_last_byte;      /* last byte popped/processed by main     */
volatile uint32_t uart_ore_count;      /* overrun error events                   */
volatile uint32_t uart_fe_count;       /* framing error events                   */
volatile uint32_t uart_ne_count;       /* noise error events                     */
volatile uint32_t uart_pe_count;       /* parity error events                    */
volatile uint32_t uart_error_bits;     /* OR of observed USART_SR error bits     */

/* Storage and control blocks for the two SPSC byte FIFOs (see common/fifo.h). */
static volatile uint8_t rx_storage[RX_FIFO_SIZE];
static volatile uint8_t tx_storage[TX_FIFO_SIZE];
static fifo_t rx_fifo;
static fifo_t tx_fifo;

/* Scratch space for building one complete '?' response (echo + status line). */
static char response_line[RESPONSE_LINE_SIZE];

static const uint8_t start_banner[] =
    "\r\nexp013: USART3 ring buffer echo @115200 8N1; send '?' for stats\r\n";

/* ------------------------------------------------------------------------- */
/* Small helpers                                                              */
/* ------------------------------------------------------------------------- */

/*
 * Toggle one GPIOB LED with BSRR. Reading ODR only chooses which half of
 * BSRR to write; the write itself is atomic (the 005-013 convention).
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
 * Build the complete '?' response: the raw echo byte followed by an explicit
 * CRLF and the status line. Fields are frozen under PRIMASK before the
 * response is queued:
 *   rx   accepted into RX FIFO        drop  rejected: RX FIFO full
 *   tx   written to USART3->DR        stat  '?' responses built (includes this)
 *   rxq  bytes waiting in RX FIFO     txq   bytes waiting in TX FIFO
 *   ORE/FE/NE/PE hardware error events, err = cumulative error-bit mask
 * `tx`/`txq` do not include this response; the echo '?' is part of it.
 */
static uint32_t build_stats_response(char *buf, uint32_t cap)
{
    uint32_t len = 0U;
    uint32_t rx;
    uint32_t drop;
    uint32_t tx;
    uint32_t stat;
    uint32_t rxq;
    uint32_t txq;
    uint32_t ore;
    uint32_t fe;
    uint32_t ne;
    uint32_t pe;
    uint32_t err;

    if (cap < 2U)
    {
        return 0U;
    }

    __disable_irq();
    rx = uart_rx_bytes;
    drop = uart_rx_dropped;
    tx = uart_tx_bytes;
    stat = uart_stat_requests;
    rxq = fifo_used(&rx_fifo);
    txq = fifo_used(&tx_fifo);
    ore = uart_ore_count;
    fe = uart_fe_count;
    ne = uart_ne_count;
    pe = uart_pe_count;
    err = uart_error_bits;
    __enable_irq();

    buf[0] = (char)STAT_COMMAND;
    buf[1] = '\0';
    len = 1U;

    len = line_append_str(buf, len, cap, "\r\nSTAT rx=");
    len = line_append_u32(buf, len, cap, rx);
    len = line_append_str(buf, len, cap, " drop=");
    len = line_append_u32(buf, len, cap, drop);
    len = line_append_str(buf, len, cap, " tx=");
    len = line_append_u32(buf, len, cap, tx);
    len = line_append_str(buf, len, cap, " stat=");
    len = line_append_u32(buf, len, cap, stat);
    len = line_append_str(buf, len, cap, " rxq=");
    len = line_append_u32(buf, len, cap, rxq);
    len = line_append_str(buf, len, cap, " txq=");
    len = line_append_u32(buf, len, cap, txq);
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
/* Interrupt-driven TX through the TX FIFO                                    */
/* ------------------------------------------------------------------------- */

/*
 * Main is the only producer of tx_fifo and the only writer of TXEIE, except
 * for the ISR clearing TXEIE when the FIFO drains. The CR1 read-modify-write
 * is therefore done under PRIMASK so an RX/TX interrupt cannot land between
 * the load and the store and undo the bit. The ISR cannot be preempted by
 * main in return, so its CR1 update needs no matching critical section.
 */
static void uart_tx_kick(void)
{
    __disable_irq();
    USART3->CR1 |= USART_CR1_TXEIE;
    __enable_irq();
}

/*
 * Queue bytes into the TX FIFO. This returns as soon as the bytes are queued;
 * the TXE interrupt drains them. Only when the FIFO is full does main wait,
 * and it waits in WFI (the ISR is still free to run and free space).
 */
static void uart_tx_write(const uint8_t *buf, uint32_t len)
{
    uint32_t i = 0U;

    while (i < len)
    {
        if (fifo_push(&tx_fifo, buf[i]) != 0U)
        {
            ++i;
            uart_tx_kick();
            continue;
        }

        /*
         * FIFO full: its contents are non-empty, so enabling TXEIE guarantees
         * a drain. Mask interrupts, enable TXEIE, re-check the space (the ISR
         * may have drained since the failed push), then WFI if still full.
         * A pending TXE/RX interrupt always wakes WFI even with PRIMASK = 1;
         * after __enable_irq() the ISR runs and the loop retries.
         */
        __disable_irq();
        USART3->CR1 |= USART_CR1_TXEIE;

        if (fifo_free(&tx_fifo) == 0U)
        {
            __WFI();
        }

        __enable_irq();
    }
}

/* ------------------------------------------------------------------------- */
/* Interrupt-driven RX through the RX FIFO                                    */
/* ------------------------------------------------------------------------- */

/*
 * Sleep until the RX FIFO has at least one byte. TXE interrupts can wake the
 * CPU too (the ISR drains the TX FIFO and returns); if RX is still empty,
 * this loop simply sleeps again. The check/WFI window closes the lost-wakeup
 * race between an arriving byte and __WFI().
 */
static void uart_wait_for_rx(void)
{
    while (fifo_used(&rx_fifo) == 0U)
    {
        __disable_irq();

        if (fifo_used(&rx_fifo) == 0U)
        {
            __WFI();
        }

        __enable_irq();
    }
}

/* ------------------------------------------------------------------------- */
/* USART3 interrupt: RXNE/errors + TXE                                        */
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

        if (fifo_push(&rx_fifo, byte) != 0U)
        {
            ++uart_rx_bytes;
        }
        else
        {
            /*
             * RX FIFO full. DR must still be read (done above) or the
             * receiver would set hardware ORE; this is a software drop.
             */
            ++uart_rx_dropped;
        }
    }

    /*
     * TX FIFO drain. We only need TXE now (no TCIE): whenever the FIFO has
     * a byte, TXEIE is enabled and one byte is moved to DR per interrupt.
     * When the FIFO becomes empty, disable TXEIE so TXE=1 cannot storm.
     */
    if ((USART3->CR1 & USART_CR1_TXEIE) != 0U)
    {
        uint32_t sr_tx = USART3->SR;

        if ((sr_tx & USART_SR_TXE) != 0U)
        {
            uint8_t byte;

            if (fifo_pop(&tx_fifo, &byte) != 0U)
            {
                USART3->DR = byte;
                ++uart_tx_bytes;
            }

            if (fifo_used(&tx_fifo) == 0U)
            {
                USART3->CR1 &= ~USART_CR1_TXEIE;
            }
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
        /* Same failure contract as 005-012: LD3 lit, console not started. */
        GPIOB->BSRR = (1U << LED_ERROR_PIN);

        while (1)
        {
            __WFI();
        }
    }

    /*
     * Setup runs with interrupts masked so the USART cannot fire before the
     * FIFOs, counters and NVIC setup are ready.
     */
    __disable_irq();

    board_console_hw_init();
    fifo_init(&rx_fifo, rx_storage, RX_FIFO_SIZE);
    fifo_init(&tx_fifo, tx_storage, TX_FIFO_SIZE);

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

    /*
     * RXNEIE covers RXNE and ORE; PEIE covers a parity error (PCE is 0 in
     * 8N1, so it is a defensive enable); FE/NE accompany RXNE in single-buffer
     * mode. TXEIE is enabled only while the TX FIFO has data; TCIE is unused.
     */
    USART3->CR1 &= ~(USART_CR1_TXEIE | USART_CR1_TCIE);
    USART3->CR1 |= USART_CR1_RXNEIE | USART_CR1_PEIE;

    NVIC_SetPriority(USART3_IRQn, UART_IRQ_PRIORITY);
    NVIC_ClearPendingIRQ(USART3_IRQn);
    NVIC_EnableIRQ(USART3_IRQn);

    __DSB();
    __enable_irq();

    /* LD1 on = interrupt console ready. Banner is queued for the TX ISR. */
    GPIOB->BSRR = (1U << LED_READY_PIN);
    uart_tx_write(start_banner, (uint32_t)(sizeof(start_banner) - 1U));

    for (;;)
    {
        uint8_t byte;
        uint32_t len;

        /* Sleep until the RX FIFO has data, then drain it at our own pace. */
        uart_wait_for_rx();

        while (fifo_pop(&rx_fifo, &byte) != 0U)
        {
            uart_last_byte = byte;
            led_toggle(LED_RX_PIN);

            if (byte == STAT_COMMAND)
            {
                /*
                 * The response starts with the echoed '?' and is queued as
                 * one contiguous block; then the next RX byte is processed
                 * without waiting for it to leave the TX FIFO.
                 */
                ++uart_stat_requests;
                len = build_stats_response(response_line,
                                           (uint32_t)sizeof(response_line));
                uart_tx_write((const uint8_t *)response_line, len);
            }
            else
            {
                uart_tx_write(&byte, 1U);
            }
        }
    }
}
