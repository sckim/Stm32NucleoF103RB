"""proc_hr_ecg.c와 src_synth.c를 같은 정수 연산 순서로 옮긴 PC 참조 모델 (보드 없이 알고리즘 시험).

    python hr_ecg_model.py            # 합성 ECG 여러 조건에서 검출 성능 표
    python hr_ecg_model.py --csv rec.csv --col ch0_V   # serial_viewer.py로 저장한 실제 기록에 적용

C 코드를 바꾸면 이 파일도 같이 바꿔 결과를 비교한다(C 정수 나눗셈은 0 쪽으로 자르므로 idiv()를 쓴다).
fs = 250 Hz 전용 (펌웨어 기본값). 다른 fs의 계수 비율은 proc_hr_ecg.c의 hr_init()을 본다.
"""
import argparse
import csv
import sys

FS = 250
TPL = [  # src_synth.c ecg_tpl[150]
    0, 0, 0, 0, 0, 1, 1, 2, 3, 5, 7, 10, 14, 19, 26,
    33, 43, 53, 64, 76, 87, 98, 107, 114, 118, 120, 118, 114, 107, 98,
    87, 76, 64, 53, 43, 33, 26, 19, 14, 10, 7, 4, 2, 0, -5,
    -15, -31, -52, -67, -55, 15, 167, 398, 663, 876, 950, 847, 602, 305, 47,
    -115, -175, -162, -116, -68, -33, -14, -5, -1, 0, 1, 1, 1, 2, 2,
    3, 4, 6, 8, 10, 13, 17, 21, 27, 33, 41, 49, 59, 71, 83,
    97, 113, 129, 146, 164, 182, 200, 218, 235, 251, 265, 277, 287, 294, 299,
    300, 299, 294, 287, 277, 265, 251, 235, 218, 200, 182, 164, 146, 129, 113,
    97, 83, 71, 59, 49, 41, 33, 27, 21, 17, 13, 10, 8, 6, 4,
    3, 2, 2, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0,
]
R_INDEX = 55


def idiv(a, b):
    q = abs(a) // abs(b)
    return q if (a >= 0) == (b > 0) else -q


def tri(n, period, amp):
    p, h = n % period, period // 2
    return p * 4 * amp // period - amp if p < h else amp - (p - h) * 4 * amp // period


class Synth:
    """src_synth.c와 같은 신호. noise·wander·gain은 시험용으로 바꿀 수 있다(펌웨어는 20, 150, 1)."""

    def __init__(self, bpm=72, noise=20, wander=150, gain=1.0):
        self.bpm, self.noise, self.wander, self.gain = bpm, noise, wander, gain
        self.beat = self.n = 0
        self.seed = 1

    def next(self):
        rr = 60 * FS // self.bpm
        k = self.beat
        ecg = int(TPL[k] * self.gain) if k < 150 else 0
        self.seed = (self.seed * 1103515245 + 12345) & 0xFFFFFFFF
        nz = ((self.seed >> 16) % (2 * self.noise + 1)) - self.noise if self.noise else 0
        a0 = max(0, min(4095, 2048 + tri(self.n, 4 * FS, self.wander) + ecg + nz))
        is_r = (k == R_INDEX)
        self.beat = 0 if self.beat + 1 >= rr else self.beat + 1
        self.n += 1
        return a0, is_r


class HrEcg:
    """proc_hr_ecg.c, fs = 250: m 8, L 40, N 38, 불응기 50, 학습 500, 보정 지연 38."""
    M, L, N, REFR, LEARN, DELAY = 8, 40, 38, 50, 500, 38

    def __init__(self):
        self.xb, self.lpb, self.hb, self.sqb = [0] * 16, [0] * 40, [0] * 4, [0] * 38
        self.lpy1 = self.lpy2 = self.hsum = self.msum = self.m1 = self.m2 = 0
        self.n = 0; self.spki = self.npki = self.th = self.lmax = self.lsum = 0
        self.last_r = None; self.rr = []; self.beats = []

    def step(self, adc):
        n, x = self.n, (adc - 2048)
        xm, x2m = self.xb[(n + 8) % 16], self.xb[n % 16]
        y = 2 * self.lpy1 - self.lpy2 + x - 2 * xm + x2m
        self.xb[n % 16] = x
        self.lpy2, self.lpy1 = self.lpy1, y
        lp = y >> 6
        old, mid = self.lpb[n % 40], self.lpb[(n + 20) % 40]
        self.hsum += lp - old
        self.lpb[n % 40] = lp
        hp = mid - idiv(self.hsum, 40)
        d = (2 * hp + self.hb[(n + 3) % 4] - self.hb[(n + 1) % 4] - 2 * self.hb[n % 4]) >> 3
        self.hb[n % 4] = hp
        sq = d * d
        self.msum += sq - self.sqb[n % 38]
        self.sqb[n % 38] = sq
        mwi = self.msum // 38
        if n < self.LEARN:
            self.lmax = max(self.lmax, mwi); self.lsum += mwi
            if n == self.LEARN - 1:
                self.spki = self.lmax // 2
                self.npki = idiv(self.lsum, self.LEARN) // 2
                self.th = self.npki + idiv(self.spki - self.npki, 4)
        elif self.m1 > mwi and self.m1 >= self.m2:
            pn = n - 1
            if self.last_r is None or pn - self.last_r > self.REFR:
                if self.m1 > self.th:
                    self.spki = idiv(self.m1 + 7 * self.spki, 8)
                    if self.last_r is not None:
                        self.rr = (self.rr + [pn - self.last_r])[-8:]
                    self.last_r = pn
                    self.beats.append(max(0, pn - self.DELAY))
                else:
                    self.npki = idiv(self.m1 + 7 * self.npki, 8)
                self.th = self.npki + idiv(self.spki - self.npki, 4)
        self.m2, self.m1 = self.m1, mwi
        self.n += 1

    def bpm(self):
        return 60 * FS / (sum(self.rr) / len(self.rr)) if self.rr else 0.0


def score(bpm, noise=20, wander=150, gain=1.0, secs=60):
    s, h, truth = Synth(bpm, noise, wander, gain), HrEcg(), []
    for k in range(secs * FS):
        a, r = s.next()
        if r:
            truth.append(k)
        h.step(a)
    truth = [t for t in truth if t > 2 * FS + 60]                     # 학습 2 s 뒤부터 평가
    det = [d for d in h.beats if d > 2 * FS + 60 - 12]             # 같은 구간의 검출만
    tp = sum(1 for t in truth if any(abs(d - t) <= 12 for d in det))   # ±48 ms 안
    fp = sum(1 for d in det if not any(abs(d - t) <= 12 for t in truth))
    err = [min((d - t for t in truth), key=abs) for d in det if truth]
    return len(truth), tp, fp, sum(err) / max(1, len(err)), h.bpm()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--csv", help="serial_viewer.py가 저장한 CSV에 적용 (fs 250 가정)")
    ap.add_argument("--col", default="ch0_V")
    a = ap.parse_args()
    if a.csv:
        h = HrEcg()
        with open(a.csv) as f:
            for row in csv.DictReader(f):
                h.step(int(round(float(row[a.col]) * 4096 / 3.3)))
        print(f"beats {len(h.beats)}, bpm {h.bpm():.1f}, R at samples {h.beats[:10]} ...")
        return 0
    print(f"{'condition':34s} {'truth':>5s} {'TP':>4s} {'FP':>3s} {'loc err[smp]':>12s} {'bpm est':>8s}")
    cases = [("bpm 40", dict(bpm=40)), ("bpm 72 (firmware default)", dict(bpm=72)), ("bpm 100", dict(bpm=100)),
             ("noise ±80", dict(bpm=72, noise=80)), ("wander ±600", dict(bpm=72, wander=600)),
             ("amplitude x0.3", dict(bpm=72, gain=0.3)), ("amplitude x2", dict(bpm=72, gain=2.0))]
    bad = 0
    for name, kw in cases:
        n, tp, fp, e, b = score(**kw)
        bad += (tp != n) + fp
        print(f"{name:34s} {n:5d} {tp:4d} {fp:3d} {e:12.1f} {b:8.1f}")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
