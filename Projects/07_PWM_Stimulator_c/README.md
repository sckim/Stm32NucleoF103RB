# 07_PWM_Stimulator_c

> 계층: **HAL** + 레지스터(TIMx PSC/ARR/CCR/CCMR/CCER, AFIO MAPR) — 검토 전 (PlatformIO 빌드만 확인, 실보드 확인 못함)

> CubeMX(`PWM_Stimulator.ioc`) 생성 코드 기반. 사용자 코드는 `/* USER CODE BEGIN ... */` 영역 안과 CubeMX가 만들지 않는 `app_sched`·`app_cli`·`app_stim`(.c/.h)에만 있다. `.ioc`는 02 템플릿에 TIM2(PWM CH2, PB3)·TIM3(PWM CH1, PB4)을 더해 직접 편집했다. PB3·PB4 리맵은 기존 예제에 없던 설정이라 **CubeMX에서 열어 핀 배치와 Generate 결과(`HAL_TIM_MspPostInit`의 `__HAL_AFIO_REMAP_TIM2_PARTIAL_1()`·`__HAL_AFIO_REMAP_TIM3_PARTIAL()`)를 꼭 확인할 것**.

예제설명: [PWM_Stimulator 예제설명.html](PWM_Stimulator%20예제설명.html)

연구용 2채널 PWM 자극 신호 발생기이다. 채널마다 주파수(0.1 Hz–20 kHz)·듀티·버스트(켜짐/꺼짐 ms)를 셸로 정하고, 세션 시간 제한과 B1 비상 정지를 둔다. PEMF 코일 드라이버, LED 광자극, 서보 같은 **바깥 구동단에 주는 제어 신호**를 만든다.

## 안전 (먼저 읽는다)

- 이 템플릿은 3.3 V/5 V 논리 신호만 낸다. 코일·전극·고휘도 LED를 핀이나 실드 J7/J8에 직접 연결하지 않는다. 코일은 MOSFET과 플라이백 다이오드, 전류 제한이 있는 드라이버를 거쳐 구동한다.
- 사람에게 자극을 줄 때의 안전 기준, 절연, 기관 승인(IRB 등)은 연구자의 책임이다. 이 코드는 의료기기가 아니며 그런 시험을 하지 않았다.
- 세션 시간 제한(`limit_s`, 기본 600 s)과 B1 비상 정지는 소프트웨어 장치이다. 하드웨어 차단(비상 스위치, 퓨즈)을 대신하지 않는다.

## 출력 핀과 실드

| 채널 | 타이머 | MCU 핀 | Arduino | AD2_extension 실드 |
|---|---|---|---|---|
| A | TIM2_CH2 (부분 리맵 1) | PB3 | D3 | J7: 1 GND, 2 +5 V, 3 신호(5 V) |
| B | TIM3_CH1 (부분 리맵) | PB4 | D5 | J8: 1 GND, 2 +5 V, 3 신호(5 V) |

- PB3은 리셋 때 JTDO, PB4는 NJTRST이다. `HAL_MspInit()`의 `__HAL_AFIO_REMAP_SWJ_NOJTAG()`(AFIO->MAPR.SWJ_CFG = 010, SWD만 사용)이 두 핀을 풀어 준다(RM0008 Rev 21 Table 37, p177). SWD(PA13/PA14) 디버깅과 업로드는 그대로 된다.
- 타이머 연결: TIM2_REMAP = 01이면 TIM2_CH2가 PB3(Table 45, p179), TIM3_REMAP = 10이면 TIM3_CH1이 PB4(Table 44, p178). TIM2 부분 리맵 1에서 CH3·CH4는 PA2·PA3(USART2)에 남으므로 쓰지 않는다.
- Nucleo의 D3 = PB3, D5 = PB4는 UM1724 Rev 17 p31 표로 확인했다.

## 극성: 왜 기본이 "자극 = Low"인가

실드의 J7/J8 레벨 시프터를 넷리스트로 확인했다(AD2_extension v1.0, kicad-cli 10.0).

```
IOREF ─┬─ R9 10k ─┐            +5V ─ R8 10k ─┐
       │          │                          │
       └─ G  Q3  S ── DIO3 (PB3)     D ──────┴── J7-3
```

- PB3이 Low이면 Q3이 켜져 J7-3도 Low가 된다. PB3이 High이거나 **떠 있으면**(리셋 중, 프로그램 전, 입력 상태) Q3이 꺼져 J7-3은 R8로 **5 V(High)**가 된다.
- 따라서 J7의 "아무것도 안 할 때" 레벨은 High이다. 이 템플릿은 휴지 = High, 자극 펄스 = Low로 둔다(`pol 0`, CCER.CCxP = 1). MCU가 리셋되거나 멈추거나 IWDG로 다시 시작해도 자극이 켜진 채로 남지 않게 하기 위해서이다.
- 바깥 드라이버는 "입력 Low일 때만 켜짐"으로 설계한다. 드라이버가 High 동작이면 `set pol 1`로 바꾸되, 그때는 리셋·전원 투입 순간 J7이 High(= 자극)가 된다는 점을 하드웨어로 막는다.
- 핀을 타이머 출력으로 바꾸기 전에 CCxE를 먼저 켠다(main.c `TIMx_Init 2`). 출력이 꺼진 채 AF가 되면 짧게 Low가 나갈 수 있기 때문이다. 전원 투입부터 초기화까지의 J7 파형은 확인 못함이다(실험 E).

## 02에서 달라진 점

| 항목 | 02 | 07 |
|---|---|---|
| 새 주변장치 | — | TIM2·TIM3 PWM (프리로드 켬, PWM 모드 1, 극성 Low) |
| 새 모듈 | — | `app_stim.c/.h`: PSC/ARR 자동 선택, 버스트, 세션 제한, 즉시 정지 |
| B1 | 짧게 누름 메시지 | 비상 정지 (눌림 확정 즉시) |
| 작업 | led, button, cli, report | + `stim`(1 ms) |

## 셸

| 명령 | 하는 일 |
|---|---|
| `show` | 채널마다 요청값과 실제값(주파수·듀티), PSC·ARR·CCR, 분해능, 버스트, 극성, 남은 시간 |
| `start` | 사용(`*_en 1`) 채널 출력 시작. 세션 제한 적용 |
| `stop` | 모든 출력 즉시 휴지 레벨 (B1과 같다) |
| `stat` | show + 작업 통계 |
| `help`, `get`, `set`, `reset` | 02와 같다 |

| 변수 | 범위 | 기본 | 뜻 |
|---|---|---|---|
| `a_hz10`, `b_hz10` | 1–200000 | 100, 10 | 주파수 × 10 (100 = 10.0 Hz) |
| `a_duty10`, `b_duty10` | 0–1000 | 500, 100 | 듀티 × 10 (250 = 25.0 %) |
| `a_on`/`a_off`, `b_on`/`b_off` | 0–60000 ms | 0 | 버스트 켜짐/꺼짐. 둘 중 하나가 0이면 연속 |
| `a_en`, `b_en` | 0–1 | 1, 0 | start 때 출력할 채널 |
| `pol` | 0–1 | 0 | 0 = 자극 Low·휴지 High(실드), 1 = 자극 High |
| `limit_s` | 1–3600 | 600 | 세션 시간 제한, 넘으면 자동 정지 |

## 핵심 학습 내용

- **주파수 → PSC/ARR**: 한 주기의 타이머 클럭 수 = 64 MHz / f. PSC를 가장 작게(= ARR을 가장 크게) 골라 듀티 분해능을 최대로 한다. PSC+1 = ⌈클럭 수 / 65536⌉, ARR+1 = 클럭 수 / (PSC+1). 예: 10 Hz → PSC 97, ARR 65305(분해능 1/65306), 20 kHz → PSC 0, ARR 3199(1/3200). 0.1 Hz–20 kHz에서 주파수 오차 ±7 ppm 이내(계산, 측정 안 함).
- **프리로드**: CR1.ARPE, CCMRx.OCxPE = 1이면 PSC·ARR·CCR의 새 값이 다음 업데이트 이벤트에 한꺼번에 적용된다. 실행 중에 바꿔도 잘린 펄스가 생기지 않는다. 대신 지금 주기가 끝날 때까지 기다린다(0.1 Hz면 최대 10 s).
- **즉시 정지**: OCxM = 100(강제 비활성)은 프리로드가 없어 쓰는 즉시 출력이 휴지 레벨이 된다. 비상 정지와 버스트 꺼짐에 쓴다.
- **두 타이머 = 독립 주파수**: A와 B가 서로 다른 타이머라 주파수를 따로 정한다. 대신 두 채널의 위상은 맞춰지지 않는다.

## 설계상 한계

- 버스트 켜고 끄기는 1 ms 소프트웨어 작업이 OCxM을 바꾸는 방식이다. 버스트 경계가 PWM 주기와 맞지 않아 첫·마지막 펄스가 잘릴 수 있고, 경계 시각 분해능이 1 ms이다. 정밀한 버스트가 필요하면 다른 타이머를 게이트(슬레이브 모드)로 쓰거나 반복 카운터가 있는 TIM1을 쓴다.
- 실드의 5 V 쪽은 10 kΩ 풀업으로 올라가므로 휴지(High)로 돌아가는 가장자리가 느리다. 부하 용량 100 pF이면 시정수 1 µs이다. 20 kHz(주기 50 µs)에서 듀티가 약 1~2 % 늘어 보인다(예제설명 6절 계산기). 높은 주파수의 정밀한 듀티가 필요하면 실드를 거치지 않고 PB3/PB4를 직접 쓰거나 드라이버 입력 용량을 줄인다.
- 서보처럼 "펄스 = High"를 기대하는 장치는 `pol 1`이 필요하다. 그때 리셋 순간 J7이 High가 되므로 서보가 끝으로 움직일 수 있다.

## ISR vs 콜백

- 진짜 ISR: `SysTick_Handler`, `USART2_IRQHandler`. HAL 콜백: UART 3개(app_cli.c).
- PWM 파형은 타이머 하드웨어가 만들어 인터럽트가 없다. 버스트·시간 제한·비상 정지는 main 루프의 작업이 한다.

## Proteus

`STM32F103R_ArduinoPinmap.pdsprj`는 `Examples/06_Timers_RTC/05_TIM_PWM`의 회로를 가져왔다(그 예제는 PA8·PA10). PB3·PB4는 STM32F103C8에도 있다. 회로에 PB3·PB4 출력을 오실로스코프로 연결해 봐야 하며, 실드의 레벨 시프터는 Proteus 회로에 없다. 시뮬레이션 확인 못함.

## 관련 예제

`Examples/06_Timers_RTC/05_TIM_PWM`·`14_TIM_Preload_URS_Reg_c`·`15_TIM_CenterAligned_PWM_Reg_c`, `Examples/08_Clock_System/07_AFIO_Remap_Reg_c`, 02 템플릿.
