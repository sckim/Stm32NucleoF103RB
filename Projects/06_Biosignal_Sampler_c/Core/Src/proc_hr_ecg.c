/**
 * proc_hr_ecg.c  —  [계층: 없음 (순수 C, 정수 연산)]  알고리즘 2 "hr_ecg": Pan-Tompkins 간소화 R 피크 검출과 심박수
 *
 * 근거: J. Pan, W. J. Tompkins, "A Real-Time QRS Detection Algorithm," IEEE Trans. Biomed. Eng.,
 *       vol. BME-32, no. 3, pp. 230-236, 1985. 원 논문은 fs = 200 Hz 기준이다.
 *
 * 원 논문의 단계와 이 구현 (fs = 250 Hz 기본, 125·500 Hz는 같은 비율로 늘이거나 줄인다)
 *   1) 저역통과  논문 식 (3): y(n) = 2y(n-1) - y(n-2) + x(n) - 2x(n-6) + x(n-12)   (200 Hz, 이득 36, 차단 약 11 Hz, 지연 6)
 *               여기서는  y(n) = 2y(n-1) - y(n-2) + x(n) - 2x(n-m) + x(n-2m), m = fs / 31.25 (250 Hz에서 8)
 *               첫 영점 fs/m = 31.25 Hz (원 설계 33.3 Hz), 이득 m² = 64를 >> 6으로 되돌린다, 지연 m-1 = 7.
 *   2) 고역통과  논문 식 (6): y(n) = 32x(n-16) - [y(n-1) + x(n) - x(n-32)]          (200 Hz, 이득 32, 차단 약 5 Hz, 지연 16)
 *               "전대역 - 1차 저역(이동합)" 구조를 그대로 쓰되 이득을 1로 맞춘다:
 *               p(n) = p(n-1) + x(n) - x(n-L),  y(n) = x(n - L/2) - p(n)/L,  L = fs / 6.25 (250 Hz에서 40, 지연 20)
 *   3) 미분      논문 식 (9)의 5점 미분(미래 2샘플 사용)을 2샘플 늦춰 인과적으로: y(n) = [2x(n) + x(n-1) - x(n-3) - 2x(n-4)] / 8  (지연 2)
 *   4) 제곱      y(n) = x(n)²
 *   5) 이동창 적분 논문 식 (11), 창 150 ms (200 Hz에서 30샘플) -> N = 0.15 fs (250 Hz에서 38)
 *   대역통과(1·2) 전체의 -3 dB 대역을 계산하면 원 설계 200 Hz 4.9~11.8 Hz, 이 설계 250 Hz 4.8~11.5 Hz이다.
 *
 * 판정 (논문 식 (12)~(15)의 적분 파형 쪽만 쓴다)
 *   적분 파형의 극대값 PEAKI마다
 *     PEAKI > THRESHOLD_I1 이면 신호: SPKI = 0.125 PEAKI + 0.875 SPKI, R 검출
 *     아니면 잡음:                    NPKI = 0.125 PEAKI + 0.875 NPKI
 *     THRESHOLD_I1 = NPKI + 0.25 (SPKI - NPKI)
 *   불응기 200 ms(논문): 검출 뒤 200 ms 안의 극대값은 신호도 잡음도 아닌 것으로 무시한다.
 *   학습 2 s(논문 "learning phase"): 처음 2 s의 최대값/2를 SPKI, 평균/2를 NPKI의 초기값으로 둔다(초기값 식은 이 구현의 선택).
 *   RR 평균은 논문의 RR AVERAGE1(최근 8개 평균)만 쓴다.
 *
 * 간소화(원 논문에 있으나 여기서 뺀 것): 대역통과 신호 쪽 문턱(SPKF·NPKF), 두 번째 문턱(THRESHOLD_I2)과
 *   searchback(RR 평균의 166 % 동안 검출이 없을 때), 360 ms 안의 T파 판별(기울기 비교), RR AVERAGE2(92~116 % 범위).
 *   잡음이 크거나 리듬이 불규칙한 실제 ECG에서는 이것들이 필요하다. 예제설명 8장 참고.
 *
 * 수치 범위 (int32로 충분한가): 입력 |x| <= 2048, 저역 내부 |y| <= 2048 x 64 = 131072, 미분 |d| <= 약 3072,
 *   제곱 <= 9.4e6, 적분 합 <= 38 x 9.4e6 = 3.6e8 < 2^31. 합성 ECG 시험에서 최대 적분 합 약 3.6e5.
 *
 * 결과 값: bpm_x10(심박수 x 10, 박동 2개 전에는 0), rr_ms(RR 평균), beats(누적 검출 수), spki(신호 피크 추정)
 * 사건  : PROC_EV_RPEAK, t = 적분 극대 위치 - 보정 지연, val = 직전 RR [ms]
 *         보정 지연은 합성 ECG에서 실제 R 위치와 맞춰 정한 값(250 Hz에서 38샘플 = 152 ms)이라 근사이다.
 */
#include "proc.h"

#define MAXM   16U     /* fs 500 Hz까지 */
#define MAXL   80U
#define MAXN   80U

static uint32_t s_fs, m, L, N, refr, learn, delay, lpshift;
static int32_t  xb[2 * MAXM], lpy1, lpy2;
static int32_t  lpb[MAXL], hsum;
static int32_t  hb[4];
static int32_t  sqb[MAXN], msum;
static int32_t  m1, m2;                 /* 적분 출력의 직전 두 값 (극대 판정) */
static uint32_t n;                      /* 시작 후 샘플 수 */
static int32_t  spki, npki, th, lmax;
static int64_t  lsum;
static uint32_t last_r, nbeats;
static uint8_t  have_r;
static uint32_t rr[8], nrr;

static void hr_reset(void)
{
    for (uint32_t i = 0; i < 2 * MAXM; i++) xb[i] = 0;
    for (uint32_t i = 0; i < MAXL; i++) lpb[i] = 0;
    for (uint32_t i = 0; i < MAXN; i++) sqb[i] = 0;
    for (uint32_t i = 0; i < 4; i++) hb[i] = 0;
    lpy1 = lpy2 = hsum = msum = m1 = m2 = 0;
    n = 0; spki = npki = th = lmax = 0; lsum = 0;
    last_r = 0; have_r = 0; nbeats = 0; nrr = 0;
}

static void hr_init(uint32_t fs, uint8_t nch)
{
    (void)nch;                                    /* 채널 0만 쓴다 */
    s_fs  = fs;
    m     = (fs * 4U + 62U) / 125U;               /* round(fs / 31.25): 125->4, 250->8, 500->16 */
    if (m > MAXM) m = MAXM;
    L     = (fs * 4U) / 25U;                      /* fs / 6.25: 125->20, 250->40, 500->80 */
    if (L > MAXL) L = MAXL;
    N     = (fs * 150U + 500U) / 1000U;           /* 150 ms */
    if (N > MAXN) N = MAXN;
    refr  = fs / 5U;                              /* 200 ms */
    learn = fs * 2U;                              /* 2 s */
    delay = (38U * fs + 125U) / 250U;             /* 250 Hz에서 38 */
    lpshift = 0; while ((1UL << lpshift) < m * m) lpshift++;   /* 이득 m² = 2^lpshift (m이 2의 거듭제곱일 때 정확) */
    hr_reset();
}

static int32_t step(int32_t x)                    /* 한 샘플: 필터 사슬 -> 적분 출력 */
{
    uint32_t M2 = 2U * m;
    int32_t xm  = xb[(n + M2 - m) % M2];          /* x(n-m) */
    int32_t x2m = xb[n % M2];                     /* x(n-2m): 덮어쓰기 전의 가장 오래된 값 */
    int32_t y   = 2 * lpy1 - lpy2 + x - 2 * xm + x2m;
    xb[n % M2] = x;
    lpy2 = lpy1; lpy1 = y;
    int32_t lp = y >> lpshift;                    /* 이득 64를 되돌린다 (산술 시프트) */

    int32_t old = lpb[n % L], mid = lpb[(n + L - L / 2U) % L];   /* x(n-L), x(n-L/2) */
    hsum += lp - old;
    lpb[n % L] = lp;
    int32_t hp = mid - hsum / (int32_t)L;

    int32_t d = (2 * hp + hb[(n + 3U) % 4U] - hb[(n + 1U) % 4U] - 2 * hb[n % 4U]) >> 3;   /* hb: n-1, n-3, n-4 */
    hb[n % 4U] = hp;

    int32_t sq = d * d;
    msum += sq - sqb[n % N];
    sqb[n % N] = sq;
    return msum / (int32_t)N;
}

static void hr_process(const int16_t *x, uint32_t cnt, uint32_t t0, proc_out_t *out)
{
    out->nev = 0;
    for (uint32_t i = 0; i < cnt; i++)
    {
        int32_t mwi = step(x[i * 2U] >> 4);        /* 채널 0, Q15 -> 12비트 부호 있는 값 (채널 수 2 가정) */
        uint32_t idx = t0 + i;

        if (n < learn)                            /* 학습 2 s */
        {
            if (mwi > lmax) lmax = mwi;
            lsum += mwi;
            if (n == learn - 1U)
            {
                spki = lmax / 2;
                npki = (int32_t)(lsum / (int64_t)learn) / 2;
                th = npki + (spki - npki) / 4;
            }
        }
        else if (m1 > mwi && m1 >= m2)            /* idx-1에서 극대 */
        {
            uint32_t pn = idx - 1U;
            if (!have_r || pn - last_r > refr)    /* 불응기 200 ms 밖 */
            {
                if (m1 > th)                      /* 신호 피크 = R */
                {
                    spki = (m1 + 7 * spki) / 8;   /* 0.125 PEAKI + 0.875 SPKI */
                    uint32_t rr_ms = 0;
                    if (have_r)
                    {
                        uint32_t r = pn - last_r;
                        rr[nrr % 8U] = r; nrr++;
                        rr_ms = r * 1000U / s_fs;
                    }
                    last_r = pn; have_r = 1; nbeats++;
                    if (out->nev < PROC_MAX_EV)
                    {
                        proc_ev_t *e = &out->ev[out->nev++];
                        e->t = pn > delay ? pn - delay : 0U;
                        e->code = PROC_EV_RPEAK;
                        e->val = (int32_t)rr_ms;
                    }
                }
                else
                {
                    npki = (m1 + 7 * npki) / 8;   /* 0.125 PEAKI + 0.875 NPKI */
                }
                th = npki + (spki - npki) / 4;    /* THRESHOLD_I1 */
            }
        }
        m2 = m1; m1 = mwi;
        n++;
    }

    uint32_t k = nrr < 8U ? nrr : 8U, sum = 0;    /* RR AVERAGE1: 최근 8개 */
    for (uint32_t i = 0; i < k; i++) sum += rr[i];
    out->nval = 4;
    out->val[0] = k ? (int32_t)(600U * s_fs * k / sum) : 0;     /* bpm x 10 = 600 fs / RR평균 */
    out->val[1] = k ? (int32_t)(sum * 1000U / (k * s_fs)) : 0;  /* RR 평균 [ms] */
    out->val[2] = (int32_t)nbeats;
    out->val[3] = spki;
}

const proc_ops_t proc_hr_ecg = { "hr_ecg", 2, "bpm_x10,rr_ms,beats,spki", hr_init, hr_process, hr_reset };
