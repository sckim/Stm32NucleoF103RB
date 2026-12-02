# 08_Pulse_Timing_Capture_c

> 계층: **HAL**(입력 캡처·PWM) + 레지스터(SR.CCxOF, CCMRx.ICxF, PSC) — 검토 전 (PlatformIO 빌드만 확인, 실보드 확인 못함)

> CubeMX(`Pulse_Timing_Capture.ioc`) 생성 코드 기반. 사용자 코드는 `/* USER CODE BEGIN ... */` 영역 안과 CubeMX가 만들지 않는 `app_sched`·`app_cli`·`app_cap`(.c/.h)에만 있다. `.ioc`는 02 템플릿에 TIM2(PWM 시험 출력 2채널)와 TIM3(입력 캡처 4채널, 간접 TI 포함, 인터럽트)을 더해 직접 편집했다. CubeMX에서 열어 핀 배치와 Generate 결과를 확인할 것.

예제설명: [Pulse_Timing_Capture 예제설명.html](Pulse_Timing_Capture%20예제설명.html)

두 디지털 입력의 상승·하강 시각을 타이머 하드웨어로 잡아 **주기, 폭, 그리고 A 상승 → B 상승 지연**을 잰다. 예를 들어 동공반사(PLR) 실험의 빛 자극 트리거와 카메라 프레임 동기, 07 자극기 출력과 반응 신호 사이의 지연을 µs 단위로 기록한다. 시각은 64비트라 몇 시간을 재도 되돌지 않는다.

## 핀과 배선

| 신호 | 핀 | Arduino | 타이머 |
|---|---|---|---|
| 입력 A | PA6 | D12 | TIM3_CH1(상승) + CH2(하강, 간접 TI1) |
| 입력 B | PB0 | A3 | TIM3_CH3(상승) + CH4(하강, 간접 TI3) |
| 시험 A 출력 | PA0 | A0 | TIM2_CH1, 2 Hz, 폭 10 ms |
| 시험 B 출력 | PA1 | A1 | TIM2_CH2(PWM 모드 2), A 상승 25 ms 뒤 상승 |

- 시험: 점퍼 A0 → D12, A1 → A3. `stat`에서 A 주기 500 ms, A 폭 10 ms, A→B 지연 25 ms가 나오면 정상이다.
- 입력은 3.3 V 논리이다(PA6·PB0은 ADC 입력을 겸하는 핀이라 5 V 허용(FT)이 아니다. DS5319 Rev 19 p29 핀 표). 5 V 신호는 분압하거나 레벨 시프트한다. 떠 있을 수 있는 신호원에는 풀다운을 단다.
- 모든 핀이 STM32F103C8(48핀)에도 있어 Proteus에서 시뮬레이션할 수 있도록 골랐다.

## 핵심 학습 내용

- **입력 캡처 = 에지 검출기 + 래치**: 에지 순간의 CNT를 하드웨어가 CCRx에 잡는다. CPU가 늦게 와도 측정값에는 소프트웨어 지연이 들어가지 않는다. 분해능은 눈금 하나(1 µs 또는 15.625 ns)이다.
- **F1은 한 채널이 한 에지만 잡는다**(CCER.CCxP: 상승/하강, RM0008 Rev 21 p418). 그래서 같은 핀을 두 채널에 연결한다. 직접 TI(CCxS = 01)로 상승을, 간접 TI(CCxS = 10)로 하강을 잡는다.
- **64비트 시각** = (넘침 횟수 << 16) | CCR. 넘침과 캡처가 같은 ISR 진입에서 함께 처리될 때는 보정이 필요하다. HAL은 캡처 콜백을 넘침 콜백보다 먼저 부르기 때문이다. 그래서 "UIF가 서 있고 CCR < 0x8000이면 넘침 + 1"로 고친다. 무작위로 겹치게 한 모의 20만 회에서 오류 0이었다(PC 계산).
- **같은 타이머의 두 입력**: A와 B가 같은 CNT를 쓰므로 A→B 지연을 눈금 하나 오차로 잰다. 다른 타이머였다면 두 카운터의 시작 차이가 지연에 더해진다.
- **입력 필터(ICxF)**: N번 연속 같은 값을 보아야 에지로 인정한다(RM0008 p415 표). 짧은 잡음 펄스를 없애지만 모든 에지가 N/f<sub>SAMPLING</sub>만큼 늦어진다. 두 입력에 같은 필터를 쓰면 지연 측정에서는 상쇄된다.
- **오버캡처(SR.CCxOF)**: 읽기 전에 다음 캡처가 오면 앞 값을 잃는다. 세어서 `stat`에 보인다. 인터럽트 처리보다 빠른 펄스열(수십 kHz 이상)에서 생긴다.

## 셸

| 명령 | 하는 일 |
|---|---|
| `start` / `clear` | 통계와 시각을 0으로 하고 캡처 시작 |
| `stop` | 캡처 정지 |
| `stat` | A·B 주기·폭, A→B 지연의 개수·평균·최소·최대·p-p, 에지 수, 오버캡처, 작업 통계 |

| 변수 | 범위 | 기본 | 뜻 |
|---|---|---|---|
| `res` | 0–1 | 0 | 0 = 1 µs 눈금(PSC 63), 1 = 15.625 ns 눈금(PSC 0) |
| `filt` | 0–15 | 0 | 입력 필터 ICxF |
| `print` | 0–2 | 1 | 0 없음, 1 펄스마다 한 줄, 2 에지마다 CSV(`t_us,input,edge`) |
| `t_en` | 0–1 | 1 | 시험 신호 켬 |
| `t_hz10` | 16–10000 | 20 | 시험 주파수 × 10 (20 = 2 Hz) |
| `t_w_us` | 10–600000 | 10000 | 시험 A 펄스 폭 [µs], 10 µs 단위 |
| `t_dly_us` | 10–600000 | 25000 | 시험 B 상승 지연 [µs], 10 µs 단위 |

## ISR vs 콜백

- 진짜 ISR: `SysTick_Handler`, `TIM3_IRQHandler`, `USART2_IRQHandler`.
- HAL 콜백(ISR 문맥, app_cap.c): `HAL_TIM_IC_CaptureCallback`(64비트 시각을 만들어 이벤트 큐에 넣음, 오버캡처 계수), `HAL_TIM_PeriodElapsedCallback`(넘침 계수). UART 콜백 3개는 app_cli.c.
- 주기·폭·지연 계산과 출력은 main 루프의 `cap` 작업(2 ms)이 한다.

## 설계상 한계

- `print 1`이나 `print 2`로 빠른 펄스열(수백 Hz 이상)을 재면 출력이 115200 bps를 넘어 송신 링이 찬다. 빠른 신호는 `print 0`으로 두고 `stat`만 본다.
- 이벤트 큐는 64칸이다. `cap` 작업(2 ms 주기)이 비우기 전에 64개 넘는 에지가 오면(약 30 kHz 이상) `queue full`이 는다.
- 64비트 보정은 "캡처 ISR이 넘침 뒤 반 바퀴(1 µs 눈금에서 32.8 ms, 15.625 ns 눈금에서 0.51 ms) 안에 처리된다"는 가정 위에 있다.
- 시험 신호의 B는 PWM 모드 2라 "A 상승 + 지연"에 올라가 주기 끝까지 High이다. B의 폭은 주기 − 지연이다.

## Proteus

`STM32F103R_ArduinoPinmap.pdsprj`는 `Examples/06_Timers_RTC/07_TIM_PWMInput_c`의 회로를 가져왔다. 이 템플릿의 핀(PA0, PA1, PA6, PB0)은 모두 STM32F103C8에 있으므로, 회로에서 PA0–PA6, PA1–PB0을 연결하면 시험 신호로 시뮬레이션할 수 있을 것이다. 시뮬레이션 확인 못함.

## 관련 예제

`Examples/06_Timers_RTC/06_TIM_InputCapture`·`07_TIM_PWMInput_c`·`16_TIM_IC_Filter_Overcapture_Reg_c`, 07 템플릿(`../07_PWM_Stimulator_c`, 자극 신호원).
