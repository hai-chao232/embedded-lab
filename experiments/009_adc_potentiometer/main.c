#include "board_clock.h"

#include "stm32f4xx.h"

/*
 * Experiment 009: ADC potentiometer sampling -- the first time the MCU
 * measures an analog voltage instead of a digital level.
 *
 * 002 read a pin as 0/1 and 007 measured a digital frequency with a timer.
 * 009 goes one step earlier in the signal chain: a 10 k potentiometer
 * divides 3.3 V, and the 12-bit SAR ADC converts the wiper voltage into a
 * code in ADC1->DR. The CPU starts one conversion with SWSTART, polls EOC,
 * reads DR, and converts the code to millivolts.
 *
 * Signal chain:
 *
 *   3.3 V --[ 10 k pot ]-- GND
 *                  |
 *                  +-- A0 (CN9 pin 1) = PA3 = ADC1_IN3
 *                        |
 *                        +-- sample-and-hold --> SAR --> ADC1->DR
 *
 *   PCLK2 90 MHz --ADCPRE /4--> ADCCLK 22.5 MHz
 *   SMP3 = 480 cycles -> Tconv = 492 ADCCLK cycles ~ 21.9 us
 *   SWSTART -> EOC -> read DR -> mv = raw * 3300 / 4095
 *
 * No timer trigger, no DMA, no interrupt: this is the ADC-only baseline.
 * The CPU owns every conversion. 010 replaces the polling loop with a timer
 * trigger and DMA; 011 will print the value over UART.
 *
 * Why ADC1 / PA3: on NUCLEO-F446ZE, Arduino A0 is CN9 pin 1 = PA3 =
 * ADC123_IN3 (UM1974 Table 18). ADC1 is the simplest independent ADC, and
 * PA3 has no alternate-function conflict for this experiment.
 *
 * Why ADCCLK /4: ADC_CCR.ADCPRE resets to 00 = PCLK2/2. After the 180 MHz
 * clock baseline PCLK2 is 90 MHz, so the reset setting would be 45 MHz,
 * above the 36 MHz datasheet limit (DS10693 Table 74). /4 = 22.5 MHz is the
 * fastest legal setting. The prescaler lives in ADC_CCR, not RCC_CFGR.
 *
 * Why 480 cycles: the pot plus jumper wires is a high-impedance source;
 * 480 cycles is the longest sample time and leaves plenty of margin for the
 * 4 pF sample capacitor. The cost is speed: ~45 kSPS ceiling, far more than
 * a hand-turned pot needs. 010 will revisit the tradeoff.
 *
 * No software calibration: this device's ADC_CR2 has no CAL/RSTCAL bits
 * (RM0390 §13.13.3), so there is no user calibration sequence to run. The
 * code only honors the tSTAB power-up wait (DS10693: 3 us max).
 *
 * Why polling: 009 is deliberately the smallest ADC configuration. EOCS=0
 * and DMA=0 disable overrun detection (RM0390 §13.8.3); the loop reads DR
 * before the next SWSTART, so no conversion is ever overwritten. 010 adds
 * the timer trigger and DMA precisely because polling costs 100% CPU.
 *
 * Behaviour contract: see README "现象".
 */

/* ------------------------------------------------------------------------- */
/* Sampling geometry                                                          */
/*                                                                            */
/* ADC1_IN3, 12-bit, right-aligned. 4095 is the full-scale code; the mV        */
/* conversion uses an endpoint fit (0 -> 0 mV, 4095 -> 3300 mV), which differs */
/* from the ideal 4096-denominator by at most 1 LSB.                          */
/* ------------------------------------------------------------------------- */

#define ADC_PIN                 (3U)   /* PA3 = Arduino A0 = CN9 pin 1        */
#define ADC_CHANNEL             (3U)   /* PA3 = ADC1_IN3                      */

#define ADC_FULL_SCALE          (4095U)
#define ADC_VREF_MV             (3300U)

#define ADC_STAB_LOOPS          (1000U)
#define ADC_SPIN_LIMIT          (100000U)
#define ADC_HEARTBEAT_SAMPLES   (20000U)

#define ADC_ERR_NONE            (0U)
#define ADC_ERR_EOC_TIMEOUT     (1U)

_Static_assert(ADC_PIN == 3U, "A0 on CN9 is PA3");
_Static_assert(ADC_CHANNEL == 3U, "PA3 is ADC1_IN3");

/*
 * Observables for the debugger / README acceptance. Written by the sampling
 * loop, read by the debugger at any time. volatile keeps the loop honest and
 * the symbols visible in an optimised build.
 */
volatile uint32_t adc_raw;       /* last 12-bit conversion result           */
volatile uint32_t adc_mv;        /* last result in millivolts                */
volatile uint32_t adc_min;       /* minimum raw value since reset            */
volatile uint32_t adc_max;       /* maximum raw value since reset            */
volatile uint32_t adc_samples;   /* successful conversions since reset       */
volatile uint32_t adc_error;     /* ADC_ERR_*                                */

/*
 * Result of the Clock checkpoint. Read it in the debugger when LD3 is on:
 * it tells which step of board_clock_init() failed. 009 keeps the 180 MHz
 * baseline so ADCCLK has a known parent and every experiment on the board
 * runs the same clock tree.
 */
static volatile board_clock_status_t clock_status;

/*
 * The ADC needs tSTAB (3 us max) after ADON before the first conversion is
 * accurate. At 180 MHz this crude volatile loop is far longer than that even
 * with an optimistic two-cycle body; no timer is configured in 009, and this
 * is a power-up delay rather than a timed measurement.
 */
static void adc_stabilization_delay(void)
{
    for (volatile uint32_t i = 0U; i < ADC_STAB_LOOPS; ++i)
    {
        __NOP();
    }
}

/*
 * Endpoint-fit conversion: 0 -> 0 mV, 4095 -> 3300 mV. Adding half the
 * divisor rounds to the nearest millivolt. The product stays below 2^32 even
 * for a 16-bit raw value, so a misconfigured (left-aligned) result cannot
 * wrap around.
 */
static uint32_t adc_raw_to_mv(uint32_t raw)
{
    return (raw * ADC_VREF_MV + (ADC_FULL_SCALE / 2U)) / ADC_FULL_SCALE;
}

/*
 * One-time ADC1 setup:
 *   - PA3 analog, no pull;
 *   - ADC1 clock on APB2, ADCCLK = PCLK2 / 4 = 22.5 MHz;
 *   - 12-bit, scan off, one conversion per SWSTART, right aligned;
 *   - channel 3, 480-cycle sample time;
 *   - ADON on, tSTAB wait, stale flags cleared.
 */
static void adc_init(void)
{
    /* PA3 analog: MODER = 11, no pull. Analog mode also disables the
       Schmitt trigger, so the pin is a clean ADC input. */
    RCC->AHB1ENR |= RCC_AHB1ENR_GPIOAEN;
    (void)(RCC->AHB1ENR & RCC_AHB1ENR_GPIOAEN);

    GPIOA->MODER &= ~(3U << (ADC_PIN * 2U));
    GPIOA->MODER |=  (3U << (ADC_PIN * 2U));
    GPIOA->PUPDR &= ~(3U << (ADC_PIN * 2U));

    /* ADC1 is an APB2 peripheral; the common register block is clocked
       with it. */
    RCC->APB2ENR |= RCC_APB2ENR_ADC1EN;
    (void)(RCC->APB2ENR & RCC_APB2ENR_ADC1EN);

    /*
     * ADCPRE = 01 -> PCLK2 / 4 = 22.5 MHz. The reset value 00 would be
     * 45 MHz at PCLK2 = 90 MHz, above the 36 MHz datasheet limit.
     * Independent mode; temperature sensor and VBAT channels off.
     */
    ADC123_COMMON->CCR = ADC_CCR_ADCPRE_0;

    ADC1->CR1 = 0U;                     /* 12-bit, scan off, no interrupts */
    ADC1->CR2 = 0U;                     /* ADON = 0 while configuring      */
    ADC1->SMPR2 = ADC_SMPR2_SMP3;       /* channel 3: 111 = 480 cycles     */
    ADC1->SQR1 = 0U;                    /* L = 0: one conversion           */
    ADC1->SQR3 = (ADC_CHANNEL << ADC_SQR3_SQ1_Pos);  /* SQ1 = channel 3  */

    /*
     * Power on and wait tSTAB. The ADC has no CAL/RSTCAL bits on this
     * device (RM0390 §13.13.3), so there is no calibration step to run.
     */
    ADC1->CR2 = ADC_CR2_ADON;
    adc_stabilization_delay();

    /*
     * A debugger reload without reset can leave EOC/OVR/STRT set from the
     * previous run. They are rc_w0; clear them before the first SWSTART.
     * Reading DR also clears EOC.
     */
    ADC1->SR = 0U;
    (void)ADC1->DR;
}

/*
 * Start one software-triggered conversion and wait for EOC. Returns 1 and
 * stores the 12-bit result on success, 0 on timeout. The timeout is much
 * longer than one conversion (100000 CPU iterations vs ~22 us) and turns a
 * missing ADC clock / ADON=0 / wrong trigger configuration into a visible
 * LD3 failure instead of a silent hang.
 */
static uint32_t adc_sample_once(uint32_t *raw)
{
    ADC1->CR2 |= ADC_CR2_SWSTART;

    for (uint32_t spin = 0U; spin < ADC_SPIN_LIMIT; ++spin)
    {
        if ((ADC1->SR & ADC_SR_EOC) != 0U)
        {
            *raw = ADC1->DR & 0xFFFFU;  /* reading DR clears EOC */
            return 1U;
        }
    }

    return 0U;
}

int main(void)
{
    /* Clock checkpoint first: ADCCLK is derived from PCLK2. */
    clock_status = board_clock_init();

    /* GPIOB holds LD1 (PB0, heartbeat) and LD3 (PB14, failure). */
    RCC->AHB1ENR |= RCC_AHB1ENR_GPIOBEN;
    (void)(RCC->AHB1ENR & RCC_AHB1ENR_GPIOBEN);

    /* Both pins: plain output, push-pull, low speed, no pull (as 005-008). */
    GPIOB->MODER &= ~((3U << (0U * 2U)) | (3U << (14U * 2U)));
    GPIOB->MODER |=  ((1U << (0U * 2U)) | (1U << (14U * 2U)));
    GPIOB->OTYPER &= ~((1U << 0U) | (1U << 14U));
    GPIOB->OSPEEDR &= ~((3U << (0U * 2U)) | (3U << (14U * 2U)));
    GPIOB->PUPDR &= ~((3U << (0U * 2U)) | (3U << (14U * 2U)));

    /* Both LEDs off before anything else happens. */
    GPIOB->BSRR = (1U << (0U + 16U)) | (1U << (14U + 16U));

    if (clock_status != BOARD_CLOCK_OK)
    {
        /* Same failure contract as 005-008: LD3 lit, nothing else started. */
        GPIOB->BSRR = (1U << 14U);

        while (1)
        {
            __WFI();
        }
    }

    adc_init();

    adc_raw     = 0U;
    adc_mv      = 0U;
    adc_min     = ADC_FULL_SCALE;
    adc_max     = 0U;
    adc_samples = 0U;
    adc_error   = ADC_ERR_NONE;

    uint32_t led_divider = 0U;

    /*
     * Polling loop. Each iteration = one conversion + mV conversion +
     * min/max bookkeeping. There is no delay: the ADC conversion time
     * (~22 us) is the natural pace, and the CPU is deliberately busy.
     */
    for (;;)
    {
        uint32_t raw;

        if (adc_sample_once(&raw) == 0U)
        {
            /* Error path: LD1 off, LD3 lit, stop sampling. */
            adc_error = ADC_ERR_EOC_TIMEOUT;
            GPIOB->BSRR = (1U << (0U + 16U)) | (1U << 14U);

            while (1)
            {
                __WFI();
            }
        }

        adc_raw = raw;
        adc_mv  = adc_raw_to_mv(raw);

        if (raw < adc_min)
        {
            adc_min = raw;
        }

        if (raw > adc_max)
        {
            adc_max = raw;
        }

        ++adc_samples;

        /*
         * Heartbeat: the sample counter is the only timebase in 009.
         * At ~45 kSPS, 20000 samples is roughly 0.45 s per toggle.
         */
        if (++led_divider >= ADC_HEARTBEAT_SAMPLES)
        {
            led_divider = 0U;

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
}
