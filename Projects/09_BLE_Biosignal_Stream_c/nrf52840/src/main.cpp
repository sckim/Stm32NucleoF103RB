/**
 * 09 / nrf52840 — Adafruit Feather nRF52840 Express: STM32 프레임을 BLE(Nordic UART Service)로 중계
 *
 * 연결 (AD2_extension 실드 v1.0, 코프로세서 모드: JP1·JP2·JP3 2-3, JP4·JP5 개방)
 *   Serial1 RX (D1 = P0.24) <- 실드 JP1 <- /DIO8 <- Nucleo PA9 (USART1_TX)   : 이진 프레임
 *   Serial1 TX (D0 = P0.25) -> 실드 JP2 -> /DIO2 -> Nucleo PA10 (USART1_RX)  : BLE로 받은 셸 명령
 *   D9 (P0.26)              -> /DIO9 -> Nucleo PC7                          : BLE 연결 상태 (High = 연결 + 알림 구독)
 *   RESET                   <- 실드 JP3 <- Nucleo PD2 (오픈 드레인)            : Nucleo가 Feather를 리셋할 수 있다
 *   (핀 번호: 코어 variants/feather_nrf52840_express/variant.cpp)
 *
 * 하지 않는 것 (실드에서 Nucleo 핀과 직결된 Feather 핀)
 *   A0–A5, SCK/MOSI/MISO, SDA/SCL, D5, D6, D10–D13, D2는 건드리지 않는다(리셋 상태 = 입력, 연결 끊김).
 *   특히 D2(P0.10, NFC2)는 실드에서 /DIO2(= Nucleo PA10, Feather TX와 같은 선)에 붙어 있다. 출력으로 쓰면 TX와 부딪친다.
 *   Adafruit 안내서는 이 보드가 NFC 핀을 GPIO 모드로 설정한 채 출하된다고 적는다(UICR).
 *
 * 동작
 *   1) Serial1에서 프레임(A5 5A | type | seq | len | payload | CRC-16)을 찾아 CRC를 확인한다. 틀리면 버린다.
 *   2) 맞는 프레임을 큐(8 KB)에 넣는다. 큐가 차 가면 RAW부터 버리고(RESULT·EVENT·META는 남긴다) 버린 수를 센다.
 *   3) BLE가 연결되어 알림을 구독 중이면 큐 앞에서 프레임을 하나씩 bleuart.write()로 보낸다.
 *      연결되어 있지 않으면 큐를 비운다(STM32가 연결 순간 META를 다시 보낸다).
 *   4) BLE로 받은 바이트는 그대로 Serial1로 넘긴다(STM32 셸이 줄 단위로 실행).
 *   5) USB Serial에 2 s마다 상태를 찍는다.
 *
 * 처리량: Bluefruit.configPrphBandwidth(BANDWIDTH_MAX)는 라이브러리 소스에서 MTU 247, 이벤트 길이 100, HVN 큐 3이다.
 *   실제 MTU·연결 간격·PHY는 중앙 장치(PC·스마트폰)가 정하므로 화면의 mtu 값으로 확인한다. 실측 처리량은 확인 못함.
 */
#include <Arduino.h>
#include <bluefruit.h>

static const int PIN_CONN = 9;              // -> Nucleo PC7
static BLEUart bleuart;
// 장치 정보 서비스(BLEDis)는 쓰지 않는다: 이 코어 버전(PlatformIO framework-arduinoadafruitnrf52 1.10601)에서는
// BLEDis가 부르는 getMcuUniqueID()가 선언만 있고 정의가 없어 링크 오류가 난다.

// ---------------------------------------------------------------- 프레임 수신 (Serial1)
static uint16_t crc16_ccitt(uint16_t crc, const uint8_t *p, size_t n)
{
  while (n--)
  {
    crc ^= (uint16_t)(*p++) << 8;
    for (int b = 0; b < 8; b++) crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
  }
  return crc;
}

static const uint16_t MAX_FRAME = 6 + 1024 + 2;
static uint8_t  fbuf[MAX_FRAME];
static uint16_t flen, fneed;

// ---------------------------------------------------------------- 프레임 큐 (길이 2 B + 프레임)
static const uint32_t QSIZE = 8192, RAW_RESERVE = 2048;   // 남은 자리가 RESERVE보다 작으면 RAW를 버린다
static uint8_t  q[QSIZE];
static uint32_t qh, qt;                                     // loop() 하나만 쓰므로 잠금이 없다
static uint32_t st_in, st_out, st_crc, st_rawdrop, st_drop, st_txfail, st_bytes_out;

static uint32_t q_used(void) { return (qh - qt + QSIZE) % QSIZE; }
static uint32_t q_free(void) { return QSIZE - 1 - q_used(); }
static void q_put(uint8_t b) { q[qh] = b; qh = (qh + 1) % QSIZE; }
static uint8_t q_at(uint32_t i) { return q[(qt + i) % QSIZE]; }

static void enqueue(const uint8_t *f, uint16_t n)
{
  uint8_t type = f[2];
  uint32_t fr = q_free();
  if (type == 0x01 && fr < RAW_RESERVE + n + 2) { st_rawdrop++; return; }   // RAW는 자리가 넉넉할 때만
  if (fr < (uint32_t)n + 2) { st_drop++; return; }
  q_put(n & 0xFF); q_put(n >> 8);
  for (uint16_t i = 0; i < n; i++) q_put(f[i]);
}

static void parse_byte(uint8_t c)
{
  if (flen == 0 && c != 0xA5) return;                       // 동기 1
  if (flen == 1 && c != 0x5A) { flen = (c == 0xA5); fbuf[0] = 0xA5; return; }   // 동기 2
  fbuf[flen++] = c;
  if (flen == 6)
  {
    uint16_t len = fbuf[4] | (fbuf[5] << 8);
    if (len > MAX_FRAME - 8) { flen = 0; st_crc++; return; } // 말이 안 되는 길이 = 가짜 동기
    fneed = 6 + len + 2;
  }
  if (flen >= 6 && flen == fneed)
  {
    uint16_t len = fneed - 8;
    uint16_t crc = crc16_ccitt(0xFFFF, &fbuf[2], 4 + len);
    uint16_t got = fbuf[6 + len] | (fbuf[7 + len] << 8);
    if (crc == got) { st_in++; enqueue(fbuf, fneed); }
    else st_crc++;
    flen = 0;
  }
}

// ---------------------------------------------------------------- BLE
static bool ble_ready(void)
{
  return Bluefruit.connected() && bleuart.notifyEnabled();
}

static void connect_callback(uint16_t conn_handle)
{
  BLEConnection *conn = Bluefruit.Connection(conn_handle);
  conn->requestPHY();                 // 2M PHY 요청 (중앙 장치가 받아들일 때만)
  conn->requestDataLengthUpdate();    // 데이터 길이 확장 요청
  conn->requestMtuExchange(247);      // MTU 247 요청
  delay(1000);                        // 협상이 끝날 시간 (Adafruit throughput 예제와 같은 방식)
}

static void disconnect_callback(uint16_t conn_handle, uint8_t reason)
{
  (void)conn_handle; (void)reason;
}

static void send_one(void)
{
  if (q_used() < 2) return;
  uint16_t n = q_at(0) | (q_at(1) << 8);
  static uint8_t tmp[MAX_FRAME];
  for (uint16_t i = 0; i < n; i++) tmp[i] = q_at(2 + i);
  // MTU-3씩 나눠 알림(notify). 버퍼를 못 얻으면(100 ms) 0.
  // 주의: notify()는 min(len, 특성 최대 길이)만 보내고도 len을 돌려준다. 최대 길이는 getMaxMtu(PERIPH) = 247
  // (BANDWIDTH_MAX를 begin() 전에 설정, BLEUart.cpp setMaxLen). 프레임은 247 B 이하여야 한다(06 RAW 142 B).
  size_t w = bleuart.write(tmp, n);
  if (w == n)
  {
    qt = (qt + 2 + n) % QSIZE;
    st_out++; st_bytes_out += n;
  }
  else st_txfail++;                     // 지우지 않고 다음 loop에서 다시 보낸다
}

void setup()
{
  pinMode(PIN_CONN, OUTPUT);
  digitalWrite(PIN_CONN, LOW);
  Serial.begin(115200);                 // USB 디버그 (기다리지 않는다)
  Serial1.begin(115200);                // STM32 USART1과 같은 115200 8N1

  Bluefruit.autoConnLed(true);          // 파란 LED(CONN) = 연결 상태
  Bluefruit.configPrphBandwidth(BANDWIDTH_MAX);
  Bluefruit.begin();
  Bluefruit.setName("F103-BioSignal");
  Bluefruit.Periph.setConnectCallback(connect_callback);
  Bluefruit.Periph.setDisconnectCallback(disconnect_callback);
  Bluefruit.Periph.setConnInterval(6, 12);   // 7.5–15 ms (1.25 ms 단위). 최종 값은 중앙 장치가 정한다

  bleuart.begin();

  Bluefruit.Advertising.addFlags(BLE_GAP_ADV_FLAGS_LE_ONLY_GENERAL_DISC_MODE);
  Bluefruit.Advertising.addTxPower();
  Bluefruit.Advertising.addService(bleuart);
  Bluefruit.ScanResponse.addName();
  Bluefruit.Advertising.restartOnDisconnect(true);
  Bluefruit.Advertising.setInterval(32, 244);   // 0.625 ms 단위
  Bluefruit.Advertising.setFastTimeout(30);
  Bluefruit.Advertising.start(0);
}

void loop()
{
  // 1) STM32 -> 프레임 (UART 링 1024 B가 BLE 송신 중에도 받아 둔다)
  while (Serial1.available()) parse_byte((uint8_t)Serial1.read());

  // 2) BLE 상태선, 연결이 없으면 큐 비우기
  bool ready = ble_ready();
  digitalWrite(PIN_CONN, ready ? HIGH : LOW);
  if (!ready) qt = qh;
  else send_one();

  // 3) BLE -> STM32 명령
  while (bleuart.available()) Serial1.write((uint8_t)bleuart.read());

  // 4) USB 디버그
  static uint32_t t0, last_bytes;
  if (millis() - t0 >= 2000)
  {
    t0 += 2000;
    uint16_t mtu = Bluefruit.connected() ? Bluefruit.Connection(0)->getMtu() : 0;
    Serial.printf("[relay] ble %s mtu %u | in %lu out %lu crc %lu rawdrop %lu drop %lu txfail %lu | q %lu B | %lu B/s\n",
                  ready ? "ON " : "off", mtu, st_in, st_out, st_crc, st_rawdrop, st_drop, st_txfail,
                  q_used(), (st_bytes_out - last_bytes) / 2);
    last_bytes = st_bytes_out;
  }
}
