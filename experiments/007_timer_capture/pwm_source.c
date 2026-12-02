#include "board_clock.h"

#include "stm32f4xx.h"

/*
 * Experiment 007 companion: fixed 50% PWM source for the second board.
 *
 * 007 needs a known external square wave on board A's PA0. The obvious
 * candidate, 006, is not suitable: its breathing envelope reaches 0% and
 * 100% duty, where PB0 has no edges for about 3 ms (the endpoint is held for
 * two 1 ms PWM periods and merges with the adjacent 99.9% / 0.1% period).
 * A rising-edge capture would read that gap as a ~3 ms period, i.e. ~333 Hz,
 * not 1 kHz. So 007 ships its own tiny source instead of reusing 006:
 *
 *   board B PB0 / TIM3_CH3, fixed 50% duty, PWM_FREQ_HZ = 1 kHz by default
 *
 *   TIM3CLK 90 MHz -> PSC 89 -> 1 MHz counter
 *     -> ARR = 1 MHz / f - 1
 *     -> CCR3 = (ARR + 1) / 2  (exact 50%)
 *     -> PWM mode 1 on PB0, no interrupt, CPU sleeps in WFI
 *
 * Frequency table (PSC = 89, 1 MHz counter):
 *
 *   PWM_FREQ_HZ | TIM3_ARR | CCR3 | high time | note
 *   ------------+----------+------+-----------+---------------------------
 *       1000    |   999    | 500  |   500 us  | default, matches 006's PWM
 *      10000    |    99    |  50  |    50 us  |
 *     100000    |     9    |   5  |     5 us  | use 10 MHz capture timebase
 *
 * Change PWM_FREQ_HZ and reflash this target on board B. The static asserts
 * reject frequencies that do not divide the 1 MHz counter or cannot produce
 * an exact 50% duty (an odd number of counter states).
 *
 * Why PB0: it is TIM3_CH3 (AF2), the same pin 006 already uses, so the source
 * is a known-good PWM path and the wiring is the same. PB0 also drives LD1;
 * at 100 kHz the LED load is visible on the LA, so check the edges there.
 * If they are too slow, PB1 / TIM3_CH4 (AF2) is the no-LED alternative.
 *
 * This target has no interrupt and no timebase of its own: the timer runs the
 * waveform in hardware, the CPU only configures it and sleeps. It is a test
 * fixture for 007, not a new experiment -- that is why it lives in
 * experiments/007_timer_capture/ next to the capture firmware.
 */

#ifndef PWM_FREQ_HZ
#define PWM_FREQ_HZ          (1000U)   /* 1000 / 10000 / 100000 */
#endif

#define TIM3_PSC             (89U)    /* 90 MHz / 90 = 1 MHz counter clock */
#define TIM3_COUNTER_HZ      (90000000U / (TIM3_PSC + 1U))

/* ARR = counter clock / PWM frequency - 1; 1000 states -> 50% -> CCR3 = 500. */
#define TIM3_ARR             ((TIM3_COUNTER_HZ / PWM_FREQ_HZ) - 1U)
#define TIM3_DUTY            ((TIM3_ARR + 1U) / 2U)

_Static_assert(TIM3_PSC <= 0xFFFFU, "TIM3 PSC is a 16-bit register");
_Static_assert((90000000U % (TIM3_PSC + 1U)) == 0U,
               "TIM3PCLK must divide evenly by (PSC + 1)");
_Static_assert(TIM3_COUNTER_HZ % PWM_FREQ_HZ == 0U,
               "PWM_FREQ_HZ must divide the 1 MHz counter clock");
_Static_assert((TIM3_COUNTER_HZ / PWM_FREQ_HZ) % 2U == 0U,
               "exact 50% duty needs an even number of counter states");
_Static_assert(TIM3_ARR <= 0xFFFFU, "TIM3 ARR is a 16-bit register");
_Static_assert(TIM3_DUTY <= 0xFFFFU, "TIM3 CCR3 is a 16-bit compare register");

/* LD3 is the clock-failure flag, same contract as 005/006/007 capture. */
static volatile board_clock_status_t clock_status;

int main(void)
{
    clock_status = board_clock_init();

    /* GPIOB holds PB0 (TIM3_CH3) and PB14 (LD3). */
    RCC->AHB1ENR |= RCC_AHB1ENR_GPIOBEN;
    (void)(RCC->AHB1ENR & RCC_AHB1ENR_GPIOBEN);

    /*
     * PB0 and PB14 (LD3): plain outputs first, push-pull, no pull. PB0
     * deliberately stays a GPIO output until the clock checkpoint passes:
     * on the failure path TIM3 is never enabled, and an AF input fed by an
     * unclocked peripheral is not a documented low level. GPIO-low makes
     * "no edges on clock failure" explicit (same fix as 006).
     * Medium speed on PB0 keeps the 100 kHz edges clean enough for the LA
     * and the capture input; 1 kHz would be fine with low speed as well.
     */
    GPIOB->MODER &= ~((3U << (0U * 2U)) | (3U << (14U * 2U)));
    GPIOB->MODER |=  ((1U << (0U * 2U)) | (1U << (14U * 2U)));
    GPIOB->OTYPER &= ~((1U << 0U) | (1U << 14U));
    GPIOB->OSPEEDR &= ~((3U << (0U * 2U)) | (3U << (14U * 2U)));
    GPIOB->OSPEEDR |=  (2U << (0U * 2U));
    GPIOB->PUPDR &= ~((3U << (0U * 2U)) | (3U << (14U * 2U)));

    /* Both LEDs off before the clock check. */
    GPIOB->BSRR = (1U << (0U + 16U)) | (1U << (14U + 16U));

    if (clock_status != BOARD_CLOCK_OK)
    {
        /*
         * Clock checkpoint failed: the 1 MHz counter and the PWM frequency
         * are both wrong, so do not start the source. LD3 (red) stays lit;
         * PB0 is still a GPIO output driven low, so the capture board sees
         * no edges by construction.
         */
        GPIOB->BSRR = (1U << 14U);

        while (1)
        {
            __WFI();
        }
    }

    /*
     * Clock is good: hand PB0 to TIM3. MODER0 = 10 (alternate function),
     * AFR[0] nibble 0 = AF2 = TIM3_CH3. From here on ODR has no effect on
     * PB0 -- the timer owns the pin.
     */
    GPIOB->MODER = (GPIOB->MODER & ~(3U << (0U * 2U)))
                 | (2U << (0U * 2U));
    GPIOB->AFR[0] = (GPIOB->AFR[0] & ~(0xFU << (0U * 4U)))
                  | (2U << (0U * 4U));

    /* TIM3 is an APB1 peripheral; kernel clock PCLK1 x2 = 90 MHz. */
    RCC->APB1ENR |= RCC_APB1ENR_TIM3EN;
    (void)(RCC->APB1ENR & RCC_APB1ENR_TIM3EN);

    /* Start from a known state: counter stopped, channel off. */
    TIM3->CR1  = 0U;
    TIM3->DIER = 0U;       /* no interrupt: the waveform is pure hardware */
    TIM3->CCER = 0U;

    TIM3->PSC  = TIM3_PSC;
    TIM3->ARR  = TIM3_ARR;
    TIM3->CNT  = 0U;
    TIM3->CCR3 = TIM3_DUTY;

    /*
     * Channel 3 as output: CC3S = 00, OC3M = 110 (PWM mode 1), OC3PE = 1.
     * CC3S is writable only while CC3E = 0 (RM0390 TIM2-5 CCMR2), which is
     * why CCER is still 0 here.
     */
    TIM3->CCMR2 = (TIM3->CCMR2 & ~(TIM_CCMR2_CC3S | TIM_CCMR2_OC3M))
                | TIM_CCMR2_OC3M_2 | TIM_CCMR2_OC3M_1
                | TIM_CCMR2_OC3PE;

    /* ARPE = 1: ARR is preloaded too; UG below transfers PSC/ARR/CCR3. */
    TIM3->CR1 = TIM_CR1_ARPE;

    TIM3->EGR = TIM_EGR_UG;
    TIM3->SR  = 0U;        /* clear the UIF that UG just set (rc_w0) */

    /* CC3P = 0: active high; CC3E = 1: OC3REF reaches PB0. */
    TIM3->CCER = TIM_CCER_CC3E;

    /* Start the fixed-frequency source. No CPU involvement from here on. */
    TIM3->CR1 |= TIM_CR1_CEN;

    while (1)
    {
        __WFI();
    }
}
