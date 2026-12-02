/**
 * app_stim.c  —  [계층: HAL(시작) + 레지스터(PSC, ARR, CCRx, CCMRx.OCxM, CCER.CCxP)]  2채널 PWM 자극 구현
 *
 * PWM이 만들어지는 곳 (RM0008 15장 범용 타이머, 디지털논리로 보면 카운터 + 비교기 + 출력 논리)
 *   CNT: 0 -> ARR까지 세고 0으로 (주기 = (PSC+1)(ARR+1) / 64 MHz)
 *   비교기: PWM 모드 1(OCxM = 110)이면 CNT < CCRx 동안 OCxREF = 1
 *   출력 논리: CCER.CCxP = 0이면 핀 = OCxREF, 1이면 핀 = NOT OCxREF
 *   강제 비활성(OCxM = 100): 비교와 무관하게 OCxREF = 0 -> 바로 휴지 레벨. 버스트 꺼짐과 비상 정지에 쓴다.
 *
 * 프리로드 (CR1.ARPE = 1, CCMRx.OCxPE = 1)
 *   PSC, ARR, CCRx에 쓴 새 값은 그림자 레지스터에 들어갔다가 다음 업데이트 이벤트(CNT가 ARR에서 0으로)에 한꺼번에 적용된다.
 *   그래서 실행 중에 바꿔도 반쯤 잘린 펄스나 두 번 겹친 펄스가 생기지 않는다. 대신 지금 주기가 끝날 때까지
 *   (0.1 Hz라면 최대 10 s) 기다린다. 멈춰 있을 때는 EGR.UG로 바로 적용한다.
 *   OCxM은 프리로드가 없어 쓰는 즉시 바뀐다 -> 정지는 즉시이다.
 *
 * 왜 기본 극성이 "자극 = Low"인가 (실드 회로 확인: AD2_extension v1.0 넷리스트, kicad-cli 10.0)
 *   Q3(2N7002): 게이트 = IOREF, 소스 = DIO3(R9 10 kΩ로 IOREF에 풀업), 드레인 = J7-3(R8 10 kΩ로 +5 V에 풀업).
 *   MCU 핀이 High이거나 떠 있으면(리셋 중, 프로그램 전, 핀이 입력일 때) Q3가 꺼져 J7은 5 V(High)가 된다.
 *   즉 J7의 "아무것도 안 할 때" 레벨은 High이다. 그래서 휴지 = High, 자극 = Low로 두면 MCU가 리셋되거나 멈춰도
 *   자극이 켜진 채로 남지 않는다. 바깥 드라이버도 "입력 Low일 때만 켜짐"으로 설계한다.
 *   실드 없이 쓰거나 드라이버가 High 동작이면 set pol 1로 바꾼다(그때는 리셋 때 상태를 따로 확인한다).
 *
 * ISR vs 콜백: 인터럽트를 쓰지 않는다. 파형은 타이머 하드웨어가 만들고, 버스트·시간 제한은 1 ms 작업(stim_poll)이 한다.
 */
#include "app_stim.h"

#define OCM_FORCE_INACTIVE 4U   /* OCxM = 100 */
#define OCM_PWM1           6U   /* OCxM = 110 */

typedef struct
{
    TIM_HandleTypeDef *h;
    uint32_t channel;           /* TIM_CHANNEL_x */
    volatile uint32_t *ccr;
    volatile uint32_t *ccmr;
    uint32_t ocm_shift;         /* CCMRx 안의 OCxM 위치 */
    uint32_t ccp_mask;          /* CCER.CCxP */
} hw_t;

static hw_t        s_hw[STIM_NCH];
stim_cfg_t         g_stim_cfg[STIM_NCH] = {          /* 셸 변수 표가 직접 가리킨다 (main.c) */
    { 100U, 500U, 0U, 0U, 1U },   /* A: 10 Hz, 50 %, 연속 */
    { 10U,  100U, 0U, 0U, 0U },   /* B: 1 Hz, 10 %, 꺼짐 */
};
static stim_hw_t   s_out[STIM_NCH];
static uint8_t     s_run, s_gate[STIM_NCH];
static uint32_t    s_t0, s_limit_ms, s_gate_t[STIM_NCH];

static void set_ocm(uint32_t ch, uint32_t mode)
{
    hw_t *w = &s_hw[ch];
    uint32_t v = *w->ccmr;
    v &= ~(7UL << w->ocm_shift);
    v |= (mode << w->ocm_shift);
    *w->ccmr = v;                                  /* TIMx->CCMRx.OCxM: 바로 적용된다 */
}

static void gate(uint32_t ch, uint8_t on)
{
    s_gate[ch] = on;
    set_ocm(ch, on ? OCM_PWM1 : OCM_FORCE_INACTIVE);
}

stim_cfg_t *stim_cfg(uint32_t ch) { return &g_stim_cfg[ch < STIM_NCH ? ch : 0]; }
const stim_hw_t *stim_hw(uint32_t ch) { return &s_out[ch < STIM_NCH ? ch : 0]; }
uint8_t stim_running(void) { return s_run; }

void stim_apply(uint32_t ch)
{
    stim_cfg_t *c = &g_stim_cfg[ch];
    hw_t *w = &s_hw[ch];
    if (c->hz10 < STIM_HZ10_MIN) c->hz10 = STIM_HZ10_MIN;
    if (c->hz10 > STIM_HZ10_MAX) c->hz10 = STIM_HZ10_MAX;
    if (c->duty10 > 1000U) c->duty10 = 1000U;

    /* 한 주기의 타이머 클럭 수 = 64 MHz / f. PSC를 가장 작게 골라 ARR(16비트)를 크게 = 듀티 분해능 최대 */
    uint64_t ticks = ((uint64_t)STIM_TCLK_HZ * 10U + c->hz10 / 2U) / c->hz10;
    uint32_t p1 = (uint32_t)((ticks + 65535U) / 65536U);            /* PSC + 1 */
    uint32_t a1 = (uint32_t)((ticks + p1 / 2U) / p1);               /* ARR + 1 */
    if (a1 > 65536U) a1 = 65536U;
    if (a1 < 2U) a1 = 2U;
    uint32_t ccr = (uint32_t)(((uint64_t)c->duty10 * a1 + 500U) / 1000U);

    __HAL_TIM_SET_PRESCALER(w->h, p1 - 1U);        /* TIMx->PSC (항상 프리로드) */
    __HAL_TIM_SET_AUTORELOAD(w->h, a1 - 1U);       /* TIMx->ARR (ARPE = 1이라 프리로드) */
    *w->ccr = ccr;                                 /* TIMx->CCRx (OCxPE = 1이라 프리로드) */
    if (!s_run) w->h->Instance->EGR = TIM_EGR_UG;  /* 멈춰 있으면 바로 적용 (UG: 그림자 레지스터 갱신, CNT = 0) */

    s_out[ch].psc = p1 - 1U;
    s_out[ch].arr = a1 - 1U;
    s_out[ch].ccr = ccr;
    s_out[ch].hz100 = (uint32_t)(((uint64_t)STIM_TCLK_HZ * 100U + (uint64_t)p1 * a1 / 2U) / ((uint64_t)p1 * a1));
    s_out[ch].duty1000 = (uint32_t)(((uint64_t)ccr * 1000U + a1 / 2U) / a1);
}

void stim_set_active_high(uint8_t ah)
{
    for (uint32_t ch = 0; ch < STIM_NCH; ch++)
    {
        if (ah) s_hw[ch].h->Instance->CCER &= ~s_hw[ch].ccp_mask;   /* CCxP = 0: 핀 = OCxREF (자극 High) */
        else            s_hw[ch].h->Instance->CCER |=  s_hw[ch].ccp_mask;    /* CCxP = 1: 핀 = NOT OCxREF (자극 Low) */
    }
}

void stim_init(TIM_HandleTypeDef *ha, TIM_HandleTypeDef *hb)
{
    s_hw[0] = (hw_t){ ha, TIM_CHANNEL_2, &ha->Instance->CCR2, &ha->Instance->CCMR1, TIM_CCMR1_OC2M_Pos, TIM_CCER_CC2P };
    s_hw[1] = (hw_t){ hb, TIM_CHANNEL_1, &hb->Instance->CCR1, &hb->Instance->CCMR1, TIM_CCMR1_OC1M_Pos, TIM_CCER_CC1P };
    for (uint32_t ch = 0; ch < STIM_NCH; ch++)
    {
        gate(ch, 0);                               /* 강제 비활성: 출력 = 휴지 레벨 */
        stim_apply(ch);
        HAL_TIM_PWM_Start(s_hw[ch].h, s_hw[ch].channel);   /* CCER.CCxE = 1, CR1.CEN = 1. 카운터는 계속 돈다 */
        gate(ch, 0);                               /* PWM_Start가 모드를 건드리지 않지만 확실히 휴지로 */
    }
}

void stim_start(uint32_t limit_s)
{
    s_run = 1;
    s_t0 = HAL_GetTick();
    s_limit_ms = limit_s * 1000U;
    for (uint32_t ch = 0; ch < STIM_NCH; ch++)
    {
        s_gate_t[ch] = s_t0;
        gate(ch, (uint8_t)(g_stim_cfg[ch].en != 0U));   /* 켜짐 구간부터 */
    }
}

void stim_stop(void)
{
    for (uint32_t ch = 0; ch < STIM_NCH; ch++) gate(ch, 0);   /* 즉시 (OCxM에는 프리로드가 없다) */
    s_run = 0;
}

uint32_t stim_left_s(void)
{
    if (!s_run) return 0;
    uint32_t el = HAL_GetTick() - s_t0;
    return el >= s_limit_ms ? 0U : (s_limit_ms - el + 999U) / 1000U;
}

void stim_poll(void)
{
    if (!s_run) return;
    uint32_t now = HAL_GetTick();
    if (now - s_t0 >= s_limit_ms) { stim_stop(); return; }   /* 세션 시간 제한 */
    for (uint32_t ch = 0; ch < STIM_NCH; ch++)
    {
        stim_cfg_t *c = &g_stim_cfg[ch];
        if (!c->en || c->on_ms == 0U || c->off_ms == 0U) continue;   /* 연속 출력 또는 꺼진 채널 */
        uint32_t len = s_gate[ch] ? c->on_ms : c->off_ms;
        if (now - s_gate_t[ch] >= len)
        {
            s_gate_t[ch] += len;                   /* 예정 시각 기준 (01 스케줄러와 같은 이유) */
            gate(ch, (uint8_t)!s_gate[ch]);
        }
    }
}
