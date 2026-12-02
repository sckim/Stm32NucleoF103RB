/**
 * app_sched.h  —  [계층: HAL + CMSIS(DWT)]  협조형(cooperative) 비차단 주기 스케줄러
 *
 * 개념
 *   - 각 작업(task)은 "주기(ms)"와 "함수"를 가진다. main 루프가 sched_run()을 계속 부르면,
 *     시각이 된 작업만 한 번씩 실행된다. 작업 함수는 절대 오래 붙잡고 있지 않는다(HAL_Delay 금지).
 *   - 시간 기준은 HAL_GetTick()(SysTick 1 ms 인터럽트가 올리는 uwTick)이다.
 *   - 선점(preemption)이 없으므로 한 작업이 늦어지면 뒤 작업도 늦어진다. 그래서 작업별
 *     최대 실행 시간(DWT->CYCCNT로 측정)을 기록해 두고 sched_print_header()/sched_print_task()로 확인한다.
 *
 * 이 파일은 CubeMX가 만들지 않는 사용자 모듈이므로 재생성해도 덮어써지지 않는다.
 */
#ifndef APP_SCHED_H
#define APP_SCHED_H

#include <stdint.h>

typedef void (*sched_fn_t)(void);

typedef struct
{
    const char *name;      /* 보고용 이름 */
    uint32_t    period_ms; /* 실행 주기 [ms] */
    sched_fn_t  fn;        /* 작업 함수 (짧게, 비차단) */
    /* 아래는 스케줄러가 관리한다 (초기값 0) */
    uint32_t    next_ms;   /* 다음 실행 시각 (HAL_GetTick 기준) */
    uint32_t    runs;      /* 실행 횟수 */
    uint32_t    late;      /* 한 주기 이상 늦어 시각을 다시 맞춘 횟수 */
    uint32_t    max_us;    /* 최대 실행 시간 [us] */
} sched_task_t;

void sched_init(sched_task_t *table, uint32_t count); /* DWT 사이클 카운터도 켠다 */
void sched_run(void);                                 /* main 루프에서 계속 호출 */
uint32_t sched_count(void);                           /* 등록된 작업 수 */
int32_t  sched_find(const char *name);                /* 이름으로 작업 번호 찾기, 없으면 -1 */
/* 실행 중 주기 변경 (02 템플릿에서 추가). 다음 실행 시각을 지금 + 새 주기로 다시 잡는다.
 * 다시 잡지 않으면 주기를 줄였을 때 옛 시각을 기다리거나, 늘렸다 줄였을 때 몰아서 실행될 수 있다. */
void     sched_set_period(uint32_t i, uint32_t period_ms);

/* 통계 출력은 한 번에 한 줄씩 한다.
 * printf는 폴링 송신이라 한 줄(약 48글자)에 약 4.2 ms 걸린다. 표 전체를 한 번에 찍으면
 * 작업 수 × 4.2 ms 동안 다른 작업이 모두 멈추므로, 호출하는 쪽(task_report)이 여러 번에 나눠 부른다. */
void sched_print_header(void);                        /* 표 머리글 한 줄 */
void sched_print_task(uint32_t i);                    /* i번째 작업 한 줄 */
uint32_t sched_cycles_to_us(uint32_t cycles);

#endif /* APP_SCHED_H */
