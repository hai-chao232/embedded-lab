#include "board_clock.h"

#include "stm32f4xx.h"

/*
 * Experiment 008: DMA memory-to-memory -- the first time a whole block of
 * data moves without the CPU executing a single load/store for it.
 *
 * 006 handed "generate an edge" to the compare unit, 007 handed "latch a
 * timestamp" to the capture unit. Both were single-event jobs. 008 hands a
 * *batch* job to a new bus master: the DMA controller reads DMA_WORDS words
 * from src[] and writes them to dst[], incrementing both addresses and
 * decrementing NDTR entirely in hardware. The CPU configures the stream,
 * sleeps, is told once when the transfer is done, and then verifies.
 *
 * Data path:
 *
 *   src[] (SRAM1, .bss) --DMA2 peripheral port--> FIFO
 *                       --DMA2 memory port--> dst[] (SRAM1, .bss)
 *   DMA2 Stream 0, DIR = 10 (mem2mem), PSIZE = MSIZE = 10 (word), NDTR = 256
 *   EN = 1 starts it immediately: no peripheral request exists in this mode.
 *   TCIF0 -> NVIC IRQ56 -> DMA2_Stream0_IRQHandler -> dma_done = 1
 *   main wakes from WFI, compares dst against src word by word (CPU work,
 *   deliberately: verification is the CPU's job, moving was not).
 *
 * Why DMA2 and not DMA1: RM0390 §9.3.7 -- only DMA2 can do memory-to-memory
 * (its peripheral port can master the memory bus). DMA1 cannot, no matter
 * how it is configured.
 *
 * Why mem2mem first: no request line, no peripheral, no circular mode --
 * the smallest possible DMA configuration, so the cognitive point stays on
 * the stream itself (CR / NDTR / PAR / M0AR / LISR / LIFCR). Peripheral
 * requests arrive with 010 (ADC) and 014 (UART); circular mode with 010.
 *
 * Both arrays live in SRAM1 (0x20000000, 112 KB; the linker script places
 * them in .bss there), which DMA2 can reach. CCM RAM (0x10000000) is not
 * used by this firmware; on parts where DMA1 is the only option it would be
 * unreachable -- a classic F4 trap, noted in the README.
 *
 * Behavior contract: see README "现象".
 */

/* ------------------------------------------------------------------------- */
/* Transfer geometry                                                          */
/*                                                                            */
/* NDTR counts *data items*, not bytes (RM0390 §9.3.11): with PSIZE = word,   */
/* 256 items = 1024 bytes. Both widths are word here, so no packing happens.  */
/*                                                                            */
/* The pattern makes every word position-identifiable: a wrong address, a     */
/* stuck increment or a half-finished transfer all show up as a specific      */
/* first mismatch index, not just "data looks wrong".                         */
/* ------------------------------------------------------------------------- */

#define DMA_WORDS           (256U)
#define DMA_PATTERN(i)      (0xA5A50000U | (uint32_t)(i))

#define DMA_IRQ_PRIORITY    (1U)

_Static_assert(DMA_WORDS <= 0xFFFFU, "NDTR is a 16-bit register (max 65535 items)");
_Static_assert((2U * DMA_WORDS * 4U) <= (112U * 1024U),
               "src + dst must fit SRAM1 with room for stack and globals");

/*
 * Source: zero-initialized global -> .bss, zeroed by startup, then filled by
 * pattern_fill() with CPU stores. It is deliberately NOT .data: there is no
 * compile-time initializer, so no Flash->SRAM copy is involved here. volatile
 * is not needed: the CPU only writes src before the transfer, and the DMA --
 * not the CPU -- reads it back.
 */
static uint32_t src[DMA_WORDS];

/*
 * Destination: zero-initialized global -> .bss, zeroed by startup. The DMA
 * is the only writer. volatile because the CPU reads it after being told
 * (via dma_done) that hardware wrote it; the read must not be cached or
 * hoisted across the wait loop.
 */
static volatile uint32_t dst[DMA_WORDS];

/*
 * Observables for the debugger / README acceptance. Written by the ISR or
 * by main after the transfer; read by the debugger at any time.
 */
volatile uint32_t dma_done;          /* 1 when TCIF0 fired                    */
volatile uint32_t dma_error_flags;   /* TEIF0/DMEIF0/FEIF0 snapshot, 0 = none */
volatile uint32_t verify_ok;         /* 1 when all words matched              */
volatile uint32_t verify_mismatches; /* number of mismatching words           */
volatile uint32_t first_bad_index;   /* first mismatch index (0xFFFFFFFF=none)*/

/*
 * Result of the Clock checkpoint. Read it in the debugger when LD3 is on.
 * The DMA itself does not depend on the PLL (it masters the AHB directly),
 * but the experiment keeps the 180 MHz baseline so every experiment on this
 * board runs the same clock tree; a failed checkpoint means the platform is
 * not in its verified state, and we refuse to proceed rather than measure
 * on an unknown bus configuration.
 */
static volatile board_clock_status_t clock_status;

/* Fill src with the position-identifiable pattern. CPU work, before start. */
static void pattern_fill(void)
{
    for (uint32_t i = 0U; i < DMA_WORDS; ++i)
    {
        src[i] = DMA_PATTERN(i);
    }
}

/*
 * Word-by-word verification, CPU work, after the transfer. This is the
 * point of the split: moving the data cost the CPU zero instructions;
 * checking the result is an ordinary loop the CPU owns.
 */
static void verify_copy(void)
{
    verify_mismatches = 0U;
    first_bad_index   = 0xFFFFFFFFU;

    for (uint32_t i = 0U; i < DMA_WORDS; ++i)
    {
        if (dst[i] != DMA_PATTERN(i))
        {
            ++verify_mismatches;

            if (first_bad_index == 0xFFFFFFFFU)
            {
                first_bad_index = i;
            }
        }
    }

    verify_ok = (verify_mismatches == 0U) ? 1U : 0U;
}

int main(void)
{
    /* Clock checkpoint first: same baseline as 005-007. */
    clock_status = board_clock_init();

    /* GPIOB holds LD1 (PB0, success) and LD3 (PB14, failure). */
    RCC->AHB1ENR |= RCC_AHB1ENR_GPIOBEN;
    (void)(RCC->AHB1ENR & RCC_AHB1ENR_GPIOBEN);

    /* Both pins: plain output, push-pull, low speed, no pull (as 005). */
    GPIOB->MODER &= ~((3U << (0U * 2U)) | (3U << (14U * 2U)));
    GPIOB->MODER |=  ((1U << (0U * 2U)) | (1U << (14U * 2U)));
    GPIOB->OTYPER &= ~((1U << 0U) | (1U << 14U));
    GPIOB->OSPEEDR &= ~((3U << (0U * 2U)) | (3U << (14U * 2U)));
    GPIOB->PUPDR &= ~((3U << (0U * 2U)) | (3U << (14U * 2U)));

    /* Both LEDs off before anything else happens. */
    GPIOB->BSRR = (1U << (0U + 16U)) | (1U << (14U + 16U));

    if (clock_status != BOARD_CLOCK_OK)
    {
        /* Same failure contract as 005-007: LD3 lit, nothing else started. */
        GPIOB->BSRR = (1U << 14U);

        while (1)
        {
            __WFI();
        }
    }

    pattern_fill();

    /* DMA2 is an AHB1 peripheral (not APB): its clock gate is in AHB1ENR. */
    RCC->AHB1ENR |= RCC_AHB1ENR_DMA2EN;
    (void)(RCC->AHB1ENR & RCC_AHB1ENR_DMA2EN);

    /* ------------------------------------------------------------------ */
    /* DMA2 Stream 0 configuration. EN must stay 0 while configuring.      */
    /* ------------------------------------------------------------------ */

    /*
     * A debugger reload without reset can leave stream 0 enabled. RM0390
     * §9.3.18 step 1: EN must read 0 before PAR/M0AR/NDTR/CR/FCR may be
     * written -- those fields are protected while EN = 1. Disable the stream
     * and wait for the hardware to acknowledge before touching anything.
     */
    DMA2_Stream0->CR &= ~DMA_SxCR_EN;

    while ((DMA2_Stream0->CR & DMA_SxCR_EN) != 0U)
    {
    }

    /*
     * Clear any stale stream-0 flags from a previous run (debugger reload
     * without reset). LIFCR is write-1-to-clear; writing the five stream-0
     * clear bits leaves every other stream untouched.
     */
    DMA2->LIFCR = DMA_LIFCR_CTCIF0 | DMA_LIFCR_CHTIF0
                | DMA_LIFCR_CTEIF0 | DMA_LIFCR_CDMEIF0 | DMA_LIFCR_CFEIF0;

    /*
     * PAR = source address, M0AR = destination address. In mem2mem the
     * "peripheral" port reads memory (that is exactly why only DMA2 can do
     * this mode), so PAR holds src and M0AR holds dst. Both are plain SRAM
     * addresses; no peripheral register is involved.
     */
    DMA2_Stream0->PAR  = (uint32_t)src;
    DMA2_Stream0->M0AR = (uint32_t)dst;
    DMA2_Stream0->NDTR = DMA_WORDS;

    /*
     * CR:
     *   DIR[1:0] = 10  memory-to-memory
     *   PSIZE = MSIZE = 10 (32-bit word): NDTR counts words, no packing
     *   MINC = PINC = 1: both addresses increment by 4 after each item
     *   CIRC = 0: forbidden in mem2mem anyway (RM0390 §9.3.7); single shot
     *   TCIE = 1: interrupt on transfer complete
     *   TEIE = 1: bus errors must be visible, not silent. DMEIE = 1 is
     *     defensive (DMEIF is not reachable in mem2mem); FEIE lives in FCR,
     *     not CR -- see below.
     *   PFCTRL stays 0: in mem2mem the DMA is always the flow controller
     *     (hardware forces it, RM0390 §9.3.16).
     */
    DMA2_Stream0->CR = DMA_SxCR_DIR_1          /* DIR = 10, mem2mem          */
                     | DMA_SxCR_PSIZE_1        /* PSIZE = 10, word           */
                     | DMA_SxCR_MSIZE_1        /* MSIZE = 10, word           */
                     | DMA_SxCR_MINC
                     | DMA_SxCR_PINC
                     | DMA_SxCR_TCIE
                     | DMA_SxCR_TEIE
                     | DMA_SxCR_DMEIE;

    /*
     * FIFO: mem2mem does not allow direct mode. RM0390 §9.5.10 says the
     * hardware itself sets DMDIS when DIR = 10 and EN = 1; writing it here
     * keeps the intended register state explicit. (DMDIS = 0 is not what
     * triggers FEIF: FEIF comes from FIFO underrun/overrun or a FIFO
     * threshold/burst mismatch.)
     * FTH = 00 (1/4) is legal for word/word single transfers; note that
     * writing the whole FCR also overwrites the 01 (1/2) reset value.
     * FEIE = 1 is belt-and-braces: FIFO overrun is not detected in mem2mem
     * (requests are internal), but the ISR handles all error flags the same
     * way. Note FEIE is in FCR, unlike TEIE/DMEIE.
     */
    DMA2_Stream0->FCR = DMA_SxFCR_DMDIS | DMA_SxFCR_FEIE;

    /* IRQ 56 -> NVIC->ISER[1] bit 24, dedicated DMA2 Stream 0 vector. */
    NVIC_SetPriority(DMA2_Stream0_IRQn, DMA_IRQ_PRIORITY);
    NVIC_ClearPendingIRQ(DMA2_Stream0_IRQn);
    NVIC_EnableIRQ(DMA2_Stream0_IRQn);

    dma_done          = 0U;
    dma_error_flags   = 0U;
    verify_ok         = 0U;
    verify_mismatches = 0U;
    first_bad_index   = 0xFFFFFFFFU;

    /* Make the stream configuration visible before opening the IRQ gate. */
    __DSB();
    __enable_irq();

    /*
     * EN = 1: the transfer starts *immediately* -- mem2mem has no request
     * line to wait for. From this write until TCIF0, the CPU executes no
     * load/store for the data: the DMA masters the bus on its own.
     * Hardware clears EN when the transfer ends (RM0390 §9.5.5), so the
     * stream is ready to be reconfigured without software clearing it.
     */
    DMA2_Stream0->CR |= DMA_SxCR_EN;

    /*
     * Sleep until the transfer-complete interrupt. 1024 bytes at AHB speed
     * take on the order of microseconds, so the CPU reaches WFI long before
     * the DMA finishes; that is the point -- the CPU has *no data work* while
     * the transfer runs.
     *
     * The interrupt is masked around the check/WFI pair: if the DMA IRQ were
     * taken between the check and WFI, WFI would sleep with dma_done already
     * set and no interrupt left pending, and (with no SysTick in this build)
     * never wake. Masking closes that window; WFI still wakes on a pending
     * IRQ even with PRIMASK = 1.
     */
    while (dma_done == 0U)
    {
        __disable_irq();

        if (dma_done == 0U)
        {
            __WFI();
        }

        __enable_irq();
    }

    if (dma_error_flags != 0U)
    {
        /* Error path: LD3 lit, dma_error_flags says which flag fired. */
        GPIOB->BSRR = (1U << 14U);

        while (1)
        {
            __WFI();
        }
    }

    /* Transfer complete: now the CPU does its part -- check every word. */
    verify_copy();

    if (verify_ok != 0U)
    {
        /* Success: LD1 steady on. One-shot experiment, then idle. */
        GPIOB->BSRR = (1U << 0U);
    }
    else
    {
        /* Mismatch: LD3 lit; first_bad_index / verify_mismatches in RAM. */
        GPIOB->BSRR = (1U << 14U);
    }

    while (1)
    {
        __WFI();
    }
}

/*
 * DMA2 Stream 0 interrupt: fires once on transfer complete (or on error).
 *
 * The ISR does not touch the data at all -- it only records that hardware
 * finished and snapshots any error flags. Verification is deliberately left
 * to main: the ISR stays tiny, and the "CPU checks, DMA moved" split is
 * visible in the code structure.
 */
void DMA2_Stream0_IRQHandler(void)
{
    uint32_t isr = DMA2->LISR;

    /*
     * Error flags first: TEIF0 (AHB bus error), FEIF0 (FIFO error), and
     * DMEIF0 (direct-mode error -- not reachable in mem2mem, kept for
     * completeness). Snapshot them for the debugger, clear all stream-0
     * flags via LIFCR (write-1-to-clear), and let main take the error path.
     */
    if ((isr & (DMA_LISR_TEIF0 | DMA_LISR_DMEIF0 | DMA_LISR_FEIF0)) != 0U)
    {
        dma_error_flags = isr & (DMA_LISR_TEIF0 | DMA_LISR_DMEIF0 | DMA_LISR_FEIF0);

        DMA2->LIFCR = DMA_LIFCR_CTCIF0 | DMA_LIFCR_CHTIF0
                    | DMA_LIFCR_CTEIF0 | DMA_LIFCR_CDMEIF0 | DMA_LIFCR_CFEIF0;

        dma_done = 1U;   /* release main; it checks dma_error_flags */

        return;
    }

    if ((isr & DMA_LISR_TCIF0) != 0U)
    {
        /* Clear TCIF0 (and HTIF0, not used but harmless) via LIFCR. */
        DMA2->LIFCR = DMA_LIFCR_CTCIF0 | DMA_LIFCR_CHTIF0;

        dma_done = 1U;
    }
}
