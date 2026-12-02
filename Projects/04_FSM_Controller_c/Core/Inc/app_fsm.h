/**
 * app_fsm.h  —  [계층: HAL(HAL_GetTick) + CMSIS(PRIMASK)]  표(table) 기반 상태기계 엔진 + 이벤트 큐
 *
 * 개념
 *   - 상태(state): 이름, 진입 동작(entry), 퇴장 동작(exit)을 가진다.
 *   - 이벤트(event): 버튼·명령·시간 초과처럼 "무엇이 일어났다"는 번호. 큐에 쌓였다가 하나씩 처리된다.
 *   - 전이 표(transition table): {현재 상태, 이벤트, 조건(guard), 다음 상태, 전이 동작(action)} 행의 목록.
 *     표의 위쪽 행이 먼저 검사된다(= 우선순위). from = FSM_ANY는 모든 상태에 해당한다.
 *   - 한 이벤트는 끝까지 처리한 뒤 다음 이벤트를 꺼낸다(run-to-completion). 처리 중에 생긴 이벤트는 큐 뒤에 선다.
 *   - 상태 시간 제한: entry에서 fsm_set_timeout(ms)을 부르면 그 시간 뒤 FSM_EV_TIMEOUT이 자동으로 들어온다.
 *
 * 디지털논리로 보면: 현재 상태 레지스터 + (상태, 입력) -> 다음 상태 조합 논리 = 무어/밀리 기계.
 *   entry/exit 동작은 무어형 출력(상태에만 의존), 전이 동작(action)은 밀리형 출력(상태 + 입력)에 해당한다.
 *
 * 이 파일은 CubeMX가 만들지 않는 사용자 모듈이라 재생성해도 남는다.
 */
#ifndef APP_FSM_H
#define APP_FSM_H

#include <stdint.h>

#define FSM_ANY        0xFFU   /* 전이 표의 from: 모든 상태 */
#define FSM_SAME       0xFEU   /* 전이 표의 to: 상태 유지(내부 전이, exit/entry 없음) */
#define FSM_EV_TIMEOUT 0U      /* 엔진이 쓰는 이벤트 0번: 상태 시간 제한 만료 */
#define FSM_QSIZE      16U     /* 이벤트 큐 크기 (2의 거듭제곱) */

typedef struct
{
    const char *name;
    void (*entry)(void);
    void (*exit)(void);
} fsm_state_t;

typedef struct
{
    uint8_t from;              /* 현재 상태 또는 FSM_ANY */
    uint8_t ev;                /* 이벤트 번호 */
    uint8_t (*guard)(void);    /* NULL이면 항상 참 */
    uint8_t to;                /* 다음 상태 또는 FSM_SAME */
    void (*action)(void);      /* 전이 동작: exit 뒤, entry 앞에 실행. NULL 가능 */
} fsm_trans_t;

typedef struct
{
    uint32_t events;           /* 처리한 이벤트 */
    uint32_t transitions;      /* 일어난 전이 */
    uint32_t ignored;          /* 맞는 행이 없어 무시된 이벤트 */
    uint32_t qfull;            /* 큐가 가득 차 버린 이벤트 */
    uint32_t qpeak;            /* 큐 최대 사용량 */
} fsm_stats_t;

void fsm_init(const fsm_state_t *states, uint8_t nstates,
              const fsm_trans_t *trans, uint8_t ntrans,
              const char *const *ev_names, uint8_t nev, uint8_t initial);
void fsm_post(uint8_t ev);            /* 이벤트 넣기. ISR에서 불러도 된다(PRIMASK로 보호) */
void fsm_poll(void);                  /* 작업 함수: 시간 제한 확인 + 큐 비우기 */
void fsm_set_timeout(uint32_t ms);    /* 현재 상태의 시간 제한 (entry에서 부른다). 0 = 없음 */
uint32_t fsm_time_in_state(void);     /* 현재 상태에 들어온 뒤 지난 시간 [ms] */
uint32_t fsm_time_left(void);         /* 시간 제한까지 남은 시간 [ms], 제한 없으면 0 */
uint8_t fsm_state(void);
const char *fsm_state_name(uint8_t s);
const char *fsm_event_name(uint8_t e);
void fsm_set_trace(uint8_t on);       /* 1 = 전이마다 한 줄 출력 */
const fsm_stats_t *fsm_get_stats(void);

#endif /* APP_FSM_H */
