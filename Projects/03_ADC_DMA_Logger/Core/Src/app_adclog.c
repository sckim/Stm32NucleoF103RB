/**
 * app_adclog.c  —  [계층: HAL (ADC·DMA·TIM) + CMSIS(DWT)]  타이머 트리거 ADC 로거 구현
 *
 * 하드웨어 대응 (RM0008)
 *   TIM3: PSC = 639 -> 64 MHz / 640 = 100 kHz(10 us 눈금), ARR = 100000 / fs - 1, CR2.MMS = 010(TRGO = 업데이트)
 *   ADC1: CR2.EXTSEL = 100(TIM3_TRGO), CR2.EXTTRIG = 1, CR2.CONT = 0(트리거 한 번 = 스캔 한 번),
 *         CR1.SCAN = 1, SQR1.L = 1(변환 2개), SQR3 = {CH0, CH1}, SMPR2 = 55.5 사이클, CR2.DMA = 1(Start_DMA가 켠다)
 *         ADC 클럭 = PCLK2 64 MHz / 6 = 10.67 MHz. 채널당 (55.5 + 12.5) / 10.67 MHz = 6.4 us, 스캔 2채널 12.75 us
 *   DMA1 채널1: 주변장치(ADC1->DR) -> 메모리, 반워드, 메모리 증가, 원형. CCR.HTIE/TCIE로 반/끝 인터럽트
 *
 * 절반 버퍼(ping-pong) 규칙
 *   HT(앞 절반이 참) 순간 DMA는 뒤 절반을 쓰기 시작하고, TC 직후 다시 앞 절반을 덮어쓰기 시작한다.
 *   따라서 앞 절반은 HT부터 TC까지, 즉 "절반 하나가 차는 시간 = 32 / fs" 안에 복사해야 한다.
 *   fs = 100 Hz면 320 ms, 500 Hz면 64 ms. 마감 검사는 덮어쓰기가 시작되는 순간에 한다:
 *   HT 콜백에서 뒤 절반이, TC 콜백에서 앞 절반이 아직 "준비됨"(복사 전)이면 overrun으로 센다.
 *
 * ISR vs 콜백
 *   DMA1_Channel1_IRQHandler(stm32f1xx_it.c, 진짜 ISR) -> HAL_DMA_IRQHandler -> HAL_ADC_ConvHalfCpltCallback /
 *   HAL_ADC_ConvCpltCallback(이 파일, ISR 문맥). 콜백은 "준비됨" 플래그만 세우고 끝낸다.
 *   복사·서식·출력은 adclog_poll()(main 루프 작업)이 한다.
 */
#include "app_adclog.h"
#include <stdio.h>
#include <string.h>

#define HALF_LEN (ADCLOG_NCH * ADCLOG_NSCAN)

static ADC_HandleTypeDef *s_hadc;
static TIM_HandleTypeDef *s_htim;

static uint16_t          s_buf[ADCLOG_BUFLEN];   /* [ch0, ch1, ch0, ch1, ...] 인터리브 */
static volatile uint8_t  s_rdy[2];               /* 절반별 "준비됨". ISR은 1만 쓰고 main은 0만 쓴다 */
static uint8_t           s_next;                 /* 다음에 처리할 절반 (0 앞, 1 뒤) */
static uint32_t          s_n;                    /* 시작 후 스캔 번호 (시각 = n x (ARR+1) x 10 us) */
static uint8_t           s_run;
static uint8_t           s_mv, s_tcol = 1;
static volatile adclog_stats_t s_st;

/* ------------------------------------------------------------------------- */
/* HAL 콜백 (ISR 문맥) — 플래그만 세운다                                        */
/* ------------------------------------------------------------------------- */
/* [콜백] DMA1 CH1 HTIF: 앞 절반이 찼다. DMA는 지금 뒤 절반을 쓰고 있다. */
void HAL_ADC_ConvHalfCpltCallback(ADC_HandleTypeDef *hadc)
{
    if (hadc != s_hadc) return;
    if (s_rdy[1]) s_st.overrun++;    /* DMA가 이제 뒤 절반을 덮어쓰는데, 그 절반을 아직 복사하지 않았다 */
    s_rdy[0] = 1;
}

/* [콜백] DMA1 CH1 TCIF: 뒤 절반이 찼다. 원형 모드라 DMA는 앞 절반으로 되돌아간다. */
void HAL_ADC_ConvCpltCallback(ADC_HandleTypeDef *hadc)
{
    if (hadc != s_hadc) return;
    if (s_rdy[0]) s_st.overrun++;    /* DMA가 이제 앞 절반을 덮어쓰는데, 그 절반을 아직 복사하지 않았다 */
    s_rdy[1] = 1;
}

/* ------------------------------------------------------------------------- */
void adclog_init(ADC_HandleTypeDef *hadc, TIM_HandleTypeDef *htim)
{
    s_hadc = hadc;
    s_htim = htim;
    HAL_ADCEx_Calibration_Start(hadc);   /* ADC1->CR2.CAL = 1, 끝나면 하드웨어가 0으로 (변환 전 한 번) */
}

uint8_t adclog_running(void) { return s_run; }

uint32_t adclog_fs_centi(void)
{
    uint32_t arr = __HAL_TIM_GET_AUTORELOAD(s_htim);
    return (ADCLOG_TICK_HZ * 100U) / (arr + 1U);
}

void adclog_set_format(uint8_t unit_mv, uint8_t time_col) { s_mv = unit_mv; s_tcol = time_col; }

void adclog_stop(void)
{
    HAL_TIM_Base_Stop(s_htim);           /* TIM3->CR1.CEN = 0: TRGO가 멈추므로 새 변환이 없다 */
    HAL_ADC_Stop_DMA(s_hadc);            /* ADC1->CR2.DMA = 0, ADON = 0, DMA1_Channel1->CCR.EN = 0 */
    s_run = 0;
}

void adclog_start(void)
{
    adclog_stop();
    s_rdy[0] = s_rdy[1] = 0;
    s_next = 0;
    s_n = 0;
    __HAL_TIM_SET_COUNTER(s_htim, 0);    /* TIM3->CNT = 0 */
    /* DMA를 처음부터 다시 건다: CNDTR = 128, CMAR = s_buf. 이전에 반쯤 찬 버퍼가 섞이지 않는다 */
    HAL_ADC_Start_DMA(s_hadc, (uint32_t *)s_buf, ADCLOG_BUFLEN);
    uint32_t fc = adclog_fs_centi();
    printf("# fs=%lu.%02lu Hz unit=%s\n", (unsigned long)(fc / 100U), (unsigned long)(fc % 100U), s_mv ? "mV" : "count");
    printf(s_tcol ? "t_ms,a0,a1\n" : "a0,a1\n");
    s_run = 1;
    HAL_TIM_Base_Start(s_htim);          /* TIM3->CR1.CEN = 1: 첫 업데이트(1/fs 뒤)부터 변환 */
}

void adclog_set_fs(uint32_t fs_hz)
{
    if (fs_hz < ADCLOG_FS_MIN) fs_hz = ADCLOG_FS_MIN;
    if (fs_hz > ADCLOG_FS_MAX) fs_hz = ADCLOG_FS_MAX;
    uint8_t was = s_run;
    if (was) adclog_stop();
    __HAL_TIM_SET_AUTORELOAD(s_htim, ADCLOG_TICK_HZ / fs_hz - 1U);   /* TIM3->ARR */
    if (was) adclog_start();
}

const adclog_stats_t *adclog_get_stats(void) { return (const adclog_stats_t *)&s_st; }

/* 작업 함수 (main 루프). 준비된 절반이 있으면 복사하고 32줄을 CSV로 출력한다. */
void adclog_poll(void)
{
    if (!s_run || !s_rdy[s_next]) return;

    uint32_t c0 = DWT->CYCCNT;
    uint16_t blk[HALF_LEN];
    memcpy(blk, &s_buf[s_next * HALF_LEN], sizeof blk);   /* 64 반워드 복사: 수 us. 이후 DMA가 덮어도 무관 */
    s_rdy[s_next] = 0;
    s_next ^= 1U;

    uint32_t tick = __HAL_TIM_GET_AUTORELOAD(s_htim) + 1U;   /* 샘플 간격 [10 us] */
    for (uint32_t i = 0; i < ADCLOG_NSCAN; i++, s_n++)
    {
        uint32_t a0 = blk[i * ADCLOG_NCH + 0], a1 = blk[i * ADCLOG_NCH + 1];
        if (s_mv) { a0 = a0 * 3300U / 4095U; a1 = a1 * 3300U / 4095U; }   /* VREF+ = VDDA = 3.3 V 가정 */
        if (s_tcol)
        {
            uint64_t t = (uint64_t)s_n * tick;                    /* 10 us 단위 */
            printf("%lu.%02lu,%lu,%lu\n", (unsigned long)(t / 100U), (unsigned long)(t % 100U),
                   (unsigned long)a0, (unsigned long)a1);
        }
        else
        {
            printf("%lu,%lu\n", (unsigned long)a0, (unsigned long)a1);
        }
    }
    s_st.halves++;
    s_st.samples += ADCLOG_NSCAN;
    uint32_t us = (DWT->CYCCNT - c0) / (SystemCoreClock / 1000000U);
    if (us > s_st.max_copy_us) s_st.max_copy_us = us;
}
