/**
 * app_sched.c  —  [계층: HAL + CMSIS(DWT)]  협조형 비차단 주기 스케줄러 구현
 *
 * 사용 레지스터 (PM0056 / RM0008)
 *   CoreDebug->DEMCR.TRCENA (bit24) = 1 : DWT·ITM 블록 전원/클럭 허용
 *   DWT->CYCCNT                         : CPU 클럭(HCLK = 64 MHz)마다 1 증가하는 32비트 카운터
 *   DWT->CTRL.CYCCNTENA (bit0) = 1      : CYCCNT 동작 시작
 *   32비트이므로 64 MHz에서 약 67 s마다 한 바퀴 돈다. 작업 하나의 실행 시간(수 ms 이하)을
 *   재는 데는 뺄셈 한 번으로 충분하다(부호 없는 뺄셈은 한 번의 넘침을 자동으로 처리한다).
 *
 * 시각 비교: (int32_t)(now - next) >= 0
 *   HAL_GetTick()은 약 49.7일마다 0으로 돌아간다. 두 값을 직접 비교(now >= next)하면 넘침 순간에
 *   틀리지만, 차이를 부호 있는 정수로 보면 넘침과 상관없이 "지났는가"를 판정할 수 있다.
 *
 * ISR과의 관계: 이 모듈은 ISR이 아니다. main 루프(스레드 모드)에서만 호출한다.
 *   시간 기준 uwTick은 SysTick_Handler(stm32f1xx_it.c, 진짜 ISR) -> HAL_IncTick()이 1 ms마다 올린다.
 */
#include "app_sched.h"
#include "stm32f1xx_hal.h"
#include <stdio.h>
#include <string.h>

static sched_task_t *s_tbl;
static uint32_t      s_n;

uint32_t sched_cycles_to_us(uint32_t cycles)
{
    return cycles / (SystemCoreClock / 1000000U); /* 64 MHz -> 64 사이클 = 1 us */
}

void sched_init(sched_task_t *table, uint32_t count)
{
    s_tbl = table;
    s_n   = count;

    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk; /* DEMCR.TRCENA = 1 */
    DWT->CYCCNT = 0;
    DWT->CTRL  |= DWT_CTRL_CYCCNTENA_Msk;           /* DWT_CTRL.CYCCNTENA = 1 */

    uint32_t now = HAL_GetTick();
    for (uint32_t i = 0; i < s_n; i++)
    {
        s_tbl[i].next_ms = now + s_tbl[i].period_ms; /* 첫 실행은 한 주기 뒤 */
        s_tbl[i].runs = s_tbl[i].late = s_tbl[i].max_us = 0;
    }
}

void sched_run(void)
{
    for (uint32_t i = 0; i < s_n; i++)
    {
        sched_task_t *t = &s_tbl[i];
        uint32_t now = HAL_GetTick();
        if ((int32_t)(now - t->next_ms) < 0) continue; /* 아직 시각이 안 됨 */

        uint32_t c0 = DWT->CYCCNT;
        t->fn();
        uint32_t us = sched_cycles_to_us(DWT->CYCCNT - c0);
        if (us > t->max_us) t->max_us = us;
        t->runs++;

        /* 다음 시각 = 이전 예정 시각 + 주기 (실행 시각 기준이 아니므로 오차가 누적되지 않는다).
         * 단, 한 주기 이상 밀렸다면 밀린 횟수만큼 몰아서 실행하지 않고 현재 시각 기준으로 다시 맞춘다. */
        t->next_ms += t->period_ms;
        if ((int32_t)(HAL_GetTick() - t->next_ms) >= 0)
        {
            t->next_ms = HAL_GetTick() + t->period_ms;
            t->late++;
        }
    }
}

uint32_t sched_count(void) { return s_n; }

int32_t sched_find(const char *name)
{
    for (uint32_t i = 0; i < s_n; i++)
        if (strcmp(s_tbl[i].name, name) == 0) return (int32_t)i;
    return -1;
}

void sched_set_period(uint32_t i, uint32_t period_ms)
{
    if (i >= s_n || period_ms == 0) return;
    s_tbl[i].period_ms = period_ms;
    s_tbl[i].next_ms   = HAL_GetTick() + period_ms;   /* 지금부터 새 주기로 */
}

void sched_print_header(void)
{
    printf("  %-10s %8s %8s %6s %8s\n", "task", "period", "runs", "late", "max[us]");
}

void sched_print_task(uint32_t i)
{
    if (i >= s_n) return;
    const sched_task_t *t = &s_tbl[i];
    printf("  %-10s %6lums %8lu %6lu %8lu\n", t->name, (unsigned long)t->period_ms,
           (unsigned long)t->runs, (unsigned long)t->late, (unsigned long)t->max_us);
}
