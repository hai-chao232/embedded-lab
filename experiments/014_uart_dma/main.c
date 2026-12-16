#include "board_clock.h"
#include "board_console.h"

#include "fifo.h"

#include "stm32f4xx.h"

/*
 * Experiment 014: UART DMA -- USART3 RX/TX move bytes with DMA1, while the
 * common/fifo ring buffers decouple the DMA events from main.
 *
 * Hardware path (unchanged since 011): USART3, PD8 TX / PD9 RX, AF7, on-board
 * ST-LINK virtual COM port, 115200 8N1, no flow control.
 *
 *   PC terminal <--USB--> ST-LINK VCP <--PD8/PD9--> USART3
 *
 *   RX: USART3 DR --DMA1 Stream 1 Ch4--> rx_dma_buffer[2][128]
 *                                      | IDLE line / DMA TC
 *                                      v
 *                         software rx_fifo[256] --> main
 *   TX: main -> software tx_fifo[256] --DMA1 Stream 3 Ch4--> USART3 DR
 *                                      (normal mode, one contiguous chunk
 *                                       at a time; DMA TC starts the next)
 *
 * Why this shape:
 *   - USART3_RX is DMA1 Stream 1 Channel 4 and USART3_TX is DMA1 Stream 3
 *     Channel 4 (RM0390 Table 28). USART3_TX is also listed on Stream 4
 *     Channel 7; only one of the two mappings is used here.
 *   - NVIC lines: USART3 IRQ39, DMA1 Stream1 IRQ12, DMA1 Stream3 IRQ14.
 *     All three run at priority 1; equal priority is deliberate because the
 *     USART IDLE and Stream-1 TC handlers share the RX producer side.
 *   - DMA RX uses normal mode, not circular mode. Two 128-byte buffers
 *     alternate: a chunk ends at 128 bytes (DMA TC) or earlier when the PC
 *     stops sending (USART IDLE). On TC the ISR first points the stream at
 *     the other buffer and rearms it, and only then copies the completed
 *     buffer into common/fifo. The completed buffer cannot be overwritten
 *     until the other one fills (~11 ms at 115200), which is far longer
 *     than the copy. This avoids circular-DMA position/wrap arithmetic and
 *     keeps the hardware rearm gap to a few register writes. An IDLE event
 *     publishes only the part of the current buffer that the DMA has
 *     actually filled. (A circular RX buffer is a natural next extension.)
 *   - DMA TX reads directly from the tx_fifo storage. A DMA transfer is
 *     limited to the contiguous run from the FIFO tail to the end of the
 *     storage. When it completes (DMA TC), the ISR advances the FIFO tail by
 *     that chunk and starts another transfer if data is still queued. There
 *     is no per-byte copy into a staging buffer. A chunk that is being moved
 *     by DMA still counts as occupied in tx_fifo (the tail advances only at
 *     DMA TC), so main can never overwrite bytes the DMA has not finished
 *     reading.
 *   - No USART RXNEIE, TXEIE or TCIE is enabled. The USART3 interrupt is used
 *     only for IDLE (bus idle after a burst) and to sample line error flags.
 *     DMA1 Stream 1 and Stream 3 interrupts report RX TC and TX TC/errors.
 *
 * Error policy:
 *   - USART line errors (ORE/FE/NE/PE) are sampled in USART3_IRQHandler when
 *     it runs for IDLE. Both DMA and the IDLE handler touch DR; enabling
 *     per-byte error interrupts (PEIE/EIE) would add a competing DR reader,
 *     so they stay off in 014. The counters and err bitmask therefore count
 *     error-flag observations at IDLE boundaries, not individual bad bytes,
 *     and DMA-delivered bytes are not retroactively discarded. See README.
 *   - A USART3 overrun requires the DMA/RDR path to be stalled. With DMA
 *     enabled, ORE is much rarer than in 012/013; the same sampling rule
 *     applies.
 *   - DMA stream errors (TE/DME/FE) are sticky in uart_dma_error_bits, light
 *     LD3, disable the affected stream and stop that direction. TX DMA
 *     errors also make uart_tx_write() return instead of waiting forever.
 *   - A full software RX FIFO discards the newly published byte and counts
 *     uart_rx_dropped; the software FIFO never overwrites older bytes.
 *   - Clock failure keeps the 005-013 contract: LD3 on, console not started.
 *
 * Behaviour contract and acceptance: see README "现象" and "验收".
 */

/* LEDs on NUCLEO-F446ZE: LD1 green PB0, LD2 blue PB7, LD3 red PB14. */
#define LED_READY_PIN           (0U)   /* LD1: console ready                  */
#define LED_RX_PIN              (7U)   /* LD2: toggles on every processed byte */
#define LED_ERROR_PIN           (14U)  /* LD3: line/DMA error (sticky)        */

#define STAT_COMMAND            (0x3FU) /* '?' */

#define UART_IRQ_PRIORITY       (1U)
#define DMA_IRQ_PRIORITY        (1U)

/*
 * RM0390 Table 28, DMA1 request mapping:
 *   Channel 4 / Stream 1 = USART3_RX
 *   Channel 4 / Stream 3 = USART3_TX
 * (Stream 4 / Channel 7 is the alternate USART3_TX mapping; unused here.)
 */
#define USART3_RX_DMA_CHANNEL   (4U)
#define USART3_TX_DMA_CHANNEL   (4U)

#define UART_ERROR_MASK         (USART_SR_PE | USART_SR_FE | \
                                 USART_SR_NE | USART_SR_ORE)

/*
 * RX_DMA_SIZE is the linear landing buffer for one DMA transfer. A shorter
 * burst is published when USART IDLE fires; a longer one is published on
 * DMA TC and the stream is rearmed. RX_FIFO_SIZE decouples the DMA ISRs from
 * main. It is larger than one DMA chunk so a whole chunk fits when the FIFO
 * starts empty. TX_FIFO_SIZE holds queued output plus the active DMA chunk.
 */
#define RX_DMA_SIZE             (128U)
#define RX_FIFO_SIZE            (256U)
#define TX_FIFO_SIZE            (256U)
#define RESPONSE_LINE_SIZE      (192U)

/*
 * Custom DMA error bit mapping for STAT dmaerr. Keeping a small, documented
 * mask is less confusing than leaking raw LISR positions for two streams.
 */
#define UART_DMA_ERR_RX_TE      (1UL << 0U)  /* Stream1 TEIF1: AHB transfer error */
#define UART_DMA_ERR_RX_DME     (1UL << 1U)  /* Stream1 DMEIF1: direct mode error */
#define UART_DMA_ERR_RX_FE      (1UL << 2U)  /* Stream1 FEIF1: FIFO error         */
#define UART_DMA_ERR_TX_TE      (1UL << 3U)  /* Stream3 TEIF3                     */
#define UART_DMA_ERR_TX_DME     (1UL << 4U)  /* Stream3 DMEIF3                    */
#define UART_DMA_ERR_TX_FE      (1UL << 5U)  /* Stream3 FEIF3                     */
#define UART_DMA_RX_ERRORS      (UART_DMA_ERR_RX_TE | UART_DMA_ERR_RX_DME | \
                                 UART_DMA_ERR_RX_FE)
#define UART_DMA_TX_ERRORS      (UART_DMA_ERR_TX_TE | UART_DMA_ERR_TX_DME | \
                                 UART_DMA_ERR_TX_FE)

#define RX_DMA_ERROR_FLAGS      (DMA_LISR_TEIF1 | DMA_LISR_DMEIF1 | \
                                 DMA_LISR_FEIF1)
#define RX_DMA_CLEAR_FLAGS      (DMA_LIFCR_CTCIF1 | DMA_LIFCR_CHTIF1 | \
                                 DMA_LIFCR_CTEIF1 | DMA_LIFCR_CDMEIF1 | \
                                 DMA_LIFCR_CFEIF1)

#define TX_DMA_ERROR_FLAGS      (DMA_LISR_TEIF3 | DMA_LISR_DMEIF3 | \
                                 DMA_LISR_FEIF3)
#define TX_DMA_CLEAR_FLAGS      (DMA_LIFCR_CTCIF3 | DMA_LIFCR_CHTIF3 | \
                                 DMA_LIFCR_CTEIF3 | DMA_LIFCR_CDMEIF3 | \
                                 DMA_LIFCR_CFEIF3)

_Static_assert(BOARD_CONSOLE_BAUD_HZ == 115200U,
               "the banner text says 115200; update the banner with the baud rate");
_Static_assert(UART_IRQ_PRIORITY == DMA_IRQ_PRIORITY,
               "USART3 IDLE and DMA1 Stream 1 share the RX FIFO producer side; "
               "they must stay at the same priority so they cannot preempt each other");
_Static_assert(USART3_RX_DMA_CHANNEL <= 7U,
               "CHSEL is a three-bit field");
_Static_assert(USART3_TX_DMA_CHANNEL <= 7U,
               "CHSEL is a three-bit field");
_Static_assert((RX_DMA_SIZE != 0U) && (RX_DMA_SIZE <= 0xFFFFU),
               "RX DMA chunk must fit the 16-bit NDTR");
_Static_assert((RX_FIFO_SIZE != 0U) &&
               ((RX_FIFO_SIZE & (RX_FIFO_SIZE - 1U)) == 0U),
               "RX FIFO capacity must be a non-zero power of two");
_Static_assert((TX_FIFO_SIZE != 0U) &&
               ((TX_FIFO_SIZE & (TX_FIFO_SIZE - 1U)) == 0U),
               "TX FIFO capacity must be a non-zero power of two");
_Static_assert((RX_FIFO_SIZE <= 999U) && (TX_FIFO_SIZE <= 999U),
               "STAT rxq/txq fields assume at most three digits");
_Static_assert(RX_FIFO_SIZE >= RX_DMA_SIZE,
               "one RX DMA chunk should fit an empty software RX FIFO");
_Static_assert(RESPONSE_LINE_SIZE >= 176U,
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
volatile uint32_t uart_rx_bytes;       /* bytes accepted into software RX FIFO   */
volatile uint32_t uart_rx_dropped;     /* bytes lost: software RX FIFO was full  */
volatile uint32_t uart_tx_bytes;       /* bytes completed by TX DMA (DMA TC)     */
volatile uint32_t uart_stat_requests;  /* '?' responses built by main            */
volatile uint32_t uart_last_byte;      /* last byte popped by main               */
volatile uint32_t uart_ore_count;      /* ORE observations at IDLE               */
volatile uint32_t uart_fe_count;       /* FE observations at IDLE                */
volatile uint32_t uart_ne_count;       /* NE observations at IDLE                */
volatile uint32_t uart_pe_count;       /* PE observations at IDLE                */
volatile uint32_t uart_error_bits;     /* OR of observed USART_SR error bits     */
volatile uint32_t uart_dma_error_bits; /* custom DMA error mask, see above       */

/* DMA RX progress, exposed for the debugger. */
volatile uint32_t uart_rx_dma_pos;     /* current chunk bytes published to FIFO  */
volatile uint32_t uart_rx_dma_current; /* buffer index being filled by RX DMA    */

/* TX DMA bookkeeping. Updated under PRIMASK or inside the stream-3 ISR. */
volatile uint32_t uart_tx_dma_active;
volatile uint32_t uart_tx_dma_chunk;

/* Storage and control blocks. */
static volatile uint8_t rx_dma_buffer[2][RX_DMA_SIZE];
static volatile uint8_t rx_storage[RX_FIFO_SIZE];
static volatile uint8_t tx_storage[TX_FIFO_SIZE];
static fifo_t rx_fifo;
static fifo_t tx_fifo;

/* Scratch space for building one complete '?' response (echo + status line). */
static char response_line[RESPONSE_LINE_SIZE];

static const uint8_t start_banner[] =
    "\r\nexp014: USART3 DMA echo @115200 8N1; send '?' for stats\r\n";

_Static_assert((sizeof(start_banner) - 1U) == 59U,
               "update the README examples (tx=59 on the first '?') with the banner");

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
 *   rx     accepted into software RX FIFO    drop  rejected: RX FIFO full
 *   tx     bytes completed by TX DMA         stat  '?' responses built
 *   rxq    bytes waiting in RX FIFO          txq   bytes in TX FIFO, including
 *                                                the active DMA chunk
 *   ORE/FE/NE/PE line-error observations at IDLE; err = error-bit mask
 *   dmaerr DMA stream error mask (bits documented above)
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
    uint32_t dmaerr;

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
    dmaerr = uart_dma_error_bits;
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
    len = line_append_str(buf, len, cap, " dmaerr=0x");
    len = line_append_hex_u32(buf, len, cap, dmaerr);
    len = line_append_str(buf, len, cap, "\r\n");

    return len;
}

/* ------------------------------------------------------------------------- */
/* RX DMA: IDLE partial chunk + DMA TC full chunk -> software RX FIFO         */
/* ------------------------------------------------------------------------- */

/*
 * Publish rx_dma_buffer[buffer_index][start .. count-1] to the software RX
 * FIFO. This runs only from the USART3 IDLE handler or the Stream-1 TC
 * handler. Those two IRQs share one priority, so they cannot preempt each
 * other and uart_rx_dma_current/uart_rx_dma_pos need no extra lock. The FIFO
 * itself is SPSC: these ISRs are the producer and main is the consumer.
 */
static void rx_dma_publish_from(uint32_t buffer_index, uint32_t start,
                                uint32_t count)
{
    uint32_t pos = start;

    if (count > RX_DMA_SIZE)
    {
        count = RX_DMA_SIZE;
    }

    while (pos < count)
    {
        uint8_t byte = rx_dma_buffer[buffer_index][pos];

        ++pos;

        if (fifo_push(&rx_fifo, byte) != 0U)
        {
            ++uart_rx_bytes;
        }
        else
        {
            ++uart_rx_dropped;
        }
    }
}

/* Publish new bytes from the buffer the DMA is currently filling. */
static void rx_dma_publish_current(uint32_t count)
{
    uint32_t pos = uart_rx_dma_pos;

    if (count > RX_DMA_SIZE)
    {
        count = RX_DMA_SIZE;
    }

    if (count > pos)
    {
        rx_dma_publish_from(uart_rx_dma_current, pos, count);
        uart_rx_dma_pos = count;
    }
}

/*
 * Restart the RX DMA stream for another RX_DMA_SIZE-byte linear chunk.
 * In normal mode the stream has already cleared EN at TC; the disable/wait
 * pair makes the reconfiguration sequence valid for other callers too.
 */
static void rx_dma_rearm(void)
{
    DMA1_Stream1->CR &= ~DMA_SxCR_EN;
    while ((DMA1_Stream1->CR & DMA_SxCR_EN) != 0U)
    {
    }

    DMA1->LIFCR = RX_DMA_CLEAR_FLAGS;
    DMA1_Stream1->M0AR = (uint32_t)rx_dma_buffer[uart_rx_dma_current];
    DMA1_Stream1->NDTR = RX_DMA_SIZE;
    DMA1_Stream1->CR |= DMA_SxCR_EN;
}

/* ------------------------------------------------------------------------- */
/* TX DMA: drain contiguous FIFO chunks directly from tx_storage             */
/* ------------------------------------------------------------------------- */

/*
 * Start the next TX DMA chunk if the stream is idle and data is queued.
 * Main and the Stream-3 TC ISR can both call this, so the check/configure
 * sequence runs with PRIMASK set. While a chunk is in flight its bytes remain
 * counted as used in tx_fifo; the TC ISR advances the tail only after DMA
 * has finished reading them.
 */
static void tx_dma_start_if_idle(void)
{
    __disable_irq();

    if (((uart_dma_error_bits & UART_DMA_TX_ERRORS) == 0U) &&
        (uart_tx_dma_active == 0U))
    {
        uint32_t used = fifo_used(&tx_fifo);

        if (used != 0U)
        {
            uint32_t offset = tx_fifo.tail & (TX_FIFO_SIZE - 1U);
            uint32_t chunk = TX_FIFO_SIZE - offset;

            if (chunk > used)
            {
                chunk = used;
            }

            DMA1_Stream3->CR &= ~DMA_SxCR_EN;
            while ((DMA1_Stream3->CR & DMA_SxCR_EN) != 0U)
            {
            }

            DMA1->LIFCR = TX_DMA_CLEAR_FLAGS;
            DMA1_Stream3->M0AR = (uint32_t)&tx_storage[offset];
            DMA1_Stream3->NDTR = chunk;

            /*
             * Make the FIFO byte stores visible to the DMA bus master before
             * it starts reading the chunk.
             */
            __DSB();

            uart_tx_dma_chunk = chunk;
            uart_tx_dma_active = 1U;
            DMA1_Stream3->CR |= DMA_SxCR_EN;
        }
    }

    __enable_irq();
}

/*
 * Queue bytes into the TX FIFO. The DMA engine drains them; main returns as
 * soon as the bytes are queued. If the FIFO is full, main sleeps in WFI while
 * the Stream-3 ISR completes a chunk and frees space. uart_dma_error_bits is
 * sticky, so a DMA error releases any such wait instead of leaving main stuck.
 */
static void uart_tx_write(const uint8_t *buf, uint32_t len)
{
    uint32_t i = 0U;

    while (i < len)
    {
        if ((uart_dma_error_bits & UART_DMA_TX_ERRORS) != 0U)
        {
            return;
        }

        if (fifo_push(&tx_fifo, buf[i]) != 0U)
        {
            ++i;
            tx_dma_start_if_idle();
            continue;
        }

        /*
         * FIFO full: make sure a drain is armed, then sleep until the DMA TC
         * ISR completes a chunk. Masking interrupts around the re-check and
         * WFI closes the lost-wakeup race; the DMA interrupt is still able to
         * wake WFI while PRIMASK is 1.
         */
        tx_dma_start_if_idle();
        __disable_irq();
        if (((uart_dma_error_bits & UART_DMA_TX_ERRORS) == 0U) &&
            (fifo_free(&tx_fifo) == 0U))
        {
            __WFI();
        }
        __enable_irq();
    }
}

/* ------------------------------------------------------------------------- */
/* RX software FIFO wait                                                      */
/* ------------------------------------------------------------------------- */

/*
 * Sleep until the software RX FIFO has at least one byte. DMA TC, USART IDLE
 * and TX DMA interrupts can all wake the CPU; if RX is still empty, this loop
 * sleeps again. The check/WFI window closes the lost-wakeup race between an
 * arriving byte and __WFI().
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
/* USART3 interrupt: IDLE line and line-error sampling                        */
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
        GPIOB->BSRR = (1U << LED_ERROR_PIN);
    }

    /*
     * IDLE is the only enabled USART interrupt. The SR read above, followed
     * by the DR read below, clears IDLE and any line-error flags. At true
     * line idle the DMA should already have consumed the last byte (RXNE=0);
     * this is the standard F4 SR-then-DR clear sequence. As with ST's HAL,
     * a byte arriving in that tiny window is the inherent race of IDLE
     * clearing and is not additionally guarded here.
     */
    if ((sr & USART_SR_IDLE) != 0U)
    {
        (void)USART3->DR;

        if ((uart_dma_error_bits & UART_DMA_RX_ERRORS) == 0U)
        {
            uint32_t ndtr = DMA1_Stream1->NDTR;
            uint32_t count = 0U;

            if (ndtr <= RX_DMA_SIZE)
            {
                count = RX_DMA_SIZE - ndtr;
            }

            rx_dma_publish_current(count);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* DMA1 Stream 1 interrupt: USART3 RX TC (and RX stream errors)               */
/* ------------------------------------------------------------------------- */

void DMA1_Stream1_IRQHandler(void)
{
    uint32_t isr = DMA1->LISR;

    if ((isr & RX_DMA_ERROR_FLAGS) != 0U)
    {
        if ((isr & DMA_LISR_TEIF1) != 0U)
        {
            uart_dma_error_bits |= UART_DMA_ERR_RX_TE;
        }

        if ((isr & DMA_LISR_DMEIF1) != 0U)
        {
            uart_dma_error_bits |= UART_DMA_ERR_RX_DME;
        }

        if ((isr & DMA_LISR_FEIF1) != 0U)
        {
            uart_dma_error_bits |= UART_DMA_ERR_RX_FE;
        }

        DMA1_Stream1->CR &= ~DMA_SxCR_EN;
        while ((DMA1_Stream1->CR & DMA_SxCR_EN) != 0U)
        {
        }

        DMA1->LIFCR = RX_DMA_CLEAR_FLAGS;
        USART3->CR1 &= ~USART_CR1_IDLEIE;
        USART3->CR3 &= ~USART_CR3_DMAR;
        GPIOB->BSRR = (1U << LED_ERROR_PIN);
        return;
    }

    if ((isr & DMA_LISR_TCIF1) != 0U)
    {
        uint32_t completed = uart_rx_dma_current;
        uint32_t completed_pos = uart_rx_dma_pos;

        DMA1->LIFCR = RX_DMA_CLEAR_FLAGS;

        /*
         * Switch to the other buffer and rearm first, then copy the just
         * completed buffer. The old buffer is not reused until the new one
         * fills, so this copy cannot race with DMA writes.
         */
        uart_rx_dma_current = 1U - completed;
        uart_rx_dma_pos = 0U;
        rx_dma_rearm();
        rx_dma_publish_from(completed, completed_pos, RX_DMA_SIZE);
    }
}

/* ------------------------------------------------------------------------- */
/* DMA1 Stream 3 interrupt: USART3 TX TC (and TX stream errors)               */
/* ------------------------------------------------------------------------- */

void DMA1_Stream3_IRQHandler(void)
{
    uint32_t isr = DMA1->LISR;

    if ((isr & TX_DMA_ERROR_FLAGS) != 0U)
    {
        if ((isr & DMA_LISR_TEIF3) != 0U)
        {
            uart_dma_error_bits |= UART_DMA_ERR_TX_TE;
        }

        if ((isr & DMA_LISR_DMEIF3) != 0U)
        {
            uart_dma_error_bits |= UART_DMA_ERR_TX_DME;
        }

        if ((isr & DMA_LISR_FEIF3) != 0U)
        {
            uart_dma_error_bits |= UART_DMA_ERR_TX_FE;
        }

        DMA1_Stream3->CR &= ~DMA_SxCR_EN;
        while ((DMA1_Stream3->CR & DMA_SxCR_EN) != 0U)
        {
        }

        DMA1->LIFCR = TX_DMA_CLEAR_FLAGS;
        USART3->CR3 &= ~USART_CR3_DMAT;
        uart_tx_dma_active = 0U;
        GPIOB->BSRR = (1U << LED_ERROR_PIN);
        return;
    }

    if ((isr & DMA_LISR_TCIF3) != 0U)
    {
        uint32_t chunk = uart_tx_dma_chunk;

        DMA1->LIFCR = TX_DMA_CLEAR_FLAGS;

        /* DMA has finished reading this contiguous FIFO chunk. */
        (void)fifo_consume(&tx_fifo, chunk);
        uart_tx_bytes += chunk;
        uart_tx_dma_active = 0U;

        /* If more is queued, chain the next contiguous chunk immediately. */
        tx_dma_start_if_idle();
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
        /* Same failure contract as 005-013: LD3 lit, console not started. */
        GPIOB->BSRR = (1U << LED_ERROR_PIN);

        while (1)
        {
            __WFI();
        }
    }

    /*
     * Setup runs with interrupts masked so neither USART3 nor DMA1 can fire
     * before the FIFOs, counters, stream configuration and NVIC are ready.
     */
    __disable_irq();

    board_console_hw_init();

    fifo_init(&rx_fifo, rx_storage, RX_FIFO_SIZE);
    fifo_init(&tx_fifo, tx_storage, TX_FIFO_SIZE);

    uart_rx_bytes        = 0U;
    uart_rx_dropped      = 0U;
    uart_tx_bytes        = 0U;
    uart_stat_requests   = 0U;
    uart_last_byte       = 0U;
    uart_ore_count       = 0U;
    uart_fe_count        = 0U;
    uart_ne_count        = 0U;
    uart_pe_count        = 0U;
    uart_error_bits      = 0U;
    uart_dma_error_bits  = 0U;
    uart_rx_dma_pos      = 0U;
    uart_rx_dma_current  = 0U;
    uart_tx_dma_active   = 0U;
    uart_tx_dma_chunk    = 0U;

    /* DMA1 clock. Read back to make the enable visible before register use. */
    RCC->AHB1ENR |= RCC_AHB1ENR_DMA1EN;
    (void)(RCC->AHB1ENR & RCC_AHB1ENR_DMA1EN);

    DMA1_Stream1->CR &= ~DMA_SxCR_EN;
    while ((DMA1_Stream1->CR & DMA_SxCR_EN) != 0U)
    {
    }

    DMA1_Stream3->CR &= ~DMA_SxCR_EN;
    while ((DMA1_Stream3->CR & DMA_SxCR_EN) != 0U)
    {
    }

    DMA1->LIFCR = RX_DMA_CLEAR_FLAGS | TX_DMA_CLEAR_FLAGS;

    /*
     * USART3_RX: DMA1 Stream 1 Channel 4, peripheral -> memory, 8-bit, MINC.
     * Normal mode (no CIRC). The IRQ supplies TC; IDLE is supplied by USART3.
     */
    DMA1_Stream1->PAR  = (uint32_t)&USART3->DR;
    DMA1_Stream1->M0AR = (uint32_t)rx_dma_buffer[0];
    DMA1_Stream1->NDTR = RX_DMA_SIZE;
    DMA1_Stream1->FCR  = DMA_SxFCR_FEIE;
    DMA1_Stream1->CR   = ((uint32_t)USART3_RX_DMA_CHANNEL << DMA_SxCR_CHSEL_Pos)
                       | DMA_SxCR_MINC
                       | DMA_SxCR_TCIE
                       | DMA_SxCR_TEIE
                       | DMA_SxCR_DMEIE;

    /*
     * USART3_TX: DMA1 Stream 3 Channel 4, memory -> peripheral, 8-bit, MINC.
     * Normal mode; M0AR/NDTR are loaded for each contiguous FIFO chunk by
     * tx_dma_start_if_idle(). The stream itself stays disabled until then.
     */
    DMA1_Stream3->PAR  = (uint32_t)&USART3->DR;
    DMA1_Stream3->M0AR = (uint32_t)tx_storage;
    DMA1_Stream3->NDTR = 0U;
    DMA1_Stream3->FCR  = DMA_SxFCR_FEIE;
    DMA1_Stream3->CR   = ((uint32_t)USART3_TX_DMA_CHANNEL << DMA_SxCR_CHSEL_Pos)
                       | DMA_SxCR_DIR_0
                       | DMA_SxCR_MINC
                       | DMA_SxCR_TCIE
                       | DMA_SxCR_TEIE
                       | DMA_SxCR_DMEIE;

    /*
     * The USART moves no bytes by itself in DMA mode: RXNE/TXE issue DMA
     * requests. Only IDLE is an interrupt source. Clear the old single-buffer
     * interrupt enables from 011-013; do not enable PEIE/EIE (see header).
     */
    USART3->CR1 &= ~(USART_CR1_TXEIE | USART_CR1_TCIE
                   | USART_CR1_RXNEIE | USART_CR1_PEIE
                   | USART_CR1_IDLEIE);
    USART3->CR3 &= ~(USART_CR3_EIE | USART_CR3_CTSIE);
    USART3->CR3 |= USART_CR3_DMAR | USART_CR3_DMAT;

    /* Drop whatever an already-enabled receiver captured during bring-up. */
    (void)USART3->SR;
    (void)USART3->DR;

    USART3->CR1 |= USART_CR1_IDLEIE;

    NVIC_SetPriority(USART3_IRQn, UART_IRQ_PRIORITY);
    NVIC_ClearPendingIRQ(USART3_IRQn);
    NVIC_EnableIRQ(USART3_IRQn);

    NVIC_SetPriority(DMA1_Stream1_IRQn, DMA_IRQ_PRIORITY);
    NVIC_ClearPendingIRQ(DMA1_Stream1_IRQn);
    NVIC_EnableIRQ(DMA1_Stream1_IRQn);

    NVIC_SetPriority(DMA1_Stream3_IRQn, DMA_IRQ_PRIORITY);
    NVIC_ClearPendingIRQ(DMA1_Stream3_IRQn);
    NVIC_EnableIRQ(DMA1_Stream3_IRQn);

    /* Arm the RX chunk only now that USART and the NVIC are configured. */
    DMA1_Stream1->CR |= DMA_SxCR_EN;

    __DSB();
    __enable_irq();

    /* LD1 on = UART DMA console ready. Banner is queued for TX DMA. */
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
                 * one contiguous block; the next RX byte is processed without
                 * waiting for it to finish transmitting.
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
