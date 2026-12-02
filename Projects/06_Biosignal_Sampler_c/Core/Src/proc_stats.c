/**
 * proc_stats.c  —  [계층: 없음 (순수 C)]  알고리즘 1 "stats": 블록마다 채널별 평균과 RMS (작성 예시)
 *
 * 계산 (채널 c, 블록 n = 32샘플, 값은 Q15)
 *   mean_c = Σx / n
 *   rms_c  = sqrt( Σ(x - mean_c)² / n )    <- 교류 성분의 크기. 직류(평균)를 뺀 RMS이다.
 *   Σx²는 32 x (2^15)² = 2^35까지 커질 수 있어 int64로 더한다. 제곱근은 정수 비트 단위 방법(isqrt).
 *   결과 순서: mean0, rms0, mean1, rms1 (모두 Q15. mV로 바꾸려면 x 3300 / 65536 [ADC 0~3.3 V가 Q15 -1~+1에 대응])
 *
 * 새 알고리즘을 만들 때 이 파일을 복사해 process()만 바꾸면 된다.
 */
#include "proc.h"

static uint8_t s_nch;

static uint32_t isqrt64(uint64_t v)        /* floor(sqrt(v)), 비트마다 한 번 비교 (복원형 제곱근) */
{
    uint64_t r = 0, bit = (uint64_t)1 << 62;
    while (bit > v) bit >>= 2;
    while (bit)
    {
        if (v >= r + bit) { v -= r + bit; r = (r >> 1) + bit; }
        else              { r >>= 1; }
        bit >>= 2;
    }
    return (uint32_t)r;
}

static void st_init(uint32_t fs, uint8_t nch) { (void)fs; s_nch = nch > 3U ? 3U : nch; }
static void st_reset(void) { }

static void st_process(const int16_t *x, uint32_t n, uint32_t t0, proc_out_t *out)
{
    (void)t0;
    out->nval = 0;
    out->nev = 0;
    for (uint32_t c = 0; c < s_nch; c++)
    {
        int64_t s = 0, s2 = 0;
        for (uint32_t i = 0; i < n; i++) { int32_t v = x[i * s_nch + c]; s += v; s2 += (int64_t)v * v; }
        int32_t mean = (int32_t)(s / (int64_t)n);
        int64_t var = s2 / (int64_t)n - (int64_t)mean * mean;   /* E[x²] - (E[x])² */
        out->val[out->nval++] = mean;
        out->val[out->nval++] = (int32_t)isqrt64(var > 0 ? (uint64_t)var : 0U);
    }
}

const proc_ops_t proc_stats = { "stats", 1, "mean0,rms0,mean1,rms1", st_init, st_process, st_reset };
