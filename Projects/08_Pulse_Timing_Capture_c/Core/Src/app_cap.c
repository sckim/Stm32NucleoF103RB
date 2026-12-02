/**
 * app_cap.c  —  [계층: HAL(입력 캡처·콜백) + 레지스터]  펄스 시각 측정 구현
 *
 * 입력 캡처가 하는 일 (RM0008 15.3.5, 디지털논리로는 "에지 검출기 + 래치")
 *   입력 핀 -> 동기화·디지털 필터(ICxF) -> 에지 검출(CCxP: 상승/하강) -> 그 순간의 CNT를 CCRx에 래치, SR.CCxIF = 1.
 *   CPU가 늦게 와도 시각은 하드웨어가 잡은 값이다. 소프트웨어 지연은 측정값에 들어가지 않는다.
 *   F1은 한 채널이 상승·하강 중 하나만 잡으므로, 같은 핀(TIx)을 두 채널에 연결한다(직접 TI + 간접 TI).
 *
 * 64비트 시각 = (넘침 횟수 << 16) | CCRx
 *   CNT는 16비트라 1 us 눈금이면 65.536 ms마다 0으로 돈다. 넘칠 때마다(업데이트 이벤트) s_ovf를 1 올린다.
 *   함정: 넘침 직후에 캡처가 일어나면, 같은 ISR 진입에서 CCxIF와 UIF가 둘 다 서 있다. HAL_TIM_IRQHandler는
 *   캡처 콜백을 넘침 콜백보다 먼저 부르므로, 캡처 콜백 시점의 s_ovf는 아직 1 작다.
 *   그래서 "UIF가 서 있고 CCR 값이 작으면(< 0x8000, 즉 넘침 뒤에 잡힌 값) s_ovf + 1"로 고친다.
 *   CCR 값이 크면(넘침 직전에 잡힌 값) 고치지 않는다. 캡처와 넘침 사이가 반 바퀴(32768 눈금)보다 가깝다는 가정이다.
 *
 * 오버캡처 (SR.CCxOF): CCRx를 읽기 전에 다음 캡처가 오면 앞 값이 사라지고 CCxOF가 선다. 세고 0을 써서 지운다.
 *
 * ISR vs 콜백
 *   TIM3_IRQHandler (stm32f1xx_it.c, 진짜 ISR) -> HAL_TIM_IRQHandler
 *   -> HAL_TIM_IC_CaptureCallback (이 파일, ISR 문맥): 64비트 시각을 만들어 이벤트 큐에 넣기만 한다
 *   -> HAL_TIM_PeriodElapsedCallback (이 파일, ISR 문맥): s_ovf++
 *   주기·폭·지연 계산과 출력은 cap_poll()(main 루프 작업)이 한다.
 */
#include "app_cap.h"
#include <stdio.h>

#define QSIZE 64U                     /* 2의 거듭제곱 */
#define QMASK (QSIZE - 1U)

typedef struct { uint64_t t; uint32_t ch; } ev_t;   /* ch: 0 A상승, 1 A하강, 2 B상승, 3 B하강 */

static TIM_HandleTypeDef *s_cap, *s_test;
static volatile uint32_t  s_ovf;
static ev_t               s_q[QSIZE];
static volatile uint32_t  s_qh, s_qt;  /* 생산자(ISR) 하나, 소비자(main) 하나 -> 잠금 없음 (02와 같은 규칙) */
static uint8_t            s_run, s_fine, s_print;
static cap_stats_t        s_st;

static uint64_t s_last_rise[2];
static uint8_t  s_have_rise[2];
static uint64_t s_last_period[2];     /* 출력용: 직전 주기 */

static const uint32_t s_chan[4] = { TIM_CHANNEL_1, TIM_CHANNEL_2, TIM_CHANNEL_3, TIM_CHANNEL_4 };

/* ------------------------------------------------------------------------- */
/* HAL 콜백 (ISR 문맥)                                                         */
/* ------------------------------------------------------------------------- */
/* [콜백] 업데이트 이벤트(CNT 넘침, SR.UIF): 64비트 시각의 윗부분 */
void HAL_TIM_PeriodElapsedCallback(TIM_HandleTypeDef *htim)
{
    if (htim == s_cap) s_ovf++;
}

/* [콜백] 캡처 (SR.CCxIF). htim->Channel이 어느 채널인지 알려 준다 */
void HAL_TIM_IC_CaptureCallback(TIM_HandleTypeDef *htim)
{
    if (htim != s_cap) return;
    uint32_t idx;
    switch (htim->Channel)
    {
        case HAL_TIM_ACTIVE_CHANNEL_1: idx = 0; break;
        case HAL_TIM_ACTIVE_CHANNEL_2: idx = 1; break;
        case HAL_TIM_ACTIVE_CHANNEL_3: idx = 2; break;
        default:                       idx = 3; break;
    }
    uint32_t ccr = HAL_TIM_ReadCapturedValue(htim, s_chan[idx]);   /* TIM3->CCRx 읽기 (CCxIF도 지워진다) */
    uint32_t ovf = s_ovf;
    if (__HAL_TIM_GET_FLAG(htim, TIM_FLAG_UPDATE) && ccr < 0x8000U) ovf++;   /* 처리 안 된 넘침 뒤의 캡처 */

    uint32_t of = TIM_SR_CC1OF << idx;                 /* CC1OF bit9, CC2OF bit10, CC3OF bit11, CC4OF bit12 */
    if (htim->Instance->SR & of) { s_st.overcapture++; htim->Instance->SR = ~of; }   /* rc_w0: 0을 써서 지움 */

    uint32_t next = (s_qh + 1U) & QMASK;
    if (next == s_qt) { s_st.qfull++; return; }
    s_q[s_qh].t = ((uint64_t)ovf << 16) | ccr;
    s_q[s_qh].ch = idx;
    s_qh = next;
}

/* ------------------------------------------------------------------------- */
static void stat_add(cap_stat_t *s, uint64_t v)
{
    if (s->n == 0U || v < s->min) s->min = v;
    if (s->n == 0U || v > s->max) s->max = v;
    s->sum += v;
    s->n++;
}

uint32_t cap_tick_ps(void) { return s_fine ? 15625U : 1000000U; }   /* 64 MHz -> 15.625 ns, 1 MHz -> 1 us */
const cap_stats_t *cap_get_stats(void) { return &s_st; }
uint8_t cap_running(void) { return s_run; }
void cap_set_print(uint8_t mode) { s_print = mode; }

void cap_print_ns(uint64_t ticks)
{
    uint64_t ns = ticks * cap_tick_ps() / 1000U;
    if (ns >= 1000000000ULL)  printf("%lu.%06lu s",  (unsigned long)(ns / 1000000000ULL), (unsigned long)(ns / 1000U % 1000000U));
    else if (ns >= 1000000U)  printf("%lu.%03lu ms", (unsigned long)(ns / 1000000U), (unsigned long)(ns / 1000U % 1000U));
    else                      printf("%lu.%03lu us", (unsigned long)(ns / 1000U), (unsigned long)(ns % 1000U));
}

void cap_init(TIM_HandleTypeDef *hcap, TIM_HandleTypeDef *htest)
{
    s_cap = hcap;
    s_test = htest;
}

void cap_stop(void)
{
    for (uint32_t i = 0; i < 4U; i++) HAL_TIM_IC_Stop_IT(s_cap, s_chan[i]);   /* CCER.CCxE = 0, DIER.CCxIE = 0 */
    HAL_TIM_Base_Stop_IT(s_cap);                                             /* CR1.CEN = 0, DIER.UIE = 0 */
    s_run = 0;
}

void cap_start(void)
{
    cap_stop();
    s_ovf = 0;
    s_qh = s_qt = 0;
    s_st = (cap_stats_t){0};
    s_have_rise[0] = s_have_rise[1] = 0;
    __HAL_TIM_SET_COUNTER(s_cap, 0);
    __HAL_TIM_CLEAR_FLAG(s_cap, TIM_FLAG_UPDATE | TIM_FLAG_CC1 | TIM_FLAG_CC2 | TIM_FLAG_CC3 | TIM_FLAG_CC4
                                | TIM_FLAG_CC1OF | TIM_FLAG_CC2OF | TIM_FLAG_CC3OF | TIM_FLAG_CC4OF);
    HAL_TIM_Base_Start_IT(s_cap);                                            /* DIER.UIE = 1, CR1.CEN = 1 */
    for (uint32_t i = 0; i < 4U; i++) HAL_TIM_IC_Start_IT(s_cap, s_chan[i]); /* CCER.CCxE = 1, DIER.CCxIE = 1 */
    s_run = 1;
    if (s_print == 2U) printf("t_us,input,edge\n");
}

void cap_set_res(uint8_t fine)
{
    uint8_t was = s_run;
    cap_stop();
    s_fine = fine ? 1U : 0U;
    __HAL_TIM_SET_PRESCALER(s_cap, s_fine ? 0U : 63U);   /* TIM3->PSC: 64 MHz 또는 1 MHz */
    s_cap->Instance->EGR = TIM_EGR_UG;                   /* PSC는 프리로드라 UG로 바로 적용 */
    __HAL_TIM_CLEAR_FLAG(s_cap, TIM_FLAG_UPDATE);
    if (was) cap_start();
}

void cap_set_filter(uint8_t f)
{
    uint8_t was = s_run;
    cap_stop();                                          /* CCxE = 0인 상태에서 CCMR 입력 설정을 바꾼다 */
    f &= 0x0FU;
    TIM_TypeDef *t = s_cap->Instance;
    t->CCMR1 = (t->CCMR1 & ~(TIM_CCMR1_IC1F | TIM_CCMR1_IC2F)) | ((uint32_t)f << TIM_CCMR1_IC1F_Pos) | ((uint32_t)f << TIM_CCMR1_IC2F_Pos);
    t->CCMR2 = (t->CCMR2 & ~(TIM_CCMR2_IC3F | TIM_CCMR2_IC4F)) | ((uint32_t)f << TIM_CCMR2_IC3F_Pos) | ((uint32_t)f << TIM_CCMR2_IC4F_Pos);
    if (was) cap_start();
}

void cap_test(uint8_t en, uint32_t hz10, uint32_t w_us, uint32_t dly_us)
{
    HAL_TIM_PWM_Stop(s_test, TIM_CHANNEL_1);
    HAL_TIM_PWM_Stop(s_test, TIM_CHANNEL_2);
    if (!en) return;
    uint32_t arr1 = 1000000U / hz10;                     /* 10 us 눈금 수 = 100 kHz / (hz10 / 10) */
    if (arr1 > 65536U) arr1 = 65536U;
    uint32_t c1 = w_us / 10U, c2 = dly_us / 10U;
    if (c1 >= arr1) c1 = arr1 - 1U;
    if (c2 >= arr1) c2 = arr1 - 1U;
    __HAL_TIM_SET_AUTORELOAD(s_test, arr1 - 1U);         /* TIM2->ARR */
    __HAL_TIM_SET_COMPARE(s_test, TIM_CHANNEL_1, c1);    /* TIM2->CCR1: A 펄스 폭 */
    __HAL_TIM_SET_COMPARE(s_test, TIM_CHANNEL_2, c2);    /* TIM2->CCR2: B 상승 시각 (PWM 모드 2) */
    __HAL_TIM_SET_COUNTER(s_test, 0);
    HAL_TIM_PWM_Start(s_test, TIM_CHANNEL_1);
    HAL_TIM_PWM_Start(s_test, TIM_CHANNEL_2);
}

/* 작업 함수: 큐를 비우며 통계를 만든다 */
void cap_poll(void)
{
    for (uint32_t k = 0; k < QSIZE && s_qt != s_qh; k++)
    {
        ev_t e = s_q[s_qt];
        s_qt = (s_qt + 1U) & QMASK;
        uint32_t in = e.ch >> 1;                         /* 0 = A, 1 = B */
        uint8_t rise = (e.ch & 1U) == 0U;
        s_st.edges[e.ch]++;

        if (s_print == 2U)
        {
            uint64_t ns = e.t * cap_tick_ps() / 1000U;
            printf("%lu.%03lu,%c,%c\n", (unsigned long)(ns / 1000U), (unsigned long)(ns % 1000U), in ? 'B' : 'A', rise ? 'R' : 'F');
        }
        if (rise)
        {
            if (s_have_rise[in]) { s_last_period[in] = e.t - s_last_rise[in]; stat_add(&s_st.period[in], s_last_period[in]); }
            s_last_rise[in] = e.t;
            s_have_rise[in] = 1;
            if (in == 1U && s_have_rise[0] && e.t >= s_last_rise[0])
            {
                uint64_t lat = e.t - s_last_rise[0];
                stat_add(&s_st.lat, lat);
                if (s_print == 1U) { printf("  B rise: latency A->B "); cap_print_ns(lat); printf("\n"); }
            }
        }
        else if (s_have_rise[in] && e.t > s_last_rise[in])
        {
            uint64_t w = e.t - s_last_rise[in];
            stat_add(&s_st.width[in], w);
            if (s_print == 1U)
            {
                printf("%c #%lu width ", in ? 'B' : 'A', (unsigned long)s_st.width[in].n);
                cap_print_ns(w);
                if (s_st.period[in].n) { printf("  period "); cap_print_ns(s_last_period[in]); }
                printf("\n");
            }
        }
    }
}
