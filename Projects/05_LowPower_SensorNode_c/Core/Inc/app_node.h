/**
 * app_node.h  —  [계층: HAL (I2C·RTC·PWR·IWDG·GPIO EXTI)]  저전력 센서 노드: 측정 -> Stop 모드 -> RTC 알람 기상
 *
 * 동작 모드
 *   AWAKE  : 부팅 뒤 또는 B1을 누른 뒤 awake_s 초 동안. 셸을 쓸 수 있고 period_s마다 측정한다.
 *   SLEEP  : awake_s가 지나면 "측정 -> 알람 설정 -> Stop -> 알람으로 기상"을 반복한다.
 *            B1(EXTI13)로 깨어나면 AWAKE로 돌아간다. Stop 중에는 USART가 멈추므로 셸 입력을 받지 못한다.
 *
 * 이 파일은 CubeMX가 만들지 않는 사용자 모듈이라 재생성해도 남는다.
 */
#ifndef APP_NODE_H
#define APP_NODE_H

#include <stdint.h>
#include "stm32f1xx_hal.h"

#define NODE_PERIOD_MAX_S  15U   /* IWDG 최단 타임아웃 17.5 s(LSI 60 kHz)보다 짧아야 한다 */

typedef struct
{
    uint32_t samples;      /* 측정 횟수 (이번 부팅) */
    uint32_t sensor_err;   /* I2C 오류 */
    uint32_t wake_rtc;     /* RTC 알람으로 깨어난 횟수 */
    uint32_t wake_btn;     /* B1로 깨어난 횟수 */
    uint32_t wake_other;   /* 그 밖의 원인으로 깨어난 횟수 */
    uint32_t slept_s;      /* Stop에서 보낸 시간 합 [s] (RTC 초 단위) */
    uint32_t run_ms;       /* SLEEP 반복 중 깨어 있던(Run) 시간 합 [ms] (SysTick 기준, Stop 중에는 멈춘다) */
} node_stats_t;

void node_init(I2C_HandleTypeDef *hi2c, RTC_HandleTypeDef *hrtc, IWDG_HandleTypeDef *hiwdg);
void node_config(uint32_t period_s, uint32_t awake_s, uint8_t dbg_stop);
void node_sample(void);          /* 센서 깨움 -> 가속도·온도 읽기 -> 센서 재움 -> 한 줄 출력 -> BKP 갱신 */
void node_poll(void);            /* 작업 함수: B1 처리, AWAKE 창이 끝나면 SLEEP 반복으로 들어간다 */
void node_sleep_now(void);       /* 셸 sleep 명령: AWAKE 창을 바로 끝낸다 */
uint32_t node_awake_left_ms(void);
uint8_t node_sensor_ok(void);
void node_print_bkp(void);
void node_clear_bkp(void);
const node_stats_t *node_get_stats(void);

#endif /* APP_NODE_H */
