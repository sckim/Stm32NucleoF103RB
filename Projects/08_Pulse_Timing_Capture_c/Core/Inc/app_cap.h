/**
 * app_cap.h  —  [계층: HAL(TIM 입력 캡처·콜백) + 레지스터(SR.CCxOF, CCMRx.ICxF, PSC)]  두 입력의 펄스 시각 측정
 *
 * 입력 A = PA6 (D12), 입력 B = PB0 (A3). 같은 타이머(TIM3)의 네 채널로 두 입력의 상승·하강 시각을 잡는다.
 * 시각은 64비트 (넘침 횟수 << 16 | CCR)라 몇 시간을 재도 되돌지 않는다.
 * 계산하는 것: 입력마다 주기(상승→상승), 폭(상승→하강), 그리고 A 상승 → B 상승 지연(예: 자극 → 반응).
 *
 * 시험 신호: TIM2가 PA0(A0)에 "트리거", PA1(A1)에 "지연된 반응"을 낸다. 점퍼 A0→D12, A1→A3로 바로 시험한다.
 *
 * 이 파일은 CubeMX가 만들지 않는 사용자 모듈이라 재생성해도 남는다.
 */
#ifndef APP_CAP_H
#define APP_CAP_H

#include <stdint.h>
#include "stm32f1xx_hal.h"

typedef struct
{
    uint32_t n;
    uint64_t min, max, sum;   /* 타이머 눈금 단위 */
} cap_stat_t;

typedef struct
{
    cap_stat_t period[2], width[2], lat;   /* [0] = A, [1] = B, lat = A 상승 -> B 상승 */
    uint32_t edges[4];                     /* 채널별 캡처 수: A상승, A하강, B상승, B하강 */
    uint32_t overcapture;                  /* SR.CCxOF: 읽기 전에 다음 캡처가 덮어쓴 횟수 */
    uint32_t qfull;                        /* 이벤트 큐가 가득 차 버린 수 */
} cap_stats_t;

void cap_init(TIM_HandleTypeDef *hcap, TIM_HandleTypeDef *htest);
void cap_start(void);                 /* 64비트 시각 0부터, 통계 지우고 캡처 시작 */
void cap_stop(void);
uint8_t cap_running(void);
void cap_set_res(uint8_t fine);       /* 0 = 1 us 눈금 (PSC 63), 1 = 15.625 ns 눈금 (PSC 0) */
uint32_t cap_tick_ps(void);           /* 눈금 하나 [ps] */
void cap_set_filter(uint8_t f);       /* ICxF 0~15 (RM0008 15.4.7): 짧은 잡음 펄스를 거른다 */
void cap_set_print(uint8_t mode);     /* 0 없음, 1 펄스마다 한 줄, 2 에지마다 CSV */
void cap_test(uint8_t en, uint32_t hz10, uint32_t w_us, uint32_t dly_us);   /* TIM2 시험 신호 */
void cap_poll(void);                  /* 작업 함수: 이벤트 큐 -> 통계·출력 */
const cap_stats_t *cap_get_stats(void);
void cap_print_ns(uint64_t ticks);    /* 눈금 -> "12.345 ms" 같은 문자열로 printf */

#endif /* APP_CAP_H */
