/**
 * proc_raw.c  —  [계층: 없음 (순수 C)]  알고리즘 0 "raw": 아무 계산도 하지 않는다
 *
 * 원시 데이터만 PC로 보내고 분석은 PC에서 할 때 쓴다. 새 알고리즘을 만들 때 복사해 시작하는 가장 작은 예이기도 하다.
 * 결과 값과 사건이 없으므로 RESULT 프레임은 값 0개로 나간다. RAW 프레임은 알고리즘과 무관하게 main이 보낸다.
 */
#include "proc.h"

static void raw_init(uint32_t fs, uint8_t nch) { (void)fs; (void)nch; }
static void raw_reset(void) { }

static void raw_process(const int16_t *x, uint32_t n, uint32_t t0, proc_out_t *out)
{
    (void)x; (void)n; (void)t0;
    out->nval = 0;
    out->nev = 0;
}

const proc_ops_t proc_raw = { "raw", 0, "", raw_init, raw_process, raw_reset };
