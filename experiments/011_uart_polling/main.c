#include "board_clock.h"
#include "board_console.h"

#include "stm32f4xx.h"

#include <stdio.h>

/*
 * Experiment 011: UART polling TX/RX -- byte-level echo with a one-byte
 * status command.
 *
 * Hardware path: USART3, PD8 (TX) / PD9 (RX), AF7, connected to the on-board
 * ST-LINK virtual COM port (SB5/SB6 on by default). 115200 8N1, no flow
 * control. The platform console module owns the pin/USART3/BRR setup and
 * the printf() rewrite; this file owns the receive path.
 *
 *   PC terminal --USB--> ST-LINK VCP <--> USART3 PD8/PD9 <--> main loop
 *                                                            |
 *                                        poll SR, read DR, echo byte
 *                                        '?' -> print counters
 *
 * 010 let the CPU sleep while DMA owned the samples. 011 is the opposite
 * extreme on purpose: the CPU polls USART3->SR in a tight loop forever and
 * the receiver has only one byte of buffering (the RDR). That makes the two
 * later steps obvious rather than abstract:
 *   - 012 moves RX to the RXNE interrupt, so the CPU need not spin;
 *   - 013 adds a ring buffer, because one RDR byte is not enough when the
 *     main loop is busy printing.
 *
 * The 115200 line rate gives 86.9 us per 10-bit frame (start + 8 data +
 * 1 stop), so at most ~11.5 kB/s. Echoing polls TXE and writing '?' prints
 * a status line through printf(), which blocks the receive loop for the
 * duration of that line; bytes that arrive meanwhile can set ORE. That is
 * the expected behaviour of a polled single-byte receiver, not an error in
 * the echo logic, and it is exactly what 012/013 fix.
 *
 * Error policy: ORE/FE/NE/PE are recorded in per-flag counters and the sticky
 * uart_error_bits mask; the byte is discarded (read SR then DR clears RXNE
 * and the error flags), LD3 is lit once and stays lit, and the loop keeps
 * running. Unlike the ADC/DMA errors in 010, UART errors are recoverable and
 * must not stop the console.
 *
 * Behaviour contract: see README "现象".
 */

/* LEDs on NUCLEO-F446ZE: LD1 green PB0, LD2 blue PB7, LD3 red PB14. */
#define LED_READY_PIN           (0U)   /* LD1: UART ready                  */
#define LED_RX_PIN              (7U)   /* LD2: toggles on every good byte  */
#define LED_ERROR_PIN           (14U)  /* LD3: any RX error seen (sticky)  */

#define STAT_COMMAND            (0x3FU) /* '?' */

#define UART_ERROR_MASK         (USART_SR_PE | USART_SR_FE | \
                                 USART_SR_NE | USART_SR_ORE)

/* ------------------------------------------------------------------------- */
/* Shared data                                                                */
/* ------------------------------------------------------------------------- */

/*
 * Result of board_clock_init(). Read it in the debugger when LD3 is on:
 * it tells which step of the clock rebuild failed.
 */
static volatile board_clock_status_t clock_status;

/* Observables for the debugger / README acceptance. */
volatile uint32_t uart_rx_bytes;       /* error-free bytes echoed            */
volatile uint32_t uart_echo_bytes;     /* bytes written back to the PC       */
volatile uint32_t uart_stat_requests;  /* '?' commands seen                  */
volatile uint32_t uart_last_byte;      /* last error-free byte received      */
volatile uint32_t uart_ore_count;      /* overrun error events               */
volatile uint32_t uart_fe_count;       /* framing error events               */
volatile uint32_t uart_ne_count;       /* noise error events                 */
volatile uint32_t uart_pe_count;       /* parity error events                */
volatile uint32_t uart_error_bits;     /* OR of observed USART_SR error bits */

/* ------------------------------------------------------------------------- */
/* Small helpers                                                              */
/* ------------------------------------------------------------------------- */

/*
 * Toggle one GPIOB LED with BSRR. The output state is read from ODR only to
 * decide which half of BSRR to write; the write itself is atomic and never
 * turns into an ODR read-modify-write (the 005-010 convention).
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

static void print_status(void)
{
    printf("STAT rx=%lu echo=%lu stat=%lu ORE=%lu FE=%lu NE=%lu PE=%lu err=0x%lX\n",
           (unsigned long)uart_rx_bytes,
           (unsigned long)uart_echo_bytes,
           (unsigned long)uart_stat_requests,
           (unsigned long)uart_ore_count,
           (unsigned long)uart_fe_count,
           (unsigned long)uart_ne_count,
           (unsigned long)uart_pe_count,
           (unsigned long)uart_error_bits);
}

/* ------------------------------------------------------------------------- */
/* main                                                                       */
/* ------------------------------------------------------------------------- */

int main(void)
{
    /* Clock checkpoint first: USART3's BRR is derived from PCLK1 = 45 MHz. */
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
        /* Same failure contract as 005-010: LD3 lit, console not started. */
        GPIOB->BSRR = (1U << LED_ERROR_PIN);

        while (1)
        {
            __WFI();
        }
    }

    board_console_init();

    uart_rx_bytes      = 0U;
    uart_echo_bytes    = 0U;
    uart_stat_requests = 0U;
    uart_last_byte     = 0U;
    uart_ore_count     = 0U;
    uart_fe_count      = 0U;
    uart_ne_count      = 0U;
    uart_pe_count      = 0U;
    uart_error_bits    = 0U;

    /* LD1 on = console ready. Banner goes through the printf() retarget. */
    GPIOB->BSRR = (1U << LED_READY_PIN);
    printf("\nexp011: USART3 polling echo @%lu 8N1; send '?' for stats\n",
           (unsigned long)BOARD_CONSOLE_BAUD_HZ);

    /*
     * Polling receive loop. No interrupts are enabled: the CPU is awake and
     * checking SR all the time. Reading SR at the top and DR below is the
     * required sequence: DR read clears RXNE, and (because SR was read
     * first) also clears ORE/FE/NE/PE. On an error the byte is dropped; on
     * a clean byte it is echoed and, for '?', followed by a status line.
     */
    for (;;)
    {
        uint32_t sr = USART3->SR;

        if ((sr & UART_ERROR_MASK) != 0U)
        {
            if ((sr & USART_SR_ORE) != 0U)
            {
                ++uart_ore_count;
            }

            if ((sr & USART_SR_FE) != 0U)
            {
                ++uart_fe_count;
            }

            if ((sr & USART_SR_NE) != 0U)
            {
                ++uart_ne_count;
            }

            if ((sr & USART_SR_PE) != 0U)
            {
                ++uart_pe_count;
            }

            uart_error_bits |= sr & UART_ERROR_MASK;

            /* SR was already read above; the DR read clears RXNE + errors. */
            (void)USART3->DR;

            GPIOB->BSRR = (1U << LED_ERROR_PIN);
            continue;
        }

        if ((sr & USART_SR_RXNE) == 0U)
        {
            continue;
        }

        uint32_t byte = USART3->DR & 0xFFU;

        ++uart_rx_bytes;
        uart_last_byte = byte;

        /* LD2 toggles for every good byte, so RX activity is visible. */
        led_toggle(LED_RX_PIN);

        board_console_putc((char)byte);
        ++uart_echo_bytes;

        if (byte == STAT_COMMAND)
        {
            ++uart_stat_requests;
            print_status();
        }
    }
}
