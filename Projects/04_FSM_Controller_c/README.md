# 04_FSM_Controller_c

> 계층: **HAL** (+ CMSIS DWT·PRIMASK) — 검토 전 (PlatformIO 빌드만 확인, 실보드 확인 못함)

> CubeMX(`FSM_Controller.ioc`) 생성 코드 기반. 사용자 코드는 `/* USER CODE BEGIN ... */` 영역 안과 CubeMX가 만들지 않는 `app_sched`·`app_cli`·`app_fsm`(.c/.h)에만 있다. 주변장치 설정은 02 템플릿과 같고 `.ioc`는 02를 복사해 프로젝트 이름만 바꿨다. CubeMX에서 열어 한 번 Generate 해 확인할 것.

예제설명: [FSM_Controller 예제설명.html](FSM_Controller%20예제설명.html)

버튼·셸 명령·시간 초과를 모두 "이벤트"로 바꿔 큐에 넣고, 표 기반 상태기계가 하나씩 처리하는 제어기 뼈대이다. 예로 측정 장치의 운전 순서(준비 → 측정 → 일시정지 → 완료, 고장)를 구현했다. 동작을 바꾸려면 if-else를 고치지 않고 전이 표의 행을 고친다.

## 상태와 전이

```
IDLE --(B1 짧게 / start)--> ARMED --(arm_ms)--> RUN --(run_s)--> DONE --(2 s / B1 짧게)--> IDLE
                              |                  |  ^
                 (B1 짧게/stop)                (B1 짧게)  (B1 짧게 / start)
                              v                  v  |
                            IDLE               PAUSE --(pause_s / B1 길게 / stop)--> IDLE
RUN --(B1 길게 / stop)--> IDLE        RUN --(start)--> RUN (내부 전이: 남은 시간만 출력)
(모든 상태) --(fault)--> FAULT --(clear / B1 길게, 단 FAULT에서 2 s 지난 뒤)--> IDLE
```

| 상태 | LD2 | 시간 제한 | 진입 동작 |
|---|---|---|---|
| IDLE | 꺼짐 | 없음 | — |
| ARMED | 100 ms 깜빡임 | `arm_ms`(3000) → TIMEOUT | — |
| RUN | 켜짐 | 남은 시간 → TIMEOUT | 처음이면 `run_s`(10 s), PAUSE에서 오면 남은 시간 |
| PAUSE | 500 ms 깜빡임 | `pause_s`(30 s) → TIMEOUT | — |
| DONE | 250 ms 깜빡임 | 2 s → TIMEOUT | — |
| FAULT | 50 ms 깜빡임 | 없음 | 고장 수 +1 |

## 02에서 달라진 점

| 항목 | 02 | 04 |
|---|---|---|
| 동작 결정 | 명령 핸들러가 바로 실행 | 핸들러·버튼은 이벤트만 넣고, 전이 표가 결정 |
| 새 모듈 | — | `app_fsm.c/.h`: 이벤트 큐(16), 전이 표 검색, entry/exit/action, 상태 시간 제한, 추적 출력 |
| 버튼 | 짧게 누름 메시지 | 짧게(뗄 때) / 길게(누른 채 `long_ms` 경과 순간) 두 이벤트 |
| 셸 | led, uptime, stat | start, stop, fault, clear, state, stat / 변수 `arm_ms`, `run_s`, `pause_s`, `long_ms`, `trace` |

## 구성

| 파일 | 역할 |
|---|---|
| `Core/Src/app_fsm.c`, `Core/Inc/app_fsm.h` | 엔진. 응용과 무관하므로 다른 프로젝트에 그대로 쓴다 |
| `Core/Src/main.c` | 이벤트·상태 번호, 진입 동작 `en_*`, 전이 동작 `act_*`, 조건 `g_*`, 상태 표 `s_states[]`, 전이 표 `s_trans[]`, 작업·셸 표 |
| `Core/Src/app_cli.c`, `app_sched.c` | 02와 같다 |

## 핵심 학습 내용

- **상태기계 = 상태 레지스터 + 다음 상태 논리**: 디지털논리의 무어·밀리 기계와 같다. entry 동작(LED 패턴, 시간 제한)은 상태에만 의존하는 무어형 출력, 전이 동작(남은 시간 저장, 중단 횟수)은 어느 전이였는지에 의존하는 밀리형 출력이다.
- **표의 위쪽 행이 우선**: 같은 (상태, 이벤트)에 행이 여럿이면 위에서부터 guard가 참인 첫 행이 쓰인다. `FSM_ANY` 행(FAULT)을 맨 위에 두어 어느 상태에서든 먼저 처리한다.
- **guard**: FAULT는 2 s가 지나야 `clear`가 먹힌다(`g_fault_aged`). guard가 거짓이면 다음 행을 보고, 맞는 행이 없으면 이벤트는 무시되고 `ignored`가 는다.
- **내부 전이(`FSM_SAME`)**: RUN에서 `start`는 상태를 떠나지 않고 동작만 한다. exit/entry가 없으므로 시간 제한이 다시 시작되지 않는다.
- **run-to-completion**: 이벤트 하나를 exit → action → entry까지 끝낸 뒤 다음 이벤트를 꺼낸다. 처리 중에 생긴 이벤트는 큐 뒤에 선다.
- **이벤트 큐는 생산자가 여럿**: 버튼 작업, 셸, 엔진(시간 제한), 그리고 필요하면 ISR이 모두 `fsm_post()`를 부른다. 02의 링과 달리 머리를 여럿이 쓰므로 PRIMASK로 묶는다.
- **시간 제한은 상태에 속한다**: entry에서 `fsm_set_timeout()`을 걸고, 상태가 바뀌면 엔진이 자동으로 지운다. 남은 시간이 필요한 PAUSE는 전이 동작에서 `fsm_time_left()`를 저장해 둔다.
- **길게 누름은 누른 채로 판정**: 뗄 때까지 기다리지 않고 `long_ms`가 지나는 순간 EV_BTN_LONG을 보낸다. 그 뒤 떼어도 EV_BTN_SHORT는 보내지 않는다.

## 배선

없음. LD2(PA5), B1(PC13), ST-Link 가상 COM(USART2)만 쓴다.

## 동작

```
[boot] 04_FSM_Controller  SYSCLK=64000000 Hz  reset cause: POWER-ON NRST-PIN
B1 short: start/pause/resume, B1 long: abort. Shell: start stop fault clear state.
> start
> [  4210] IDLE --START--> ARMED
  run 10 s
[  7210] ARMED --TIMEOUT--> RUN
  paused, 7410 ms left
[  9800] RUN --BTN_SHORT--> PAUSE
```

(시각은 예시이고 실보드에서 확인 못함.) 엔진의 실행 순서가 exit → action → 추적 출력 → entry이므로, 전이 동작의 출력(`run 10 s`, `paused, ...`)이 그 전이의 추적 줄보다 먼저 찍힌다.

## ISR vs 콜백

- 진짜 ISR: `SysTick_Handler`, `USART2_IRQHandler`. HAL 콜백: UART 3개(app_cli.c).
- 상태기계는 main 루프의 `fsm` 작업에서만 돈다. ISR(예: EXTI 버튼, 타이머)이 이벤트를 만들려면 `fsm_post()`만 부른다. 전이 표의 동작 함수는 ISR 문맥에서 실행되지 않는다.

## 이 템플릿을 복사해 쓰는 법

1. `enum`에 이벤트·상태를 더하고 `s_ev_names[]`, `s_states[]`에 같은 순서로 이름을 넣는다.
2. 상태마다 entry(출력·시간 제한)를 쓰고, 전이 표에 행을 더한다. 행 순서가 우선순위이다.
3. 새 입력원(센서 임계, 통신 명령, ISR)은 `fsm_post(EV_xxx)`로 이벤트만 넣는다.
4. `trace 1`로 모든 전이를 보며 시험하고, `stat`의 `ignored`로 빠뜨린 전이를 찾는다.

## Proteus

`STM32F103R_ArduinoPinmap.pdsprj`는 `Examples/08_Clock_System/11_NonBlocking_StateMachine_c`의 회로를 가져왔다. 그 예제는 외부 LED(PB0, PB1)를 쓰지만 이 템플릿은 LD2만 쓴다. 시뮬레이션 확인 못함.

## 관련 예제

`Examples/08_Clock_System/11_NonBlocking_StateMachine_c`(switch 기반 신호등 상태기계), `Examples/01_GPIO/06_ExtInt`(EXTI 버튼 → ISR에서 `fsm_post()`로 바꿀 수 있다), 01·02 템플릿.
