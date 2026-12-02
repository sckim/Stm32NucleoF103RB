/**
 * app_stim.h  —  [계층: HAL(TIM 초기화·시작) + 레지스터(TIMx->PSC/ARR/CCRx/CCMRx/CCER)]  2채널 PWM 자극 출력
 *
 * 채널 A: TIM2_CH2 -> PB3 (Arduino D3) -> AD2_extension 실드 J7 (Q3 레벨 시프트, 5 V)
 * 채널 B: TIM3_CH1 -> PB4 (Arduino D5) -> AD2_extension 실드 J8 (Q4 레벨 시프트, 5 V)
 * 두 채널은 서로 다른 타이머라 주파수를 따로 정할 수 있다.
 *
 * 채널마다 설정: 주파수(0.1 Hz 단위), 듀티(0.1 % 단위), 버스트(켜짐 ms / 꺼짐 ms, 0이면 연속), 사용 여부.
 * 공통: 극성(자극 = Low 또는 High), 세션 시간 제한(넘으면 자동 정지).
 *
 * 이 파일은 CubeMX가 만들지 않는 사용자 모듈이라 재생성해도 남는다.
 */
#ifndef APP_STIM_H
#define APP_STIM_H

#include <stdint.h>
#include "stm32f1xx_hal.h"

#define STIM_NCH        2U
#define STIM_TCLK_HZ    64000000UL   /* TIM2·TIM3 클럭: APB1 32 MHz, 분주가 1이 아니므로 x2 = 64 MHz */
#define STIM_HZ10_MIN   1U           /* 0.1 Hz */
#define STIM_HZ10_MAX   200000U      /* 20 kHz (실드 풀업 10 kΩ의 상승 시간 때문에 더 높이지 않는다) */

typedef struct
{
    uint32_t hz10;     /* 주파수 x 10 [0.1 Hz] */
    uint32_t duty10;   /* 듀티 x 10 [0.1 %], 0~1000 */
    uint32_t on_ms;    /* 버스트 켜짐 시간 [ms], 0이면 연속 */
    uint32_t off_ms;   /* 버스트 꺼짐 시간 [ms] */
    uint32_t en;       /* 1 = start 때 이 채널 출력 */
} stim_cfg_t;

typedef struct
{
    uint32_t psc, arr, ccr;    /* 실제로 쓴 레지스터 값 */
    uint32_t hz100;            /* 실제 주파수 x 100 */
    uint32_t duty1000;         /* 실제 듀티 x 10 [0.1 %] (반올림) */
} stim_hw_t;

extern stim_cfg_t g_stim_cfg[STIM_NCH];   /* [0] = A, [1] = B. 바꾼 뒤 stim_apply(ch) */

void stim_init(TIM_HandleTypeDef *ha, TIM_HandleTypeDef *hb);   /* 두 출력을 휴지 레벨로 켠다 */
stim_cfg_t *stim_cfg(uint32_t ch);
void stim_apply(uint32_t ch);           /* 설정을 레지스터에 반영 (다음 업데이트 이벤트부터) */
void stim_set_active_high(uint8_t ah);  /* 0 = 자극 Low(기본, 휴지 High), 1 = 자극 High(휴지 Low) */
void stim_start(uint32_t limit_s);
void stim_stop(void);                   /* 즉시 모든 출력을 휴지 레벨로 (OCxM = 강제 비활성) */
uint8_t stim_running(void);
uint32_t stim_left_s(void);
void stim_poll(void);                   /* 작업 함수 (1 ms): 버스트 켜고 끄기, 시간 제한 */
const stim_hw_t *stim_hw(uint32_t ch);

#endif /* APP_STIM_H */
