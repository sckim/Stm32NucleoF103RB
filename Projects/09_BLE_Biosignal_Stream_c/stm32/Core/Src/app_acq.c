/**
 * app_acq.c  —  [계층: HAL (ADC·DMA·TIM)]  고정 fs 획득 구현 (03 템플릿 app_adclog.c의 신호 경로)
 *
 * 하드웨어 대응 (RM0008)
 *   TIM3: PSC = 639 -> 100 kHz, ARR = 100000/fs - 1 (fs 250 Hz -> 399), CR2.MMS = 010 (TRGO = 업데이트)
 *   ADC1: CR2.EXTSEL = 100 (TIM3_TRGO), EXTTRIG, CONT = 0, CR1.SCAN, SQR3 = {CH0, CH1}, SMPR2 = 55.5 사이클, CR2.DMA
 *   DMA1 채널1: ADC1->DR -> s_buf[128], 반워드, 원형, HT·TC 인터럽트
 *
 * 절반 버퍼 마감: 절반 하나가 차는 시간 = 32 / fs (250 Hz에서 128 ms). HT 콜백에서 뒤 절반이, TC 콜백에서
 *   앞 절반이 아직 복사 전이면 DMA가 그것을 덮어쓰기 시작한 것이므로 overrun으로 센다(03과 같은 규칙).
 *
 * ISR vs 콜백
 *   DMA1_Channel1_IRQHandler (stm32f1xx_it.c, 진짜 ISR) -> HAL_DMA_IRQHandler
 *   -> HAL_ADC_ConvHalfCpltCallback / HAL_ADC_ConvCpltCallback (이 파일, ISR 문맥): "준비됨" 플래그만 세운다.
 */
#include "app_acq.h"

#define HALF (ACQ_NCH * ACQ_BLK)

static ADC_HandleTypeDef *s_hadc;
static TIM_HandleTypeDef *s_htim;
static uint16_t          s_buf[ACQ_BUFLEN];
static volatile uint8_t  s_rdy[2];       /* ISR은 1만, main은 0만 쓴다 */
static uint8_t           s_next;
static uint32_t          s_t;            /* 다음 블록 첫 샘플 번호 */
static uint8_t           s_run;
static volatile acq_stats_t s_st;

/* [콜백] DMA1 CH1 HTIF: 앞 절반이 찼다. DMA는 이제 뒤 절반을 덮어쓴다. */
void HAL_ADC_ConvHalfCpltCallback(ADC_HandleTypeDef *hadc)
{
    if (hadc != s_hadc) return;
    if (s_rdy[1]) s_st.overrun++;
    s_rdy[0] = 1;
}

/* [콜백] DMA1 CH1 TCIF: 뒤 절반이 찼다. DMA는 이제 앞 절반을 덮어쓴다. */
void HAL_ADC_ConvCpltCallback(ADC_HandleTypeDef *hadc)
{
    if (hadc != s_hadc) return;
    if (s_rdy[0]) s_st.overrun++;
    s_rdy[1] = 1;
}

void acq_init(ADC_HandleTypeDef *hadc, TIM_HandleTypeDef *htim)
{
    s_hadc = hadc;
    s_htim = htim;
    HAL_ADCEx_Calibration_Start(hadc);            /* ADC1->CR2.CAL */
}

uint32_t acq_fs(void) { return ACQ_TICK_HZ / (__HAL_TIM_GET_AUTORELOAD(s_htim) + 1U); }
uint8_t acq_running(void) { return s_run; }
const acq_stats_t *acq_get_stats(void) { return (const acq_stats_t *)&s_st; }

void acq_stop(void)
{
    HAL_TIM_Base_Stop(s_htim);                    /* TIM3->CR1.CEN = 0 */
    HAL_ADC_Stop_DMA(s_hadc);                     /* ADC1->CR2.DMA·ADON = 0, DMA1_Channel1->CCR.EN = 0 */
    s_run = 0;
}

void acq_set_fs(uint32_t fs_hz)
{
    acq_stop();
    __HAL_TIM_SET_AUTORELOAD(s_htim, ACQ_TICK_HZ / fs_hz - 1U);   /* TIM3->ARR */
}

void acq_start(void)
{
    acq_stop();
    s_rdy[0] = s_rdy[1] = 0;
    s_next = 0;
    s_t = 0;
    __HAL_TIM_SET_COUNTER(s_htim, 0);
    HAL_ADC_Start_DMA(s_hadc, (uint32_t *)s_buf, ACQ_BUFLEN);   /* CNDTR = 128부터 다시 */
    s_run = 1;
    HAL_TIM_Base_Start(s_htim);                   /* TIM3->CR1.CEN = 1 */
}

uint8_t acq_get(int16_t *dst, uint32_t *t0)
{
    if (!s_run || !s_rdy[s_next]) return 0;
    const uint16_t *src = &s_buf[s_next * HALF];
    for (uint32_t i = 0; i < HALF; i++)
        dst[i] = (int16_t)(((int32_t)src[i] - 2048) * 16);   /* 12비트 -> Q15 (<< 4) */
    s_rdy[s_next] = 0;                            /* 복사가 끝난 뒤 내린다 */
    s_next ^= 1U;
    *t0 = s_t;
    s_t += ACQ_BLK;
    s_st.blocks++;
    return 1;
}
