/**
 * app_fsm.c  —  [계층: HAL(HAL_GetTick) + CMSIS(PRIMASK)]  표 기반 상태기계 엔진 구현
 *
 * 처리 순서 (fsm_poll, main 루프 작업)
 *   1) 시간 제한이 지났으면 FSM_EV_TIMEOUT을 큐에 넣는다(한 번만).
 *   2) 큐에서 이벤트를 하나 꺼내 전이 표를 위에서부터 훑는다.
 *      from이 현재 상태(또는 FSM_ANY)이고 ev가 같고 guard()가 참인 첫 행을 고른다.
 *   3) to가 FSM_SAME이면 action만 실행한다(내부 전이).
 *      아니면 exit(현재) -> action -> 상태 바꿈 -> 시간 제한 지움 -> entry(다음) 순서로 실행한다.
 *   4) 맞는 행이 없으면 무시하고 ignored를 센다.
 *   5) 큐가 빌 때까지(한 번에 최대 FSM_QSIZE개) 2~4를 반복한다.
 *
 * 이벤트 큐 (생산자 여럿, 소비자 하나)
 *   버튼 작업·셸 명령·엔진 자신(시간 제한)·ISR이 모두 fsm_post()로 넣을 수 있다. 생산자가 여럿이라
 *   머리(head)를 함께 쓰므로 02의 링과 달리 PRIMASK로 "읽기-쓰기-옮기기"를 묶는다. 막는 시간은 1 us 이하이다.
 *
 * ISR vs 콜백: 이 모듈에는 ISR도 HAL 콜백도 없다. fsm_post()만 ISR에서 불러도 안전하게 만들었다.
 */
#include "app_fsm.h"
#include "stm32f1xx_hal.h"
#include <stdio.h>

#define QMASK (FSM_QSIZE - 1U)

static const fsm_state_t *s_st;  static uint8_t s_nst;
static const fsm_trans_t *s_tr;  static uint8_t s_ntr;
static const char *const *s_evn; static uint8_t s_nev;

static uint8_t  s_cur;
static uint32_t s_t_entry;        /* 현재 상태에 들어온 시각 */
static uint32_t s_timeout;        /* 0 = 시간 제한 없음 */
static uint8_t  s_trace = 1;

static uint8_t           s_q[FSM_QSIZE];
static volatile uint32_t s_qh, s_qt;
static fsm_stats_t       s_stats;

void fsm_post(uint8_t ev)
{
    uint32_t pm = __get_PRIMASK();
    __disable_irq();                               /* 생산자가 여럿이므로 머리 갱신을 묶는다 */
    uint32_t next = (s_qh + 1U) & QMASK;
    if (next == s_qt) s_stats.qfull++;
    else
    {
        s_q[s_qh] = ev;
        s_qh = next;
        uint32_t used = (s_qh - s_qt) & QMASK;
        if (used > s_stats.qpeak) s_stats.qpeak = used;
    }
    __set_PRIMASK(pm);
}

void fsm_set_timeout(uint32_t ms) { s_timeout = ms; s_t_entry = HAL_GetTick(); }
uint32_t fsm_time_in_state(void)  { return HAL_GetTick() - s_t_entry; }
uint32_t fsm_time_left(void)
{
    if (!s_timeout) return 0;
    uint32_t el = HAL_GetTick() - s_t_entry;
    return (el >= s_timeout) ? 0 : s_timeout - el;
}
uint8_t fsm_state(void)            { return s_cur; }
const char *fsm_state_name(uint8_t s) { return (s < s_nst) ? s_st[s].name : "?"; }
const char *fsm_event_name(uint8_t e) { return (e < s_nev) ? s_evn[e] : "?"; }
void fsm_set_trace(uint8_t on)     { s_trace = on; }
const fsm_stats_t *fsm_get_stats(void) { return &s_stats; }

static void enter(uint8_t s)
{
    s_cur = s;
    s_timeout = 0;                                 /* 새 상태의 entry가 필요하면 다시 건다 */
    s_t_entry = HAL_GetTick();
    if (s_st[s].entry) s_st[s].entry();
}

void fsm_init(const fsm_state_t *states, uint8_t nstates,
              const fsm_trans_t *trans, uint8_t ntrans,
              const char *const *ev_names, uint8_t nev, uint8_t initial)
{
    s_st = states; s_nst = nstates;
    s_tr = trans;  s_ntr = ntrans;
    s_evn = ev_names; s_nev = nev;
    s_qh = s_qt = 0;
    enter(initial);
}

static void dispatch(uint8_t ev)
{
    s_stats.events++;
    for (uint8_t i = 0; i < s_ntr; i++)
    {
        const fsm_trans_t *t = &s_tr[i];
        if ((t->from != s_cur && t->from != FSM_ANY) || t->ev != ev) continue;
        if (t->guard && !t->guard()) continue;      /* 조건이 거짓이면 다음 행을 본다 */

        if (t->to == FSM_SAME)                      /* 내부 전이: 상태·시간 제한 그대로 */
        {
            if (s_trace) printf("[%6lu] %s : %s (internal)\n", (unsigned long)HAL_GetTick(), s_st[s_cur].name, fsm_event_name(ev));
            if (t->action) t->action();
            return;
        }
        uint8_t from = s_cur;
        if (s_st[from].exit) s_st[from].exit();
        if (t->action) t->action();
        if (s_trace) printf("[%6lu] %s --%s--> %s\n", (unsigned long)HAL_GetTick(), s_st[from].name, fsm_event_name(ev), s_st[t->to].name);
        s_stats.transitions++;
        enter(t->to);
        return;
    }
    s_stats.ignored++;
    if (s_trace) printf("[%6lu] %s : %s ignored\n", (unsigned long)HAL_GetTick(), s_st[s_cur].name, fsm_event_name(ev));
}

void fsm_poll(void)
{
    if (s_timeout && (HAL_GetTick() - s_t_entry) >= s_timeout)
    {
        s_timeout = 0;                              /* 한 번만 보낸다 */
        fsm_post(FSM_EV_TIMEOUT);
    }
    for (uint32_t k = 0; k < FSM_QSIZE && s_qt != s_qh; k++)
    {
        uint8_t ev = s_q[s_qt];
        s_qt = (s_qt + 1U) & QMASK;                 /* 꼬리는 이 함수만 쓴다 */
        dispatch(ev);
    }
}
