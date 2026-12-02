/**
 * app_adclog.h  —  [계층: HAL (ADC·DMA·TIM)]  타이머 트리거 ADC + DMA 원형 버퍼 + CSV 텍스트 출력
 *
 * 신호 경로 (CPU 개입 없이 샘플 간격이 타이머로 정해진다)
 *   TIM3 업데이트(fs) --TRGO--> ADC1 외부 트리거 --> CH0(PA0), CH1(PA1) 스캔 변환
 *   --> DMA1 채널1이 adc_buf[]에 원형으로 저장 --> 반(HT)/끝(TC)마다 HAL 콜백이 "준비된 절반" 표시
 *   --> adclog_poll()(main 루프 작업)이 그 절반을 복사해 CSV 줄로 printf (02의 송신 링으로 나간다)
 *
 * 이 파일은 CubeMX가 만들지 않는 사용자 모듈이라 재생성해도 남는다.
 */
#ifndef APP_ADCLOG_H
#define APP_ADCLOG_H

#include <stdint.h>
#include "stm32f1xx_hal.h"

#define ADCLOG_NCH      2U                              /* CH0(PA0=A0), CH1(PA1=A1) */
#define ADCLOG_NSCAN   32U                              /* 절반 버퍼당 스캔 수 */
#define ADCLOG_BUFLEN  (ADCLOG_NCH * ADCLOG_NSCAN * 2U) /* 2 x 32 x 2 = 128 반워드 */
#define ADCLOG_TICK_HZ 100000U                          /* TIM3 카운터 클럭 = 64 MHz / (PSC 639 + 1) */
#define ADCLOG_FS_MIN  2U                               /* ARR = 100000/2 - 1 = 49999 (16비트 이내) */
#define ADCLOG_FS_MAX  500U                             /* 시각 열 없이 한 줄 약 11 B x 500 = 5.5 kB/s. 시각 열을 켜면 250 Hz 이하 권장 */

typedef struct
{
    uint32_t halves;     /* 처리한 절반 버퍼 수 */
    uint32_t samples;    /* 출력한 스캔(줄) 수 */
    uint32_t overrun;    /* 복사하기 전에 DMA가 그 절반을 다시 덮어쓰기 시작한 횟수 (데이터 손상) */
    uint32_t max_copy_us;/* 절반을 복사·출력하는 데 걸린 최대 시간 */
} adclog_stats_t;

void adclog_init(ADC_HandleTypeDef *hadc, TIM_HandleTypeDef *htim);  /* ADC 보정 */
void adclog_start(void);              /* DMA 다시 시작 + TIM3 시작 + CSV 머리글 */
void adclog_stop(void);
uint8_t adclog_running(void);
void adclog_set_fs(uint32_t fs_hz);   /* TIM3->ARR 변경. 실행 중이면 다시 시작 */
uint32_t adclog_fs_centi(void);       /* 실제 fs x 100 (ARR 반올림 때문에 요청값과 다를 수 있다) */
void adclog_set_format(uint8_t unit_mv, uint8_t time_col);
void adclog_poll(void);               /* 작업 함수 */
const adclog_stats_t *adclog_get_stats(void);

#endif /* APP_ADCLOG_H */
