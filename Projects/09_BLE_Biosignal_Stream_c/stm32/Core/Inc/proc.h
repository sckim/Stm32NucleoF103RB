/**
 * proc.h  —  [계층: 없음 (순수 C, HAL 비의존)]  교체형 분석 알고리즘 인터페이스
 *
 * 생각
 *   획득(app_acq)과 출력(app_frame)은 그대로 두고, "블록을 받아 결과를 내는 함수 묶음"만 바꿔 끼운다.
 *   알고리즘 하나 = proc_ops_t 하나 = 함수 포인터 표이다. C로 쓴 인터페이스(가상 함수 표)라고 보면 된다.
 *   proc_table.c의 proc_table[]에 한 줄 더하면 셸의 "set algo <번호>"와 "algo" 목록에 바로 나타난다.
 *
 * 규칙
 *   - HAL, printf, 전역 하드웨어를 쓰지 않는다. 그래서 PC에서 같은 소스로 단위 시험을 할 수 있다.
 *   - process()는 블록 하나(채널 인터리브, Q15)를 받아 결과 값(최대 PROC_MAX_VAL개)과
 *     사건(최대 PROC_MAX_EV개, 예: R 피크)을 out에 채운다. 블록 주기(250 Hz에서 128 ms) 안에 끝나야 한다.
 *   - 상태는 각 알고리즘 파일 안의 static 변수에 둔다. init()이 fs와 채널 수로 초기화하고 reset()이 지운다.
 */
#ifndef PROC_H
#define PROC_H

#include <stdint.h>

#define PROC_MAX_VAL 6U
#define PROC_MAX_EV  4U

#define PROC_EV_RPEAK 1U     /* val = 직전 R과의 간격 RR [ms], 첫 R이면 0 */

typedef struct
{
    uint32_t t;              /* 사건이 일어난 샘플 번호 (acq_start 기준) */
    uint8_t  code;           /* PROC_EV_* */
    int32_t  val;
} proc_ev_t;

typedef struct
{
    uint8_t   nval;
    int32_t   val[PROC_MAX_VAL];
    uint8_t   nev;
    proc_ev_t ev[PROC_MAX_EV];
} proc_out_t;

typedef struct
{
    const char *name;        /* 셸·뷰어에 보이는 이름 */
    uint8_t     id;          /* 프레임에 실리는 번호 */
    const char *val_names;   /* 결과 값 이름, 쉼표로 구분 (뷰어 범례용) */
    void (*init)(uint32_t fs, uint8_t nch);
    void (*process)(const int16_t *x, uint32_t n, uint32_t t0, proc_out_t *out);  /* x[n * nch] 인터리브 */
    void (*reset)(void);
} proc_ops_t;

extern const proc_ops_t *const proc_table[];
extern const uint32_t proc_count;

#endif /* PROC_H */
