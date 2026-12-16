/*
 * platform/stm32f446ze/console/board_console.c
 *
 * USART3 hardware setup and polled TX on the NUCLEO-F446ZE ST-LINK virtual
 * COM port. No stdio and no heap live here; the printf retarget is in
 * board_console_stdio.c. See board_console.h for the contract.
 *
 * Hardware path (UM1974 §7.9, Table 9/12; DS10693 Table 11):
 *   PD8 = USART3_TX, AF7  --(SB5 ON)--> ST-LINK USART (virtual COM port)
 *   PD9 = USART3_RX, AF7  --(SB6 ON)--> ST-LINK USART (virtual COM port)
 * The board leaves SB5/SB6 and SB7/SB4 ON by default: PD8/PD9 reach both the
 * ST-LINK and the ST morpho headers. Do not drive PD8/PD9 from an external
 * UART while SB5/SB6 are still connected to the ST-LINK.
 *
 * Clocking: USART3 is on APB1 (PCLK1 = 45 MHz after board_clock_init()).
 * Using over-sampling by 16 (OVER8 = 0), the reference manual gives
 *
 *   baud = fCK / (16 * USARTDIV)
 *
 * and USART_BRR holds USARTDIV as a 12-bit mantissa plus a 4-bit fraction,
 * so BRR = round(fCK / baud). For 45 MHz / 115200 that is 390.625 -> 391
 * (0x187), i.e. 115089.5 baud, about -0.10 % from nominal.
 *
 * This file deliberately leaves RX untouched beyond enabling RE: 011 polls
 * USART3->SR/DR itself and 012 services RX/TX from its own USART3_IRQHandler.
 */

#include "board_console.h"

#include "board_clock.h"
#include "stm32f4xx.h"

/* ------------------------------------------------------------------------- */
/* Compile-time contract                                                      */
/* ------------------------------------------------------------------------- */

#define CONSOLE_BRR_NOMINAL \
    ((BOARD_PCLK1_HZ + (BOARD_CONSOLE_BAUD_HZ / 2U)) / BOARD_CONSOLE_BAUD_HZ)

_Static_assert(BOARD_CONSOLE_BAUD_HZ != 0U, "console baud rate must be non-zero");
_Static_assert(CONSOLE_BRR_NOMINAL >= 16U,
               "with OVER8=0 the maximum baud rate is PCLK1/16 (BRR >= 16)");
_Static_assert(CONSOLE_BRR_NOMINAL <= 0xFFFFU, "USART_BRR is a 16-bit register");

/*
 * Rounding the divider must stay close to the requested baud rate. The error
 * is |PCLK1 - baud * BRR| / (baud * BRR); require it to be at most 2 %, which
 * is well inside the receiver tolerance for an 8N1 frame.
 */
#define CONSOLE_BAUD_PRODUCT  (BOARD_CONSOLE_BAUD_HZ * CONSOLE_BRR_NOMINAL)
#define CONSOLE_BAUD_ERROR    \
    ((BOARD_PCLK1_HZ >= CONSOLE_BAUD_PRODUCT) \
         ? (BOARD_PCLK1_HZ - CONSOLE_BAUD_PRODUCT) \
         : (CONSOLE_BAUD_PRODUCT - BOARD_PCLK1_HZ))

_Static_assert((CONSOLE_BAUD_ERROR * 100U) <= (CONSOLE_BAUD_PRODUCT * 2U),
               "rounded BRR must stay within 2 % of the requested baud rate");

/* ------------------------------------------------------------------------- */
/* Initialization                                                             */
/* ------------------------------------------------------------------------- */

void board_console_hw_init(void)
{
    uint32_t pclk1;
    uint32_t brr;

    /*
     * GPIOD and USART3 clocks. The read-back gives the enable a chance to
     * propagate before the peripheral registers are touched (same pattern as
     * the other platform/experiment clock enables).
     */
    RCC->AHB1ENR |= RCC_AHB1ENR_GPIODEN;
    (void)(RCC->AHB1ENR & RCC_AHB1ENR_GPIODEN);

    RCC->APB1ENR |= RCC_APB1ENR_USART3EN;
    (void)(RCC->APB1ENR & RCC_APB1ENR_USART3EN);

    /*
     * PD8/PD9 alternate function 7 (USART3_TX/USART3_RX), push-pull, no
     * pull resistor. Use the AFR[1] half of the register: PD8 is AFR[1][3:0]
     * and PD9 is AFR[1][7:4].
     */
    GPIOD->MODER &= ~((3U << (8U * 2U)) | (3U << (9U * 2U)));
    GPIOD->MODER |=  ((2U << (8U * 2U)) | (2U << (9U * 2U)));
    GPIOD->OTYPER &= ~((1U << 8U) | (1U << 9U));
    GPIOD->OSPEEDR &= ~((3U << (8U * 2U)) | (3U << (9U * 2U)));
    GPIOD->PUPDR &= ~((3U << (8U * 2U)) | (3U << (9U * 2U)));
    GPIOD->AFR[1] = (GPIOD->AFR[1]
                     & ~((0xFUL << 0U) | (0xFUL << 4U)))
                  | ((7UL << 0U) | (7UL << 4U));

    /* Disable the periphery before reprogramming the frame format. */
    USART3->CR1 = 0U;
    USART3->CR2 = 0U;   /* 1 stop bit, asynchronous mode, no clock output  */
    USART3->CR3 = 0U;   /* no DMA, no RS-485, no hardware flow control     */

    /*
     * BRR = round(fCK / baud) when OVER8 = 0 (16x over-sampling). Derive
     * fCK from the real APB1 prescaler rather than hard-coding 45 MHz, and
     * round to the nearest integer so the fractional field is chosen the
     * same way RM0390 recommends.
     */
    pclk1 = board_clock_pclk1_hz();
    brr = (pclk1 + (BOARD_CONSOLE_BAUD_HZ / 2U)) / BOARD_CONSOLE_BAUD_HZ;
    USART3->BRR = (uint16_t)brr;

    /*
     * Clear stale status/data from a debugger restart. Reading SR followed
     * by DR is the same sequence that clears RXNE and the error flags.
     */
    (void)USART3->SR;
    (void)USART3->DR;

    /*
     * Enable the USART first, then the transmitter and receiver (RM0390
     * §25.4.2/§25.4.3). TXE is set after TE and the transmitter is idle;
     * the first board_console_putc() may write immediately.
     */
    USART3->CR1 = USART_CR1_UE;
    USART3->CR1 |= USART_CR1_TE | USART_CR1_RE;
}

/* ------------------------------------------------------------------------- */
/* Transmit                                                                   */
/* ------------------------------------------------------------------------- */

void board_console_putc(char c)
{
    /* Wait until the transmit register is empty, then hand over the byte. */
    while ((USART3->SR & USART_SR_TXE) == 0U)
    {
    }

    USART3->DR = (uint8_t)c;
}
