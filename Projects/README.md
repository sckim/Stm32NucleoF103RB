# Projects — 기능을 묶은 시작점 템플릿

[Examples](../Examples)에서 주변장치를 하나씩 익혔다면, 이 폴더의 템플릿으로 여러 기능을 한 프로그램에 묶는다. 각 템플릿은 그대로 빌드되는 완결된 프로젝트이고, 폴더를 복사해 자기 프로젝트의 출발점으로 쓴다.

- 모든 템플릿은 **HAL + CubeMX `.ioc`** 기반이다(모든 템플릿이 같은 계층이라 폴더명에 계층 표기를 두지 않는다). 폴더명 끝의 `_c`는 사용자 검토 전이라는 뜻이고, 검토를 마친 01~03에는 붙이지 않는다(Examples와 같은 규칙).
- 사용자 코드는 `/* USER CODE BEGIN ... */` 영역과 CubeMX가 만들지 않는 `app_*.c`·`drv_*.c`·`proc_*.c` 파일에만 있다. CubeMX에서 다시 Generate 해도 지워지지 않는다.
- 템플릿끼리 코드를 공유하지 않는다. 각 폴더가 독립 복사본이라 하나만 떼어 가도 빌드된다.
- 문서: 템플릿마다 `README.md`(요약)와 `<이름> 예제설명.html`(구조·동작·실험·확인 문제, 계산기·시뮬레이터 포함)이 있다.

## 템플릿 목록

| 템플릿 | 묶은 기능 | 이런 프로젝트에 | 먼저 볼 Examples |
|---|---|---|---|
| [01_Skeleton](01_Skeleton) | printf, 비차단 주기 스케줄러, IWDG, 버튼 디바운스 | 모든 프로젝트의 출발점 | 02_USART/01, 08_Clock_System/05·10·11, 09_WatchDog_Sleep/07 |
| [02_UART_CLI_Shell](02_UART_CLI_Shell) | 수신 인터럽트 + 링 버퍼, 명령 테이블 파서 | PC에서 명령으로 설정을 바꾸는 장치 | 02_USART/02·03·05 |
| [03_ADC_DMA_Logger](03_ADC_DMA_Logger) | TIM 트리거 ADC + DMA, CSV 텍스트 출력 | 아날로그 신호를 일정 주기로 기록 | 03_ADC/04 |
| [04_FSM_Controller_c](04_FSM_Controller_c) | 상태기계, 버튼 이벤트, 타이머 | 모드가 있는 제어기 | 01_GPIO/06, 08_Clock_System/11 |
| [05_LowPower_SensorNode_c](05_LowPower_SensorNode_c) | I2C 센서, RTC 알람, Stop 모드, BKP | 배터리로 오래 동작하는 측정 노드 | 04_I2C/04, 06_Timers_RTC/13, 09_WatchDog_Sleep/04·06 |
| [06_Biosignal_Sampler_c](06_Biosignal_Sampler_c) | 고정 fs 샘플링, 이진 프레임, 교체형 분석 알고리즘(심박 추출 등) | 생체신호 계측·실시간 분석 (연구용) | 03_ADC/04, 08_Clock_System/10 |
| [07_PWM_Stimulator_c](07_PWM_Stimulator_c) | 가변 주파수·듀티 PWM, CLI 제어 | PEMF·LED 자극 출력 (연구용) | 06_Timers_RTC/05·15 |
| [08_Pulse_Timing_Capture_c](08_Pulse_Timing_Capture_c) | 입력 캡처로 펄스 간격·폭 측정 | 트리거·동기 신호 타이밍 측정 (연구용) | 06_Timers_RTC/06·07·16 |
| [09_BLE_Biosignal_Stream_c](09_BLE_Biosignal_Stream_c) | 06 + Feather nRF52840 BLE 중계, PC·스마트폰 수신 | 무선 실시간 생체신호 전송 (연구용) | 06 템플릿, 02_USART/04 |

01~03은 검토를 마쳤고, 04~09는 검토 전(`_c`)이다. PlatformIO 빌드와 PC에서 할 수 있는 시험(계산, 모의 신호, 파서 시험)만 확인했고 실보드에서는 확인하지 않았다. 각 README의 "확인 못함" 항목을 본다.

## 어떤 템플릿에서 시작하나

1. 무엇을 만들든 **01**의 구조(작업 함수 + 작업 표, 루프 끝 워치독)를 먼저 이해한다. 02~09는 모두 이 구조 위에 기능을 얹었다.
2. 사람이 조작하는 장치(버튼·모드)는 **04**, PC와 대화하는 장치는 **02**, 신호를 기록하는 장치는 **03**에서 시작한다.
3. 생체신호 연구에는 **06**(수집·분석), **07**(자극 출력), **08**(타이밍 측정)을 조합하고, 무선이 필요하면 **09**로 간다.

## 템플릿을 복사해 쓰는 법

1. 폴더를 통째로 복사하고 이름을 바꾼다.
2. `.ioc` 파일 이름과, 그 안의 `ProjectManager.ProjectName`·`ProjectManager.ProjectFileName`을 새 이름으로 맞춘다.
3. `.ioc`는 CubeMX 없이 직접 편집한 것이므로 처음 한 번은 CubeMX에서 열어 Generate 해 확인한다.
4. VS Code + PlatformIO로 폴더를 열고 Build / Upload 한다. 터미널은 115200 8N1(ST-Link 가상 COM, USART2).

## 공통 구조

```
<템플릿>/
  <이름>.ioc                 CubeMX 설정
  platformio.ini             framework = stm32cube, board = nucleo_f103rb
  Core/Src/main.c            CubeMX 생성 + USER CODE 영역에 작업 함수·작업 표
  Core/Src/app_*.c           CubeMX가 만들지 않는 사용자 모듈 (스케줄러, CLI 등)
  README.md                  요약
  <이름> 예제설명.html        자세한 설명 (동적 요소가 있어 HTML 그대로 둔다)
```

## 하드웨어

- 기준 보드는 Nucleo-F103RB이다. 01~08은 보드만으로 또는 간단한 배선으로 동작한다.
- 09는 [AD2_extension 실드 v1.0(Rev B)](https://github.com/sckim/KiCAD/tree/main/80_Applications/AD2_extension/v1.0)(KiCAD 저장소)에 Nucleo와 Adafruit Feather nRF52840 Express를 함께 꽂는 것을 전제로 한다(JP1·JP2 2-3, JP3·JP4·JP5 개방의 코프로세서 모드).
- Proteus는 STM32F103C8(48핀) 모델을 쓰므로 PC 포트 핀, PWR(저전력), BKP, BLE는 시뮬레이션할 수 없다. 템플릿별 제약은 각 README에 있다.
