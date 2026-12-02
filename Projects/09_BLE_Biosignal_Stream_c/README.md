# 09_BLE_Biosignal_Stream_c

> 계층: STM32는 **HAL**(06 템플릿 기반), Feather는 **Arduino + Adafruit Bluefruit nRF52** — 검토 전 (두 펌웨어 PlatformIO 빌드, PC 수신기 모의 시험, 스마트폰 페이지 모의 시험만 확인. 실제 BLE 연결과 실보드는 확인 못함)

> `stm32/`은 CubeMX(`BLE_Biosignal_Stream.ioc`) 생성 코드 기반이다. 사용자 코드는 `/* USER CODE BEGIN ... */` 영역 안과 CubeMX가 만들지 않는 `app_*`·`proc_*`·`src_synth`(.c/.h)에만 있다. `.ioc`는 06 템플릿에 USART1(PA9/PA10, 인터럽트), PC7(풀다운 입력), PD2(`GPIO_MODE_OUTPUT_OD`, 초기 High)를 더해 직접 편집했으므로 CubeMX에서 열어 이 세 가지와 Generate 결과를 확인할 것.

예제설명: [BLE_Biosignal_Stream 예제설명.html](BLE_Biosignal_Stream%20예제설명.html)

06 샘플러가 만든 이진 프레임을 **Adafruit Feather nRF52840 Express**가 BLE(Nordic UART Service, NUS)로 PC와 스마트폰에 실시간으로 보낸다. PC·스마트폰에서 보낸 셸 명령(`start`, `algo hr_ecg`, `set src 1` 등)은 거꾸로 STM32에 전달된다. Nucleo-F103RB에는 BLE가 없으므로, 두 보드를 [AD2_extension 실드 v1.0](https://github.com/sckim/KiCAD/tree/main/80_Applications/AD2_extension/v1.0)에 함께 꽂아 UART로 잇는다.

## 폴더

| 폴더 | 내용 | 빌드·실행 |
|---|---|---|
| `stm32/` | 06 + USART1 링크(`app_link.c`), 프레임 출력 대상 선택, BLE 상태(PC7), Feather 리셋(PD2) | PlatformIO, `pio run -t upload` |
| `nrf52840/` | Feather 중계 펌웨어: Serial1 프레임 → CRC 확인 → 우선순위 큐 → BLE NUS 알림, BLE 명령 → Serial1 | PlatformIO, 보드 `adafruit_feather_nrf52840` |
| `host_pc/` | `ble_viewer.py`(bleak), 06과 같은 `frame_parser.py`·`serial_viewer.py`·`test_frame_parser.py` | Python 3 |
| `host_mobile/` | `index.html`: Web Bluetooth 수신 화면(그래프, bpm, 명령 버튼, CSV 저장) | Android Chrome 또는 데스크톱 Chrome·Edge |

## 하드웨어 설정 (실드 v1.0 코프로세서 모드)

| 점퍼 | 위치 | 뜻 |
|---|---|---|
| JP1 | 2-3 | Feather RX ← /DIO8 ← Nucleo PA9 (USART1_TX) |
| JP2 | 2-3 | Feather TX → /DIO2 → Nucleo PA10 (USART1_RX) |
| JP3 | 2-3 | Feather RESET ← Nucleo PD2 (CN7.4, 오픈 드레인) |
| JP4, JP5 | 개방 | Feather는 자체 USB 전원, 실드와는 GND만 공유 |

| 실드 넷 | Nucleo | Feather | 용도 |
|---|---|---|---|
| /A0, /A1 | PA0, PA1 (ADC) | A0, A1 (입력으로 둔다) | 생체신호 입력. AD2 W1/W2를 J4/J3로 넣어 시험 |
| /DIO8 → JP1 | PA9 USART1_TX | RX (D1 = P0.24) | 프레임 STM32 → Feather |
| /DIO2 ← JP2 | PA10 USART1_RX | TX (D0 = P0.25) | 명령 Feather → STM32 |
| /DIO9 | PC7 입력(풀다운) | D9 = P0.26 출력 | BLE 연결·구독 상태 (High = 준비됨) |
| FTH_NRST_CTL ← JP3 | PD2 오픈 드레인 | RESET | `ble_reset`으로 Feather 리셋 |
| /DIO0, /DIO1 | PA3, PA2 (ST-Link 가상 COM) | (JP1/JP2로 분리) | STM32 셸과 printf |

핀 근거: 실드는 v1.0 회로도 넷리스트(kicad-cli 10.0)와 실드 README, Nucleo는 UM1724 Rev 17 p31, Feather는 Arduino 코어 `variants/feather_nrf52840_express/variant.cpp`이다.

### 반드시 지킬 것

- **두 보드의 전원을 함께 켜고 끈다.** 코프로세서 모드에서 Feather는 자체 USB 전원이다. 한쪽만 켜지면 신호선(UART, A0–A5, SPI, I2C)과 리셋선을 통해 꺼진 보드로 전류가 흐른다(역급전). 실드 README의 주의 사항이다.
- **Feather 펌웨어는 Nucleo와 직결된 핀을 건드리지 않는다.** A0–A5, SCK/MOSI/MISO, SDA/SCL, D5, D6, D10–D13, D2는 입력(리셋 상태) 그대로 둔다. 특히 **D2(P0.10, NFC2)**는 실드에서 /DIO2, 즉 Feather TX와 같은 선에 붙어 있다(넷리스트에서 MS1.16, 심볼상 NC). 출력으로 쓰면 TX와 부딪친다. Adafruit 안내서는 이 보드가 NFC 핀을 GPIO 모드로 설정한 채 출하된다고 적는다.
- **PD2는 오픈 드레인, 평상시 High-Z.** 리셋할 때만 Low이다. Nucleo가 리셋되거나 업로드되는 동안 PD2는 입력이라 Feather는 리셋되지 않는다(실드 README).
- 키패드 J2는 A0와 겹치므로 쓰지 않는다. 이 구성은 Proteus·Wokwi로 시뮬레이션할 수 없다(BLE, 두 보드).

## 데이터 흐름

```
A0/A1 → (06 샘플러: TIM3 → ADC → DMA → 분석) → 프레임 A5 5A|type|seq|len|payload|CRC
      → USART1 115200 → Feather Serial1 (링 버퍼 1024 B) → CRC 확인 → 우선순위 큐 8 KB
      → bleuart.write() → NUS 알림 (MTU − 3 바이트씩) → PC(bleak) / 스마트폰(Web Bluetooth)
명령: PC·폰 → NUS RX 쓰기 → Feather → Serial1 TX → STM32 USART1 → cli_exec_line() (06 셸과 같은 파서)
```

- **out 변수(STM32)**: 0 = 텍스트(USART2), 1 = 프레임을 USART2로(06 `serial_viewer.py`로 유선 확인), 2 = 프레임을 USART1 → BLE(기본).
- **연결 순간 META 재전송**: Feather가 연결되고 알림 구독이 되면 D9를 High로 올리고, STM32는 PC7의 상승을 보고 META 프레임을 다시 보낸다. 늦게 연결한 수신기도 fs와 알고리즘 이름을 안다.
- **명령 응답**: BLE로 보낸 명령의 응답 텍스트는 STM32의 USART2(ST-Link 가상 COM)로 나간다. BLE 쪽에서는 RESULT·META 프레임으로 결과를 본다.

## BLE 처리량과 우선순위

| 항목 | 값과 근거 |
|---|---|
| 필요 대역 | 250 Hz 2채널: RAW 142 B + RESULT 30 B / 128 ms ≈ 1.34 kB/s (06 계산) |
| Feather 설정 | `configPrphBandwidth(BANDWIDTH_MAX)` = MTU 247, 이벤트 길이 100, HVN 큐 3 (라이브러리 `bluefruit.cpp`). 연결 간격 요청 7.5–15 ms, 연결 뒤 PHY·데이터 길이·MTU 247 요청 (Adafruit `throughput` 예제와 같다) |
| 실제 값 | MTU·연결 간격·PHY는 중앙 장치(PC·폰)가 정한다. Feather USB 시리얼의 `mtu`로 확인한다. MTU가 23이면 프레임 하나가 20 B씩 8번에 나뉜다 |
| `notify` 동작 | 알림 버퍼를 못 얻으면 최대 100 ms 기다린 뒤 실패한다(`BLE_GENERIC_TIMEOUT`). 실패한 프레임은 큐에 남겨 다시 보낸다 |
| 버퍼 | 코어의 UART 링 버퍼 기본 64 B를 `-DSERIAL_BUFFER_SIZE=1024`로 키웠다. 115200 bps에서 약 89 ms를 버틴다 |
| 우선순위 | 큐 남은 자리가 2 KB보다 작으면 RAW를 버리고(`rawdrop`), RESULT·EVENT·META는 남긴다. 심박수와 R 사건은 원시 파형보다 중요하기 때문이다 |
| 실측 처리량 | 확인 못함 |

## 시작하기

1. 실드 점퍼를 코프로세서 모드로 둔다(위 표). Nucleo와 Feather를 꽂는다.
2. `stm32/`: `pio run -t upload`. 터미널(115200, ST-Link COM)에서 `ble`로 링크 상태를 본다.
3. `nrf52840/`: Feather를 USB로 연결하고 `pio run -t upload`(nrfutil). `pio device monitor`에 2 s마다 `[relay] ...` 상태가 나온다.
4. 두 보드 전원을 함께 켠다.
5. PC: `pip install -r host_pc/requirements.txt`, `python host_pc/ble_viewer.py --synth`. 또는 스마트폰: `host_mobile/index.html`을 HTTPS로 열고 "BLE 연결".

### 스마트폰 페이지를 여는 법

Web Bluetooth는 보안 출처(HTTPS 또는 localhost)에서만 동작한다. 휴대폰에서 `file://`로 열면 동작하지 않을 수 있다.
- PC에서 시험: 저장소 폴더에서 `python -m http.server`를 실행하고 PC의 Chrome으로 `http://localhost:8000/Projects/09_BLE_Biosignal_Stream_c/host_mobile/` (localhost는 보안 출처).
- 휴대폰: HTTPS로 올린 주소(예: GitHub Pages)로 연다. 공개 게시 여부는 저장소 관리자가 정한다.
- iOS Safari는 Web Bluetooth를 지원하지 않는다. nRF Connect 같은 앱으로 NUS 알림을 받아 볼 수는 있다(이진 데이터라 그래프는 없다).
- 하드웨어 없이 화면만 보려면 "모의 데이터" 버튼을 누른다.

## 확인한 것과 못 한 것

| 항목 | 상태 |
|---|---|
| `stm32/` PlatformIO 빌드 | 경고 없이 성공 (RAM 6,228 B, Flash 26,232 B) |
| `nrf52840/` PlatformIO 빌드 | 성공 (RAM 27,048 B / 248,832 B, Flash 127,088 B / 815,104 B) |
| `host_pc/test_frame_parser.py` | 전부 통과 |
| `host_pc/ble_viewer.py --demo` | 프레임을 20 B 조각으로 잘라 넣어 재조립, CRC 오류·손실 0 (PNG 저장으로 확인) |
| `host_mobile/index.html` 모의 데이터 | 브라우저에서 파형·bpm·통계 표시, 360 px·다크 모드 확인 |
| bleak 실제 연결 | 확인 못함 (이 PC에 bleak 미설치, 하드웨어 없음) |
| BLE 실제 연결·처리량, 실드 실보드 | 확인 못함 |

## 설계상 한계

- 명령 응답이 BLE로 돌아오지 않는다. 필요하면 TEXT 프레임 형식을 더해 `cli` 출력을 프레임으로 감싼다.
- Feather 큐는 연결되지 않은 동안 비운다. 연결 전 데이터는 남지 않는다.
- **Rev A(v0.9) 실드**에는 JP1–JP5가 없어 Feather TX/RX가 /DIO0·/DIO1(PA3/PA2, ST-Link 가상 COM)에 붙는다. 그 실드로 시험하려면 STM32의 USART3_TX(PB10 = D6) → /DIO6 → Feather D6(P0.07)으로 단방향 링크를 만들고 Feather에서 `Serial1.setPins(6, ...)`로 RX 핀을 바꾼다(코어 `Uart::setPins` 있음). 명령 경로는 없어진다. 시험하지 않았다.
- 자세한 설계 근거와 계산은 예제설명을 본다.

## 관련

06 템플릿(`../06_Biosignal_Sampler_c`, 프레임·분석·PC 뷰어의 원본), `Examples/02_USART/08_USART_printf_Dual`(USART1), 실드 저장소 README(코프로세서 모드 규칙).
