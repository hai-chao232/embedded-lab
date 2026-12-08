#include "board_clock.h"

#include "stm32f4xx.h"

/*
 * Experiment 010: ADC + timer trigger + circular DMA -- the first time a
 * peripheral-to-memory DMA stream feeds a buffer while the CPU does other
 * work instead of waiting for each conversion.
 *
 * 009 polled ADC1_IN3 with software triggers: the CPU owned every conversion
 * and spun on EOC. 010 hands the pacing to TIM3 and the data movement to
 * DMA2 Stream 0, which is exactly what the ADC1 DMA request line is for:
 *
 *   TIM3_CH1 (PA6, 10 kHz) --CC1 event--> ADC1_IN3 --DR--> DMA2 Stream0 Ch0
 *        |                                                        |
 *        +-- PA6/D12 monitor (LA)                    buffer[256] (half-word)
 *                                                                 |
 *                                          HT/TC IRQ every 128 samples
 *                                                                 |
 *                                          CPU processes one half, WFI again
 *
 * The buffer is circular. The DMA writes half 0, raises HT, writes half 1,
 * raises TC, wraps to half 0, ... The CPU treats the just-completed half as
 * stable and processes it while the DMA fills the other half. A 10 kHz sample
 * rate with 256 half-word samples gives 12.8 ms per half, far more than the
 * time needed to average 128 samples, so the CPU sleeps most of the time.
 *
 * Why TIM3_CH1 / PA6: the ADC's regular external trigger can select
 * "TIM3 CC1 event" (EXTSEL = 0111). TIM3_CH1 is also routed to PA6 (AF2),
 * which is Arduino D12, so the LA can see the actual trigger edge instead
 * of an internal TRGO that has no pin. PWM mode 2 makes PA6 rise at the CC1
 * compare match, i.e. at the exact edge that starts the conversion. 006 used
 * TIM3_CH3/PB0 for its PWM; 010 uses TIM3_CH1/PA6 and is a separate target.
 *
 * Why DMA2 Stream 0 Channel 0: this is ADC1's DMA request mapping (RM0390
 * Table 29; the STM32F446 EVAL ADC DMA example uses the same stream/channel).
 * ADC1->DR is 16-bit data in a 32-bit register; PSIZE = MSIZE = half-word,
 * PINC = 0, MINC = 1, circular mode, HT and TC interrupts. DDS = 1 in the
 * ADC keeps the requests coming after the DMA reloads NDTR; without DDS the
 * stream would stop after the first buffer.
 *
 * Why 10 kHz: 480-cycle sampling at ADCCLK 22.5 MHz is 21.9 us per
 * conversion, i.e. 45.7 kSPS maximum. 10 kHz leaves a 4.5x margin, gives a
 * comfortable 12.8 ms CPU budget per half-buffer, and is easy to measure on
 * the LA. 010 is about the data path, not about pushing the ADC to its limit.
 * 100 kHz is used to show that triggers arriving while a conversion is
 * already running are ignored (there is no trigger queue) -- it is not an
 * OVR injection. OVR is injected by stopping the DMA so DR is never read.
 *
 * Why no calibration: the F446 ADC_CR2 has no CAL/RSTCAL bits (RM0390
 * §13.13.3), same as 009.
 *
 * Failure handling: ADC overrun has its own interrupt (OVRIE); a DMA bus /
 * FIFO / direct-mode error has the DMA stream's error interrupt. Either one
 * stops TIM3 and DMA2 Stream 0, lights LD3, and leaves the reason in
 * adc_error / dma_error_flags. A stopped trigger source (TIM3 CEN = 0) does
 * not raise an error; adc_blocks simply stops, which is visible in the
 * debugger but is not auto-detected (a production system would add a
 * watchdog/timebase; see README "延伸").
 *
 * Behaviour contract: see README "现象".
 */

/* ------------------------------------------------------------------------- */
/* Geometry                                                                   */
/* ------------------------------------------------------------------------- */

#define ADC_PIN                 (3U)   /* PA3 = Arduino A0 = CN9 pin 1        */
#define ADC_CHANNEL             (3U)   /* PA3 = ADC1_IN3                      */

#define ADC_FULL_SCALE          (4095U)
#define ADC_VREF_MV             (3300U)

#define ADC_BUFFER_SIZE         (256U)
#define ADC_HALF_SIZE           (ADC_BUFFER_SIZE / 2U)

#define ADC1_DMA_CHANNEL        (0U)   /* ADC1 = DMA2 Stream0 channel 0       */

#define TIM3_CLK_HZ             (90000000U)
#define TIM3_PSC                (89U)  /* 90 MHz / 90 = 1 MHz counter clock   */
#define TIM3_ARR                (99U)  /* 1 MHz / 100 = 10 kHz trigger        */
#define TIM3_CCR1               (50U)  /* 50% duty; CC1 match at 50 us        */
#define ADC_TRIGGER_HZ          (10000U)

#define DMA_IRQ_PRIORITY        (1U)
#define ADC_IRQ_PRIORITY        (1U)

#define LED_TOGGLE_HALVES       (32U)  /* ~0.4 s at 78.125 halves/s           */

#define ADC_ERR_NONE            (0U)
#define ADC_ERR_OVERRUN         (1U)
#define ADC_ERR_DMA             (2U)

_Static_assert(ADC_PIN == 3U, "A0 on CN9 is PA3");
_Static_assert(ADC_CHANNEL == 3U, "PA3 is ADC1_IN3");
_Static_assert(ADC_BUFFER_SIZE <= 0xFFFFU, "DMA NDTR is 16-bit");
_Static_assert((ADC_BUFFER_SIZE % 2U) == 0U, "buffer must have two halves");
_Static_assert(ADC_HALF_SIZE > 0U, "half-buffer must not be empty");
_Static_assert(ADC1_DMA_CHANNEL == 0U, "ADC1 is DMA2 Stream0 channel 0");
_Static_assert(TIM3_PSC <= 0xFFFFU, "TIM3 PSC is 16-bit");
_Static_assert(TIM3_ARR <= 0xFFFFU, "TIM3 ARR is 16-bit");
_Static_assert(TIM3_CCR1 <= TIM3_ARR, "CCR1 must be within the period");
_Static_assert((TIM3_CLK_HZ / (TIM3_PSC + 1U) / (TIM3_ARR + 1U)) == ADC_TRIGGER_HZ,
               "TIM3 PSC/ARR must produce the 10 kHz sample rate");
_Static_assert(BOARD_APB1_TIMER_HZ == TIM3_CLK_HZ,
               "TIM3 must run at 90 MHz on this platform");

/* ------------------------------------------------------------------------- */
/* Shared data                                                                */
/* ------------------------------------------------------------------------- */

/*
 * ADC samples written by DMA2 Stream 0, half-word per conversion. volatile
 * because the DMA is the writer and the CPU reads the completed half.
 */
static volatile uint16_t adc_buffer[ADC_BUFFER_SIZE];

/* Half-buffer hand-off between the DMA ISR and main. */
static volatile uint32_t half_ready;
static volatile uint32_t completed_half;
static volatile uint32_t processing;

/* Observables for the debugger / README acceptance. */
volatile uint32_t adc_last;        /* last raw sample of the processed half   */
volatile uint32_t adc_avg;         /* average raw value of the processed half */
volatile uint32_t adc_mv;          /* average in millivolts                   */
volatile uint32_t adc_min;         /* minimum raw value since reset           */
volatile uint32_t adc_max;         /* maximum raw value since reset           */
volatile uint32_t adc_blocks;      /* processed half-buffers since reset      */
volatile uint32_t adc_missed;      /* half completed before previous processed*/
volatile uint32_t adc_error;       /* ADC_ERR_*                               */
volatile uint32_t dma_error_flags; /* TEIF0/DMEIF0/FEIF0 snapshot, 0 = none   */

static uint32_t heartbeat_div;

/*
 * Result of the Clock checkpoint. Read it in the debugger when LD3 is on:
 * it tells which step of board_clock_init() failed.
 */
static volatile board_clock_status_t clock_status;

/* ------------------------------------------------------------------------- */
/* Small helpers                                                              */
/* ------------------------------------------------------------------------- */

/*
 * The ADC needs tSTAB (3 us max) after ADON before the first conversion is
 * accurate. At 180 MHz this crude volatile loop is far longer than that even
 * with an optimistic two-cycle body; no timer is configured for this wait.
 */
static void adc_stabilization_delay(void)
{
    for (volatile uint32_t i = 0U; i < 1000U; ++i)
    {
        __NOP();
    }
}

/*
 * Endpoint-fit conversion: 0 -> 0 mV, 4095 -> 3300 mV. Adding half the
 * divisor rounds to the nearest millivolt. The product stays below 2^32 for
 * any 16-bit raw value, so a left-aligned result cannot wrap.
 */
static uint32_t adc_raw_to_mv(uint32_t raw)
{
    return (raw * ADC_VREF_MV + (ADC_FULL_SCALE / 2U)) / ADC_FULL_SCALE;
}

/* ------------------------------------------------------------------------- */
/* ADC1: channel 3, timer-triggered, DMA requests, overrun interrupt          */
/* ------------------------------------------------------------------------- */

static void adc_init(void)
{
    /*
     * PA3 analog (MODER = 11, no pull). The ADC input is only connected in
     * analog mode; input mode disconnects it from the sample-and-hold.
     */
    RCC->AHB1ENR |= RCC_AHB1ENR_GPIOAEN;
    (void)(RCC->AHB1ENR & RCC_AHB1ENR_GPIOAEN);

    GPIOA->MODER &= ~(3U << (ADC_PIN * 2U));
    GPIOA->MODER |=  (3U << (ADC_PIN * 2U));
    GPIOA->PUPDR &= ~(3U << (ADC_PIN * 2U));

    /* ADC1 is on APB2; the common register block is clocked with it. */
    RCC->APB2ENR |= RCC_APB2ENR_ADC1EN;
    (void)(RCC->APB2ENR & RCC_APB2ENR_ADC1EN);

    /*
     * ADCPRE = 01 -> PCLK2 / 4 = 22.5 MHz. The reset value 00 would be
     * 45 MHz at PCLK2 = 90 MHz, above the 36 MHz datasheet limit.
     * Independent mode; temperature sensor and VBAT channels off.
     */
    ADC123_COMMON->CCR = ADC_CCR_ADCPRE_0;

    /* 12-bit, scan off, overrun interrupt enabled. */
    ADC1->CR1 = ADC_CR1_OVRIE;

    /* ADON = 0 while writing the channel/sample/sequence registers. */
    ADC1->CR2 = 0U;
    ADC1->SMPR2 = ADC_SMPR2_SMP3;       /* channel 3: 111 = 480 cycles     */
    ADC1->SQR1 = 0U;                    /* L = 0: one conversion           */
    ADC1->SQR3 = (ADC_CHANNEL << ADC_SQR3_SQ1_Pos);  /* SQ1 = channel 3  */

    /*
     * Power on and arm the external trigger:
     *   DMA = 1   -> a DMA request after each conversion
     *   DDS = 1   -> keep requesting after circular NDTR reload
     *   EXTEN = 01 (rising edge)
     *   EXTSEL = 0111 (TIM3_CC1)
     *   CONT = 0, EOCS = 0, ALIGN = 0
     * The timer is still stopped, so no conversion starts yet.
     */
    ADC1->CR2 = ADC_CR2_ADON
              | ADC_CR2_DMA
              | ADC_CR2_DDS
              | ADC_CR2_EXTEN_0
              | ADC_CR2_EXTSEL_0
              | ADC_CR2_EXTSEL_1
              | ADC_CR2_EXTSEL_2;

    adc_stabilization_delay();

    /* Clear stale flags from a debugger reload; reading DR clears EOC. */
    ADC1->SR = 0U;
    (void)ADC1->DR;

    /* ADC overrun (OVR) has its own vector, shared by ADC1/2/3. */
    NVIC_SetPriority(ADC_IRQn, ADC_IRQ_PRIORITY);
    NVIC_ClearPendingIRQ(ADC_IRQn);
    NVIC_EnableIRQ(ADC_IRQn);
}

/* ------------------------------------------------------------------------- */
/* DMA2 Stream 0 Channel 0: ADC1 -> adc_buffer, circular, half-word            */
/* ------------------------------------------------------------------------- */

static void dma_init(void)
{
    RCC->AHB1ENR |= RCC_AHB1ENR_DMA2EN;
    (void)(RCC->AHB1ENR & RCC_AHB1ENR_DMA2EN);

    /* RM0390 §9.3.18: EN must read 0 before the stream is configured. */
    DMA2_Stream0->CR &= ~DMA_SxCR_EN;

    while ((DMA2_Stream0->CR & DMA_SxCR_EN) != 0U)
    {
    }

    DMA2->LIFCR = DMA_LIFCR_CTCIF0 | DMA_LIFCR_CHTIF0
                | DMA_LIFCR_CTEIF0 | DMA_LIFCR_CDMEIF0 | DMA_LIFCR_CFEIF0;

    DMA2_Stream0->PAR  = (uint32_t)&ADC1->DR;
    DMA2_Stream0->M0AR = (uint32_t)adc_buffer;
    DMA2_Stream0->NDTR = ADC_BUFFER_SIZE;

    /*
     * Peripheral-to-memory (DIR = 00), channel 0 (ADC1), memory increment,
     * no peripheral increment, half-word both sides, circular, HT + TC
     * interrupts, error interrupts. Direct mode: PSIZE = MSIZE, no packing.
     *
     * CHSEL = 000 for channel 0. Do NOT write DMA_SxCR_CHSEL_0 here: that
     * CMSIS macro is CHSEL[0] (field value 001 = channel 1), not "channel 0".
     * Channel 0 means the whole CHSEL field stays zero.
     */
    DMA2_Stream0->CR = (ADC1_DMA_CHANNEL << DMA_SxCR_CHSEL_Pos)
                     | DMA_SxCR_MINC
                     | DMA_SxCR_PSIZE_0
                     | DMA_SxCR_MSIZE_0
                     | DMA_SxCR_CIRC
                     | DMA_SxCR_HTIE
                     | DMA_SxCR_TCIE
                     | DMA_SxCR_TEIE
                     | DMA_SxCR_DMEIE;

    DMA2_Stream0->FCR = DMA_SxFCR_FEIE;

    NVIC_SetPriority(DMA2_Stream0_IRQn, DMA_IRQ_PRIORITY);
    NVIC_ClearPendingIRQ(DMA2_Stream0_IRQn);
    NVIC_EnableIRQ(DMA2_Stream0_IRQn);
}

/* ------------------------------------------------------------------------- */
/* TIM3: 10 kHz CC1 trigger + PA6 (D12) monitor                               */
/* ------------------------------------------------------------------------- */

static void timer_init(void)
{
    RCC->APB1ENR |= RCC_APB1ENR_TIM3EN;
    (void)(RCC->APB1ENR & RCC_APB1ENR_TIM3EN);

    /*
     * PA6 = TIM3_CH1, AF2, push-pull. This pin is only the trigger monitor
     * for the LA; the ADC trigger is the internal CC1 compare event. PWM
     * mode 2 makes the pin rise at the compare match, so the LA sees the
     * same edge that starts the conversion.
     */
    GPIOA->MODER &= ~(3U << (6U * 2U));
    GPIOA->MODER |=  (2U << (6U * 2U));
    GPIOA->OTYPER &= ~(1U << 6U);
    GPIOA->OSPEEDR &= ~(3U << (6U * 2U));
    GPIOA->PUPDR &= ~(3U << (6U * 2U));
    GPIOA->AFR[0] = (GPIOA->AFR[0] & ~(0xFUL << (6U * 4U)))
                  | (2UL << (6U * 4U));

    TIM3->CR1 = 0U;

    TIM3->PSC = TIM3_PSC;
    TIM3->ARR = TIM3_ARR;
    TIM3->CCR1 = TIM3_CCR1;

    /* OC1M = 111: PWM mode 2 (high from CCR1 to ARR), preload enabled. */
    TIM3->CCMR1 = TIM_CCMR1_OC1M | TIM_CCMR1_OC1PE;
    TIM3->CCER = TIM_CCER_CC1E;    /* active high, output enabled */

    TIM3->EGR = TIM_EGR_UG;        /* load PSC/ARR/CCR1 */
    TIM3->SR = 0U;                 /* clear UIF/CC1IF */
    TIM3->CNT = 0U;
    TIM3->DIER = 0U;               /* the timer itself never interrupts */
    TIM3->CR2 = 0U;                /* no TRGO; the ADC uses CC1 */
}

/* ------------------------------------------------------------------------- */
/* Half-buffer handling                                                       */
/* ------------------------------------------------------------------------- */

/*
 * Called from the DMA ISR for the half that just completed. LD2 (PB7) is a
 * scope monitor: it toggles once per half, so the LA sees a 39 Hz square
 * (25.6 ms full buffer, 12.8 ms half). LD1 is the slow human heartbeat and
 * is toggled from process_half().
 */
static void dma_signal_half(uint32_t half)
{
    if ((half_ready != 0U) || (processing != 0U))
    {
        ++adc_missed;   /* CPU is late: previous half pending or in progress */
    }

    completed_half = half;
    half_ready = 1U;

    /* BSRR is atomic and only touches PB7; never read-modify-write ODR. */
    if ((GPIOB->ODR & (1U << 7U)) != 0U)
    {
        GPIOB->BSRR = (1U << (7U + 16U));
    }
    else
    {
        GPIOB->BSRR = (1U << 7U);
    }
}

/*
 * Process one completed half while the DMA fills the other one. The loop is
 * 128 half-word reads plus min/max/sum; a few microseconds at 180 MHz, well
 * inside the 12.8 ms half period.
 */
static void process_half(uint32_t half)
{
    uint32_t base = half * ADC_HALF_SIZE;
    uint32_t sum = 0U;
    uint32_t min = 0xFFFFU;
    uint32_t max = 0U;
    uint32_t last = 0U;

    for (uint32_t i = 0U; i < ADC_HALF_SIZE; ++i)
    {
        uint32_t v = adc_buffer[base + i];

        sum += v;

        if (v < min)
        {
            min = v;
        }

        if (v > max)
        {
            max = v;
        }

        last = v;
    }

    adc_last = last;
    adc_avg  = (sum + (ADC_HALF_SIZE / 2U)) / ADC_HALF_SIZE;
    adc_mv   = adc_raw_to_mv(adc_avg);

    if (min < adc_min)
    {
        adc_min = min;
    }

    if (max > adc_max)
    {
        adc_max = max;
    }

    ++adc_blocks;

    if (++heartbeat_div >= LED_TOGGLE_HALVES)
    {
        heartbeat_div = 0U;

        if ((GPIOB->ODR & (1U << 0U)) != 0U)
        {
            GPIOB->BSRR = (1U << (0U + 16U));
        }
        else
        {
            GPIOB->BSRR = (1U << 0U);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Interrupt handlers                                                         */
/* ------------------------------------------------------------------------- */

/*
 * DMA2 Stream 0: HT/TC flag hand-off, or a terminal DMA error. The error
 * path stops the trigger and the stream, lights LD3, and leaves the reason
 * in adc_error / dma_error_flags for the debugger.
 */
void DMA2_Stream0_IRQHandler(void)
{
    uint32_t isr = DMA2->LISR;
    uint32_t err_mask = DMA_LISR_TEIF0 | DMA_LISR_DMEIF0 | DMA_LISR_FEIF0;

    if ((isr & err_mask) != 0U)
    {
        dma_error_flags = isr & err_mask;

        DMA2->LIFCR = DMA_LIFCR_CTCIF0 | DMA_LIFCR_CHTIF0
                    | DMA_LIFCR_CTEIF0 | DMA_LIFCR_CDMEIF0 | DMA_LIFCR_CFEIF0;

        adc_error |= ADC_ERR_DMA;
        TIM3->CR1 = 0U;
        DMA2_Stream0->CR &= ~DMA_SxCR_EN;

        GPIOB->BSRR = (1U << (0U + 16U)) | (1U << (7U + 16U)) | (1U << 14U);

        return;
    }

    if ((isr & DMA_LISR_HTIF0) != 0U)
    {
        DMA2->LIFCR = DMA_LIFCR_CHTIF0;
        dma_signal_half(0U);
    }

    if ((isr & DMA_LISR_TCIF0) != 0U)
    {
        DMA2->LIFCR = DMA_LIFCR_CTCIF0;
        dma_signal_half(1U);
    }
}

/*
 * ADC overrun (OVR): the DMA did not read DR before the next conversion
 * completed. Detection is enabled because DMA = 1. Clear OVR, stop the
 * trigger and stream, and report ADC_ERR_OVERRUN. At the normal 10 kHz rate
 * this must not happen; the stopped-DMA fault injection is what makes it
 * happen (over-triggering alone just gets triggers ignored, not OVR).
 */
void ADC_IRQHandler(void)
{
    uint32_t sr = ADC1->SR;

    if ((sr & ADC_SR_OVR) != 0U)
    {
        ADC1->SR = 0U;   /* OVR is rc_w0; clear it before leaving */

        adc_error |= ADC_ERR_OVERRUN;
        TIM3->CR1 = 0U;
        DMA2_Stream0->CR &= ~DMA_SxCR_EN;

        GPIOB->BSRR = (1U << (0U + 16U)) | (1U << (7U + 16U)) | (1U << 14U);
    }
}

/* ------------------------------------------------------------------------- */
/* main                                                                       */
/* ------------------------------------------------------------------------- */

int main(void)
{
    /* Clock checkpoint first: ADCCLK and TIM3 both derive from it. */
    clock_status = board_clock_init();

    /* GPIOB holds LD1 (PB0, heartbeat), LD2 (PB7, half monitor) and LD3
       (PB14, failure). */
    RCC->AHB1ENR |= RCC_AHB1ENR_GPIOBEN;
    (void)(RCC->AHB1ENR & RCC_AHB1ENR_GPIOBEN);

    GPIOB->MODER &= ~((3U << (0U * 2U)) | (3U << (7U * 2U)) | (3U << (14U * 2U)));
    GPIOB->MODER |=  ((1U << (0U * 2U)) | (1U << (7U * 2U)) | (1U << (14U * 2U)));
    GPIOB->OTYPER &= ~((1U << 0U) | (1U << 7U) | (1U << 14U));
    GPIOB->OSPEEDR &= ~((3U << (0U * 2U)) | (3U << (7U * 2U)) | (3U << (14U * 2U)));
    GPIOB->PUPDR &= ~((3U << (0U * 2U)) | (3U << (7U * 2U)) | (3U << (14U * 2U)));

    /* All LEDs off before anything else happens. */
    GPIOB->BSRR = (1U << (0U + 16U)) | (1U << (7U + 16U)) | (1U << (14U + 16U));

    if (clock_status != BOARD_CLOCK_OK)
    {
        /* Same failure contract as 005-009: LD3 lit, nothing else started. */
        GPIOB->BSRR = (1U << 14U);

        while (1)
        {
            __WFI();
        }
    }

    adc_init();
    dma_init();
    timer_init();

    adc_last        = 0U;
    adc_avg         = 0U;
    adc_mv          = 0U;
    adc_min         = ADC_FULL_SCALE;
    adc_max         = 0U;
    adc_blocks      = 0U;
    adc_missed      = 0U;
    adc_error       = ADC_ERR_NONE;
    dma_error_flags = 0U;
    half_ready      = 0U;
    completed_half  = 0U;
    processing      = 0U;
    heartbeat_div   = 0U;

    /* Make the stream/timer configuration visible before the IRQs open. */
    __DSB();
    __enable_irq();

    /*
     * Order matters: the DMA stream must be ready before TIM3 produces the
     * first CC1 event, otherwise the ADC's first DMA request would be lost.
     */
    DMA2_Stream0->CR |= DMA_SxCR_EN;
    TIM3->CR1 |= TIM_CR1_CEN;

    for (;;)
    {
        if (adc_error != 0U)
        {
            /* LD1/LD2 off, LD3 on; reason in adc_error / dma_error_flags. */
            GPIOB->BSRR = (1U << (0U + 16U)) | (1U << (7U + 16U)) | (1U << 14U);

            while (1)
            {
                __WFI();
            }
        }

        /*
         * Sleep until a half-buffer is ready. Mask around the check/WFI pair:
         * if the DMA IRQ were taken between them, WFI could sleep with
         * half_ready already set; with PRIMASK = 1 WFI still wakes on the
         * pending IRQ, so the window is closed.
         */
        __disable_irq();

        if (half_ready == 0U)
        {
            __WFI();
        }

        __enable_irq();

        if (half_ready != 0U)
        {
            __disable_irq();

            uint32_t half = completed_half;
            half_ready = 0U;
            processing = 1U;

            __enable_irq();

            process_half(half);

            __disable_irq();
            processing = 0U;
            __enable_irq();
        }
    }
}
