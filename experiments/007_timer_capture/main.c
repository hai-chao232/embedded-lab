#include "board_clock.h"

#include "stm32f4xx.h"

/*
 * Experiment 007: input capture -- the first time the MCU measures an external
 * signal instead of generating one.
 *
 * 005 gave the system a timebase (TIM7, 1 ms). 006 used a timer channel to
 * *drive* a pin: software wrote CCR3 and the compare unit produced a waveform.
 * 007 reverses the direction: an edge arriving on PA0 latches the current
 * counter value into CCR1, and software only reads that timestamp. The CPU
 * never samples the pin, never polls, and its interrupt latency does not enter
 * the measurement -- the timestamp is taken by hardware at the edge.
 *
 * Signal chain:
 *
 *   board B: PB0 / TIM3_CH3, fixed 50% duty, 1 kHz (10 kHz / 100 kHz variants)
 *     -- wire --> board A: PA0 / TIM2_CH1 (AF1)
 *
 *   TIM2CLK 90 MHz -> PSC 89 -> 1 MHz counter, free-running 32-bit
 *     -> rising edge on TI1 -> CCR1 <- CNT, CC1IF
 *     -> NVIC IRQ28 -> TIM2_IRQHandler
 *     -> period = CCR1_now - CCR1_last
 *     -> freq_hz = 1 MHz / period
 *
 * Why TIM2 and not TIM3: TIM2 is 32-bit. At 1 MHz a 16-bit TIM3 wraps every
 * 65.5 ms, so any signal below ~15 Hz would need overflow handling on top of
 * input capture. TIM2 at 1 MHz has a 4295 s span, which keeps this experiment
 * about capture only. TIM1/TIM8 are advanced-control timers (MOE/BDTR) and
 * TIM5 would duplicate TIM2; PA0's AF1 is TIM2_CH1, which is the classic
 * input-capture pin on this family.
 *
 * Why the source is a dedicated firmware target: 006's breathing envelope
 * reaches 0% and 100% duty, where PB0 has no edges for about 3 ms. A
 * rising-edge capture sees that gap as a ~3 ms period (~333 Hz), not 1 kHz.
 * 007 therefore uses exp007_pwm_source with a fixed 50% duty; see README.
 *
 * Scope: frequency only. Duty cycle would need PWM input mode (two channels
 * mapped to the same TI1), and a signal-loss timeout would need a second
 * timebase. Both are deliberately left as extensions; see README "延伸".
 *
 * Behavior contract: see README "现象".
 */

/* ------------------------------------------------------------------------- */
/* Capture timebase                                                           */
/*                                                                            */
/* TIM2CLK is PCLK1 x2 = 90 MHz. PSC is deliberately hard-coded, same         */
/* philosophy as 005/006: the known source frequency is the measuring         */
/* instrument for the clock tree. If the platform clock is wrong, the         */
/* measured frequency is wrong in proportion (2x, 4x), which is the symptom   */
/* the README asks you to interpret. Deriving PSC from                        */
/* board_clock_apb1_timer_hz() would silently hide a clock-tree bug.          */
/*                                                                            */
/* PSC 89 -> 1 MHz: one count is 1 us, which makes the expected period for    */
/* 1 kHz exactly 1000 counts. For 100 kHz, use PSC 8 (10 MHz, 100 counts) or  */
/* PSC 0 (90 MHz, 900 counts); the README has the resolution table.           */
/* ------------------------------------------------------------------------- */

#ifndef CAPTURE_PSC
#define CAPTURE_PSC         (89U)   /* 90 MHz / 90 = 1 MHz counter clock         */
#endif

#define CAPTURE_CLK_HZ      (90000000U / (CAPTURE_PSC + 1U))

/* Free-running 32-bit counter: no update event, no overflow interrupt. */
#define CAPTURE_ARR         (0xFFFFFFFFU)

#define CAPTURE_IRQ_PRIORITY (1U)

_Static_assert(CAPTURE_PSC <= 0xFFFFU, "TIM2 PSC is a 16-bit register");
_Static_assert((90000000U % (CAPTURE_PSC + 1U)) == 0U,
               "TIM2PCLK must divide evenly by (PSC + 1)");

/*
 * Measurement results. All are written only by TIM2_IRQHandler and read by
 * the debugger; volatile keeps them visible and prevents the ISR's writes
 * from being optimized away.
 *
 * capture_count counts *valid periods*, i.e. it increments once per edge
 * after the first one. At 1 kHz it gains about 1000 per second.
 */
volatile uint32_t period_ticks;        /* last valid period, in TIM2 counts */
volatile uint32_t freq_hz;             /* CAPTURE_CLK_HZ / period_ticks      */
volatile uint32_t capture_count;       /* valid period measurements          */
volatile uint32_t overcapture_count;   /* CC1OF events (captures lost)      */
volatile uint32_t last_capture;        /* CNT at the previous rising edge    */
volatile uint8_t  capture_valid;       /* last_capture holds a real edge     */

/*
 * Result of the Clock checkpoint. Read it in the debugger when LD3 is on: it
 * tells which step of board_clock_init() failed.
 */
static volatile board_clock_status_t clock_status;

int main(void)
{
    /* Clock checkpoint first: every number below assumes 180 MHz SYSCLK. */
    clock_status = board_clock_init();

    /* GPIOA holds PA0, the TIM2_CH1 input. */
    RCC->AHB1ENR |= RCC_AHB1ENR_GPIOAEN;
    (void)(RCC->AHB1ENR & RCC_AHB1ENR_GPIOAEN);

    /*
     * PA0: alternate function (MODER0 = 10), AF1 = TIM2_CH1, pull-down.
     * The pull-down defines the input when the source board is unplugged;
     * without it PA0 would float and could capture noise edges.
     */
    GPIOA->MODER &= ~(3U << (0U * 2U));
    GPIOA->MODER |=  (2U << (0U * 2U));
    GPIOA->AFR[0] = (GPIOA->AFR[0] & ~(0xFU << (0U * 4U)))
                  | (1U << (0U * 4U));
    GPIOA->PUPDR &= ~(3U << (0U * 2U));
    GPIOA->PUPDR |=  (2U << (0U * 2U));

    /* GPIOB holds LD3 (PB14); it is the clock-failure flag, as in 005/006. */
    RCC->AHB1ENR |= RCC_AHB1ENR_GPIOBEN;
    (void)(RCC->AHB1ENR & RCC_AHB1ENR_GPIOBEN);

    GPIOB->MODER &= ~(3U << (14U * 2U));
    GPIOB->MODER |=  (1U << (14U * 2U));
    GPIOB->OTYPER &= ~(1U << 14U);
    GPIOB->OSPEEDR &= ~(3U << (14U * 2U));
    GPIOB->PUPDR &= ~(3U << (14U * 2U));
    GPIOB->BSRR = (1U << (14U + 16U));

    if (clock_status != BOARD_CLOCK_OK)
    {
        /*
         * Clock checkpoint failed: the MCU is still running from HSI at
         * 16 MHz, so a frequency measured against a 1 MHz capture timebase
         * would be meaningless. LD3 (red) stays lit; no capture is started.
         */
        GPIOB->BSRR = (1U << 14U);

        while (1)
        {
            __WFI();
        }
    }

    /* TIM2 is an APB1 peripheral; its kernel clock is PCLK1 x2 = 90 MHz. */
    RCC->APB1ENR |= RCC_APB1ENR_TIM2EN;
    (void)(RCC->APB1ENR & RCC_APB1ENR_TIM2EN);

    /* Start from a known state: counter stopped, no capture interrupt. */
    TIM2->CR1  = 0U;
    TIM2->DIER = 0U;
    TIM2->CCER = 0U;

    TIM2->PSC = CAPTURE_PSC;
    TIM2->ARR = CAPTURE_ARR;
    TIM2->CNT = 0U;

    /*
     * Channel 1 as input: CC1S = 01 maps IC1 to TI1 (PA0). IC1PSC = 00
     * captures every edge; IC1F = 0000 disables the digital filter (the
     * source is a clean push-pull square wave; the filter is a fault-
     * injection knob, see README).
     */
    TIM2->CCMR1 = (TIM2->CCMR1 & ~(TIM_CCMR1_CC1S | TIM_CCMR1_IC1PSC | TIM_CCMR1_IC1F))
                | TIM_CCMR1_CC1S_0;

    /*
     * Preload registers (PSC/ARR) transfer to their shadows only on an update
     * event, so generate one by software before starting. Side effect: UG
     * sets UIF; no update interrupt is enabled, but clear it to keep SR clean.
     */
    TIM2->EGR = TIM_EGR_UG;
    TIM2->SR  = 0U;

    /*
     * CC1P = 0: capture on the rising edge. With a 50% source this measures
     * one period per edge; the polarity does not change the period as long
     * as the source duty is stable. CC1E = 1 connects TI1 to IC1.
     */
    TIM2->CCER = TIM_CCER_CC1E;
    TIM2->DIER = TIM_DIER_CC1IE;

    /* IRQ 28 -> NVIC->ISER[0] bit 28, dedicated TIM2 vector. */
    NVIC_SetPriority(TIM2_IRQn, CAPTURE_IRQ_PRIORITY);
    NVIC_ClearPendingIRQ(TIM2_IRQn);
    NVIC_EnableIRQ(TIM2_IRQn);

    last_capture      = 0U;
    capture_valid     = 0U;
    capture_count     = 0U;
    overcapture_count = 0U;
    period_ticks      = 0U;
    freq_hz           = 0U;

    /* Start the free-running counter. The first edge arrives when it arrives. */
    TIM2->CR1 = TIM_CR1_CEN;

    /* Make the timer/NVIC configuration visible before opening the IRQ gate. */
    __DSB();
    __enable_irq();

    /*
     * The CPU sleeps; every rising edge wakes it once. At 1 kHz that is 1000
     * wake-ups per second, at 100 kHz 100000 -- the ISR is deliberately tiny.
     */
    while (1)
    {
        __WFI();
    }
}

/*
 * TIM2 capture interrupt, once per rising edge on PA0.
 *
 * The timestamp in CCR1 was latched by hardware at the edge; this ISR only
 * subtracts and divides. Interrupt latency therefore does not affect the
 * measured period. If the CPU is so late that a second edge arrives before
 * CC1IF is read, CC1OF is set and that edge is lost: the ISR must not treat
 * the stale/overwritten CCR1 as a fresh timestamp. It increments
 * overcapture_count and clears capture_valid so the next edge re-synchronises.
 */
void TIM2_IRQHandler(void)
{
    uint32_t sr = TIM2->SR;

    if ((sr & TIM_SR_CC1IF) == 0U)
    {
        return;
    }

    /*
     * Read CCR1 before checking the overcapture flag. RM0390 §17.4.5 (SR):
     *   - CC1IF is cleared by reading CCR1;
     *   - CC1OF is set when a capture lands while CC1IF was already high,
     *     and is cleared only by writing 0 -- the CCR1 read does not clear it.
     * An edge that arrives before this read (while CC1IF is still high)
     * leaves CC1OF set; checking it after the read catches the overcapture
     * instead of using the overwritten CCR1 as a fresh timestamp.
     *
     * Do NOT write SR to clear CC1IF here: the read already cleared it. If an
     * edge arrives *after* this read, it sets CC1IF again (not CC1OF); leaving
     * that flag set lets the NVIC re-enter and process the capture. Writing SR
     * here would clear the new flag, lose one edge, and double the next period.
     */
    uint32_t now = TIM2->CCR1;

    if ((TIM2->SR & TIM_SR_CC1OF) != 0U)
    {
        /*
         * Capture overrun: at least one edge was lost. Do not use CCR1 as a
         * period endpoint; both flags are rc_w0, so write 0 to clear them
         * (writing 1 to the other bits leaves them untouched).
         */
        TIM2->SR = ~(TIM_SR_CC1IF | TIM_SR_CC1OF);

        ++overcapture_count;
        capture_valid = 0U;

        return;
    }

    if (capture_valid == 0U)
    {
        /* First edge after start / after an overrun: only establish a base. */
        last_capture  = now;
        capture_valid = 1U;

        return;
    }

    /*
     * uint32_t subtraction is modulo 2^32, so one counter wrap is harmless.
     * At 1 MHz one wrap is 4295 s; the source is 1 kHz or faster.
     */
    uint32_t period = now - last_capture;
    last_capture = now;

    if (period != 0U)
    {
        period_ticks = period;
        freq_hz      = CAPTURE_CLK_HZ / period;

        ++capture_count;
    }
}
