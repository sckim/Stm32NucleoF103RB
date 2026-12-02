# 06_Biosignal_Sampler_c

> 계층: **HAL** (+ CMSIS DWT·PRIMASK), 분석부 `proc_*.c`는 HAL 비의존 순수 C — 검토 전 (PlatformIO 빌드, PC 참조 모델·파서 시험만 확인, 실보드 확인 못함)

> CubeMX(`Biosignal_Sampler.ioc`) 생성 코드 기반. 사용자 코드는 `/* USER CODE BEGIN ... */` 영역 안과 CubeMX가 만들지 않는 `app_*`·`proc_*`·`src_synth`(.c/.h)에만 있다. `.ioc`는 03 템플릿과 같은 주변장치 설정에서 TIM3 ARR만 399(250 Hz)로 바꿨다. CubeMX에서 열어 한 번 Generate 해 확인할 것.

예제설명: [Biosignal_Sampler 예제설명.html](Biosignal_Sampler%20예제설명.html)

연구용 생체신호 샘플러이다. A0·A1을 고정 fs(기본 250 Hz)로 동시에 샘플링하고, 32샘플 블록마다 **교체형 분석 알고리즘**을 돌려 결과(심박수 등)와 사건(R 피크 등)을 낸다. 출력은 사람이 읽는 텍스트, 또는 CRC가 붙은 **이진 프레임**이고, `host_pc/serial_viewer.py`가 받아 실시간으로 그리고 CSV로 저장한다. 09 템플릿은 같은 프레임을 BLE로 중계한다.

## 구조

```
TIM3 TRGO(250 Hz) → ADC1 스캔(A0, A1) → DMA ping-pong ─HT/TC 콜백─▶ app_acq: 블록 32 x 2, Q15
                                                                          │ (set src 1이면 src_synth로 덮음)
                                                                          ▼
                                     proc_table[algo] → process(블록) → 결과 값 + 사건      (DWT로 사이클 측정)
                                                                          ▼
                                    out 0: 텍스트 printf      out 1: app_frame (A5 5A | type | seq | len | payload | CRC-16)
                                                                          ▼
                                                  USART2 송신 링(02) → ST-Link VCP → host_pc/serial_viewer.py
```

## 03에서 달라진 점

| 항목 | 03 | 06 |
|---|---|---|
| 획득 | CSV로 바로 출력 | `app_acq`가 Q15 블록을 넘긴다 (`(adc − 2048) × 16`) |
| 분석 | 없음 | `proc_ops_t` 함수 표: raw, stats, hr_ecg. `set algo`로 실행 중 교체 |
| 출력 | CSV 텍스트 | 텍스트(요약) 또는 이진 프레임(META·RAW·RESULT·EVENT, CRC-16) |
| 신호원 | ADC | ADC 또는 합성 ECG(`set src 1`, 샘플 시각은 그대로 TIM3) |
| 계측 | overrun | + 블록당 분석 사이클·CPU 부하(`stat`) |
| PC | 터미널·플로터 | `host_pc/`: 파서, 실시간 뷰어, 파서 시험, hr_ecg 참조 모델 |

## 분석 알고리즘

| 번호·이름 | 결과 값 | 사건 | 설명 |
|---|---|---|---|
| 0 `raw` | 없음 | 없음 | 계산 없음. 원시 데이터만 PC로 |
| 1 `stats` | mean0, rms0, mean1, rms1 (Q15) | 없음 | 블록 평균과 교류 RMS. 새 알고리즘을 만들 때 복사할 예시 |
| 2 `hr_ecg` | bpm_x10, rr_ms, beats, spki | R 피크(t, RR ms) | Pan-Tompkins(1985) 간소화. 채널 0만 사용 |

**hr_ecg의 근거와 바꾼 점** (J. Pan, W. J. Tompkins, IEEE Trans. Biomed. Eng. BME-32(3):230–236, 1985)
- 원 논문은 fs 200 Hz 기준 정수 계수이다. 저역통과 식 (3)(이득 36, 차단 약 11 Hz, 지연 6), 고역통과 식 (6)(이득 32, 차단 약 5 Hz, 지연 16), 5점 미분(지연 2), 제곱, 150 ms 이동창 적분(30샘플)을 쓴다.
- 250 Hz에서는 같은 구조로 영점 위치를 맞췄다. 저역 `x(n) − 2x(n−8) + x(n−16)`(첫 영점 31.25 Hz, 이득 64), 고역 이동합 길이 40(지연 20), 적분 38샘플이다. 대역통과 −3 dB 대역을 계산하면 원 설계(200 Hz)는 4.9–11.8 Hz, 이 설계(250 Hz)는 4.8–11.5 Hz이다.
- **fs를 바꾸면 계수를 다시 정해야 한다.** `hr_init()`은 125·500 Hz에서 같은 비율로 m·L·N을 바꾸지만, 검증은 250 Hz에서만 했다.
- 판정은 적분 파형의 SPKI/NPKI 갱신(0.125/0.875), THRESHOLD_I1 = NPKI + 0.25(SPKI − NPKI), 불응기 200 ms, 학습 2 s, RR AVERAGE1(최근 8개)만 쓴다.
- **간소화로 뺀 것**: 대역통과 신호 쪽 문턱(SPKF·NPKF), 두 번째 문턱과 searchback(RR 평균의 166 %), T파 판별(360 ms 안 기울기 비교), RR AVERAGE2(92–116 %). 잡음이 크거나 리듬이 불규칙한 실제 ECG에서는 이것들이 필요하다.

**검증(PC)**: `host_pc/hr_ecg_model.py`는 `proc_hr_ecg.c`와 `src_synth.c`를 같은 정수 연산으로 옮긴 모델이다. 합성 ECG(40–100 bpm, 잡음 ±80, 기저선 흔들림 ±600, 진폭 ×0.3–×2)에서 학습 2 s 이후 미검출 0, 오검출 0, R 위치 오차 평균 ±2샘플 이내였다. 합성 ECG는 가우스 곡선 5개로 만든 교육용 모형이라, 실제 ECG에서의 성능은 확인 못함이다. C 코드 자체를 PC에서 실행해 보지는 못했다.

## 이진 프레임

`0xA5 0x5A | type | seq | len(2) | payload | crc(2)`, little-endian. CRC-16/CCITT-FALSE(다항식 0x1021, 초기값 0xFFFF)를 type부터 payload 끝까지 계산한다. Python에서는 `binascii.crc_hqx(data, 0xFFFF)`이다.

| type | 내용 | 언제 |
|---|---|---|
| META 0x04 | u16 fs, u8 nch, u8 algo_id, u8 blk, "이름;결과이름들" | start |
| RAW 0x01 | u32 t0, u8 nch, u8 n, i16 x[n·nch] (Q15) | 블록마다 (`raw 1`) |
| RESULT 0x02 | u32 t0, u8 algo_id, u8 nval, i32 val[nval] | 블록마다 |
| EVENT 0x03 | u32 t, u8 code(1 = R), i32 val(RR ms) | 사건마다 |

250 Hz에서 RAW 142 B + RESULT 30 B가 128 ms마다 나가므로 약 1.34 kB/s이다. 115200 bps 선로(11.52 kB/s)의 약 12 %이다. 03의 CSV(시각 열 포함 4~5 kB/s)보다 약 4배 적다.

F103에도 하드웨어 CRC 장치가 있다(RM0008 4장 CRC). 그러나 32비트 워드 단위의 CRC-32 하나뿐이고 반사·초기값을 바꿀 수 없어 PC 표준 함수와 결과가 다르다. 그래서 소프트웨어 CRC-16을 썼다. 하드웨어 CRC는 `Examples/10_Flash_CRC`에서 다룬다.

## 셸

| 명령·변수 | 뜻 |
|---|---|
| `start` / `stop` | 측정 시작·정지 (B1 짧게 누름과 같다) |
| `algo` / `algo <이름>` | 알고리즘 목록 / 이름으로 바꾸기 (예: `algo hr_ecg`, 실행 중이면 다시 시작) |
| `stat` | 블록 수, overrun, 프레임 수, 분석 사이클과 CPU 부하, 작업 통계 |
| `set algo 0..2` | 분석 교체(실행 중이면 다시 시작) |
| `set fs 125/250/500` | 샘플링 주파수 (hr_ecg는 250에서만 검증) |
| `set src 0/1` | ADC / 합성 ECG |
| `set bpm 30..100` | 합성 ECG 심박수 |
| `set out 0/1` | 텍스트 / 이진 프레임 (뷰어는 1) |
| `set raw 0/1` | 이진 모드에서 RAW 프레임 보내기 |

## 배선과 안전

| 신호 | 핀 | 연결 |
|---|---|---|
| A0 | PA0 | ECG 아날로그 전단 출력 (예: AD8232 모듈 OUTPUT, 0~3.3 V) 또는 AD2 W1 |
| A1 | PA1 | 두 번째 신호 (호흡, PPG 등) 또는 비워 둠 |
| GND | GND | 전단 GND |

- **전극을 ADC 핀에 직접 연결하지 않는다.** 계측 증폭기 전단(차동 증폭, 우측다리 구동, 대역 제한)이 있어야 한다.
- 사람 몸에 연결할 때는 상용 전원과 절연한다(노트북을 배터리로, USB 절연기 등). 교육용 회로이며 의료기기가 아니다.
- 전단이 없으면 `set src 1`(합성 ECG)로 시험하거나, AD2 W1에 사용자 정의 파형(예: `hr_ecg_model.py`의 표를 반복)을 넣어 시험한다. AD2_extension 실드에서는 J4가 W1이다.

## PC 수신 (`host_pc/`)

```
pip install -r host_pc/requirements.txt
python host_pc/test_frame_parser.py                    # 파서 시험 (보드 없이)
python host_pc/hr_ecg_model.py                         # hr_ecg 참조 모델 (보드 없이)
python host_pc/serial_viewer.py --demo                 # 뷰어 화면 시험 (보드 없이)
python host_pc/serial_viewer.py --port COM9 --synth    # 보드의 합성 ECG
python host_pc/serial_viewer.py --port COM9 --csv rec.csv
```

뷰어는 연결하면 `set out 1`, `start`를 보내고, 끝낼 때 `stop`, `set out 0`을 보낸다. 셸 에코 같은 텍스트가 섞여도 동기 바이트와 CRC로 걸러낸다. 확인한 것은 `test_frame_parser.py` 전부 통과와 `--demo --snapshot` 그림 저장이다. 실보드 연결은 확인 못함.

## ISR vs 콜백

- 진짜 ISR: `SysTick_Handler`, `DMA1_Channel1_IRQHandler`, `USART2_IRQHandler`.
- HAL 콜백(ISR 문맥): `HAL_ADC_ConvHalfCpltCallback`·`ConvCpltCallback`(app_acq.c, 준비 플래그와 overrun), UART 콜백 3개(app_cli.c).
- 분석과 프레임 조립은 main 루프의 `proc` 작업이 한다. 마감은 블록 주기 128 ms(250 Hz)이다.

## 새 알고리즘을 더하는 법

1. `proc_stats.c`를 복사해 `proc_xxx.c`를 만들고 `name`·`id`·`val_names`·`process()`를 바꾼다. HAL과 printf를 쓰지 않는다.
2. `proc_table.c`에 extern과 한 줄을 더하고, `main.c`의 `algo` 변수 최대값을 늘린다.
3. PC에서 먼저 시험하려면 `hr_ecg_model.py`처럼 같은 연산을 Python으로 옮겨 합성 신호에 돌려 본다.
4. `stat`의 `load`로 블록당 시간이 충분히 작은지 본다.

## Proteus

`STM32F103R_ArduinoPinmap.pdsprj`는 03 템플릿(04_ADC_DMA_TimTrigger)의 회로이다. PA0·PA1은 STM32F103C8에도 있다. 시뮬레이션 확인 못함.

## 관련 예제

03 템플릿(`../03_ADC_DMA_Logger`, 같은 획득 경로), `Examples/03_ADC/04_ADC_DMA_TimTrigger`, `Examples/08_Clock_System/10_DWT_Profiling_Reg_c`, `Examples/10_Flash_CRC`.
