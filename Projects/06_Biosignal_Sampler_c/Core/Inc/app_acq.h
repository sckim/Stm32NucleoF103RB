/**
 * app_acq.h  —  [계층: HAL (ADC·DMA·TIM)]  고정 fs 2채널 획득: TIM3 TRGO -> ADC1 스캔 -> DMA 원형 버퍼(ping-pong)
 *
 * 03 템플릿의 app_adclog와 같은 신호 경로이다. 다른 점은 출력 대신 "블록"을 넘겨준다는 것이다.
 *   acq_get()이 준비된 절반(32스캔 x 2채널)을 Q15 정수(int16, -32768 ~ +32752)로 바꿔 복사해 준다.
 *   Q15 변환: q = (adc - 2048) << 4. 12비트 ADC 값을 부호 있는 16비트 고정소수점(1.0 = 32768)으로 옮긴다.
 *
 * 이 파일은 CubeMX가 만들지 않는 사용자 모듈이라 재생성해도 남는다.
 */
#ifndef APP_ACQ_H
#define APP_ACQ_H

#include <stdint.h>
#include "stm32f1xx_hal.h"

#define ACQ_NCH      2U                          /* CH0 = PA0(A0), CH1 = PA1(A1) */
#define ACQ_BLK     32U                          /* 블록 = 채널당 32샘플 (250 Hz에서 128 ms) */
#define ACQ_BUFLEN  (ACQ_NCH * ACQ_BLK * 2U)     /* DMA 버퍼 128 반워드 */
#define ACQ_TICK_HZ 100000U                      /* TIM3 카운터 클럭 = 64 MHz / (PSC 639 + 1) */

typedef struct
{
    uint32_t blocks;     /* 넘겨준 블록 수 */
    uint32_t overrun;    /* 복사하기 전에 DMA가 그 절반을 다시 덮어쓰기 시작한 횟수 */
} acq_stats_t;

void acq_init(ADC_HandleTypeDef *hadc, TIM_HandleTypeDef *htim);   /* ADC 보정 */
void acq_set_fs(uint32_t fs_hz);     /* TIM3->ARR = 100000/fs - 1. 실행 중이면 멈춘 뒤 바꾼다(다시 시작은 호출한 쪽이) */
uint32_t acq_fs(void);
void acq_start(void);                /* DMA를 처음부터 다시 걸고 TIM3 시작. 샘플 번호 0부터 */
void acq_stop(void);
uint8_t acq_running(void);
/* 준비된 블록이 있으면 dst[ACQ_NCH * ACQ_BLK]에 Q15로 복사하고 첫 샘플 번호를 *t0에 넣은 뒤 1을 돌려준다 */
uint8_t acq_get(int16_t *dst, uint32_t *t0);
const acq_stats_t *acq_get_stats(void);

#endif /* APP_ACQ_H */
