#include <Wire.h>
#include <NimBLEDevice.h>

// Pengaturan koneksi kabel I2C dari ESP32 #1
#define I2C_ADDR 0x42
#define I2C_FREQ 400000
#define SDA_PIN 21
#define SCL_PIN 22

// Ukuran paket, kapasitas antrean RAM, dan pengaturan kecepatan Bluetooth
#define PKT_SIZE 244
#define BLE_QUEUE_CAP 64
#define ACK_QUEUE_CAP 256
#define BLE_ACK_WINDOW 8   // Boleh kirim maksimal 8 kali tanpa harus berhenti menunggu tiap balasan
#define BLE_COALESCE_MS 10 // Tunggu sebentar agar 2 paket I2C bergabung jadi 1 kiriman penuh

// Nama & identitas Bluetooth (ubah ke "ESP32_IMG_BRIDGE_A" untuk board A, "_B" untuk board B)
#define DEVICE_NAME  "ESP32_IMG_BRIDGE_A"
#define SERVICE_UUID "12345678-1234-5678-1234-56789abcdef0"
#define TX_CHAR_UUID "12345678-1234-5678-1234-56789abcdef1"
#define RX_CHAR_UUID "12345678-1234-5678-1234-56789abcdef2"

// Antrean melingkar untuk paket gambar (I2C -> Bluetooth)
uint8_t bleQueue[BLE_QUEUE_CAP][PKT_SIZE];
volatile int bleHead = 0, bleTail = 0, bleCount = 0;

// Antrean melingkar untuk sinyal balasan (Bluetooth -> I2C)
uint8_t ackQueue[ACK_QUEUE_CAP][4];
volatile int ackHead = 0, ackTail = 0, ackCount = 0;

NimBLECharacteristic *pTxChar = nullptr;
volatile bool deviceConnected = false;
volatile bool bleSessionReset = true;
volatile uint32_t ackBleCount = 0;
volatile uint16_t currentMtu = 23;
portMUX_TYPE qMux = portMUX_INITIALIZER_UNLOCKED; // Pengaman antrean agar tidak bentrok antar tugas

// Menghitung kode cek keutuhan paket (CRC-8)
uint8_t crc8_maxim(const uint8_t *data, size_t len) {
  uint8_t crc = 0;
  for (size_t i = 0; i < len; i++) {
    uint8_t cur = data[i];
    for (int b = 0; b < 8; b++) {
      uint8_t mix = (crc ^ cur) & 1;
      crc >>= 1;
      if (mix) crc ^= 0x8C;
      cur >>= 1;
    }
  }
  return crc;
}

// Menaruh sinyal balasan 4 byte ke antrean untuk diambil ESP32 #1
void pushAck(const uint8_t *sig) {
  portENTER_CRITICAL(&qMux);
  if (ackCount < ACK_QUEUE_CAP) {
    memcpy(ackQueue[ackTail], sig, 4);
    ackTail = (ackTail + 1) % ACK_QUEUE_CAP;
    ackCount++;
  }
  portEXIT_CRITICAL(&qMux);
}

// Menangani setiap kiriman atau permintaan baca dari ESP32 #1 lewat kabel I2C
void onI2CReceive(int len) {
  // Pesan 1 byte adalah perintah kontrol dari ESP32 #1
  if (len == 1) {
    uint8_t cmd = Wire.read();
    if (cmd == 0x01) {
      // Siapkan maksimal 16 sinyal balasan (64 byte); sisa slot dikosongkan dengan 0x00
      uint8_t resp[64] = {0};
      portENTER_CRITICAL_ISR(&qMux);
      for (int i = 0; i < 16 && ackCount > 0; i++) {
        memcpy(&resp[i * 4], ackQueue[ackHead], 4);
        ackHead = (ackHead + 1) % ACK_QUEUE_CAP;
        ackCount--;
      }
      portEXIT_CRITICAL_ISR(&qMux);
      Wire.slaveWrite(resp, 64);
    } else if (cmd == 0x02) {
      // Siap (0x67) hanya bila Bluetooth sudah tersambung dan ukuran paket >= 247 byte
      bool ready = deviceConnected && (currentMtu >= PKT_SIZE + 3);
      uint8_t readyResp[4] = {(uint8_t)(ready ? 0x67 : 0x00), 0x00, 0x00, 0x00};
      Wire.slaveWrite(readyResp, 4);
    }
    return;
  }

  // Pesan 244 byte adalah 1 amplop paket gambar utuh dari ESP32 #1
  if (len == PKT_SIZE) {
    uint8_t pkt[PKT_SIZE];
    for (int i = 0; i < PKT_SIZE; i++) pkt[i] = Wire.read();

    // Default balasan NACK I2C (0x11) jika data rusak atau antrean penuh
    uint8_t ack[4] = {0x11, pkt[0], pkt[1], 0x01};
    if (crc8_maxim(pkt, PKT_SIZE - 1) == pkt[PKT_SIZE - 1]) {
      portENTER_CRITICAL_ISR(&qMux);
      if (bleCount < BLE_QUEUE_CAP) {
        memcpy(bleQueue[bleTail], pkt, PKT_SIZE);
        bleTail = (bleTail + 1) % BLE_QUEUE_CAP;
        bleCount++;
        ack[0] = 0x10;
        ack[3] = 0x00;
      }
      portEXIT_CRITICAL_ISR(&qMux);
    }
    Wire.slaveWrite(ack, 4);
    return;
  }

  while (Wire.available()) Wire.read();
}

// Menangani status sambung-putus Bluetooth dan negosiasi ukuran/kecepatan koneksi
class ServerCallbacks : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer *pServer, NimBLEConnInfo &connInfo) override {
    deviceConnected = true;
    bleSessionReset = true;
    currentMtu = connInfo.getMTU();
    // Minta interval komunikasi rapat (7.5-12.5 ms) agar pengiriman cepat
    pServer->updateConnParams(connInfo.getConnHandle(), 6, 10, 0, 400);
    Serial.printf("BLE Laptop 2 terhubung (MTU=%u)!\n", currentMtu);
  }
  void onMTUChange(uint16_t MTU, NimBLEConnInfo &connInfo) override {
    currentMtu = MTU;
    Serial.printf("MTU diperbarui: %u\n", currentMtu);
  }
  void onDisconnect(NimBLEServer *pServer, NimBLEConnInfo &connInfo, int reason) override {
    deviceConnected = false;
    bleSessionReset = true;
    currentMtu = 23;
    Serial.println("BLE terputus, advertising lagi...");
    NimBLEDevice::startAdvertising();
  }
};

// Menerima sinyal balasan dari Laptop 2 lewat Bluetooth
class RxCallbacks : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic *pChar, NimBLEConnInfo &connInfo) override {
    std::string val = pChar->getValue();
    size_t len = val.length();
    // Kode 0x12 menandakan Laptop 2 sudah menerima pancaran BLE
    if (len >= 4 && (uint8_t)val[0] == 0x12) {
      portENTER_CRITICAL(&qMux);
      ackBleCount++;
      portEXIT_CRITICAL(&qMux);
      return;
    }
    // Selain 0x12 adalah deretan ACK/NACK akhir (kelipatan 4 byte) untuk ESP32 #1
    for (size_t i = 0; i + 4 <= len; i += 4) {
      pushAck((const uint8_t *)val.data() + i);
    }
  }
};

void setup() {
  Serial.begin(115200);
  Wire.setBufferSize(512);
  Wire.onReceive(onI2CReceive);
  Wire.begin((uint8_t)I2C_ADDR, SDA_PIN, SCL_PIN, I2C_FREQ);

  NimBLEDevice::init(DEVICE_NAME);
  NimBLEDevice::setMTU(517);

  NimBLEServer *pServer = NimBLEDevice::createServer();
  pServer->setCallbacks(new ServerCallbacks());
  NimBLEService *pService = pServer->createService(SERVICE_UUID);

  pTxChar = pService->createCharacteristic(TX_CHAR_UUID, NIMBLE_PROPERTY::NOTIFY);
  NimBLECharacteristic *pRxChar = pService->createCharacteristic(
    RX_CHAR_UUID,
    NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR
  );
  pRxChar->setCallbacks(new RxCallbacks());

  pService->start();
  NimBLEAdvertising *pAdv = NimBLEDevice::getAdvertising();
  pAdv->addServiceUUID(SERVICE_UUID);
  pAdv->setName(DEVICE_NAME);
  pAdv->enableScanResponse(true);
  pAdv->start();
  Serial.println("ESP32 #2 NimBLE+I2C siap!");
}

void loop() {
  static uint32_t txSeq = 0;
  static uint32_t ackFloor = 0;

  if (!deviceConnected) {
    delay(50);
    return;
  }

  // Bersihkan hitungan window setiap kali Bluetooth baru tersambung
  if (bleSessionReset) {
    portENTER_CRITICAL(&qMux);
    ackBleCount = 0;
    bleSessionReset = false;
    portEXIT_CRITICAL(&qMux);
    txSeq = 0;
    ackFloor = 0;
  }

  // Tentukan kapasitas maksimal paket per pancaran sesuai MTU (maks 2 paket = 488 byte)
  int maxPkts = (currentMtu >= PKT_SIZE + 3) ? ((currentMtu - 3) / PKT_SIZE) : 1;
  if (maxPkts > 2) maxPkts = 2;

  // Tunggu sebentar jika baru ada 1 paket biasa agar bisa digabung dengan paket berikutnya (488B penuh)
  if (maxPkts >= 2) {
    bool waitSecond = false;
    portENTER_CRITICAL(&qMux);
    if (bleCount == 1) {
      bool isStartPkt = (bleQueue[bleHead][0] == 0xFF && bleQueue[bleHead][1] == 0xFF);
      waitSecond = !isStartPkt;
    }
    portEXIT_CRITICAL(&qMux);
    if (waitSecond) {
      unsigned long tCoal0 = millis();
      while (deviceConnected && bleCount == 1 && (millis() - tCoal0 < BLE_COALESCE_MS)) {
        delay(1);
      }
    }
  }

  int sendPkts = 0;
  uint8_t txBuf[2 * PKT_SIZE];
  portENTER_CRITICAL(&qMux);
  while (sendPkts < maxPkts && bleCount > 0) {
    memcpy(&txBuf[sendPkts * PKT_SIZE], bleQueue[bleHead], PKT_SIZE);
    bleHead = (bleHead + 1) % BLE_QUEUE_CAP;
    bleCount--;
    sendPkts++;
  }
  portEXIT_CRITICAL(&qMux);

  if (sendPkts == 0) {
    delay(1);
    return;
  }

  // Rem sejenak hanya bila jumlah pancaran yang belum dibalas mencapai batas window (8)
  if (txSeq - ackFloor >= BLE_ACK_WINDOW) {
    portENTER_CRITICAL(&qMux);
    uint32_t curAck = ackBleCount;
    portEXIT_CRITICAL(&qMux);
    if (curAck > ackFloor) ackFloor = curAck;
    if (txSeq - ackFloor >= BLE_ACK_WINDOW) {
      unsigned long start = millis();
      while (deviceConnected && (millis() - start < 500)) {
        portENTER_CRITICAL(&qMux);
        curAck = ackBleCount;
        portEXIT_CRITICAL(&qMux);
        if (curAck > ackFloor) {
          ackFloor = curAck;
          if (txSeq - ackFloor < BLE_ACK_WINDOW) break;
        }
        delay(1);
      }
      // Jika timeout 500ms, bebaskan 1 slot agar pengiriman tidak macet permanen
      if ((txSeq - ackFloor >= BLE_ACK_WINDOW) && deviceConnected) {
        ackFloor = txSeq - (BLE_ACK_WINDOW - 1);
      }
    }
  }

  pTxChar->setValue(txBuf, sendPkts * PKT_SIZE);
  while (deviceConnected && !pTxChar->notify()) {
    delay(2);
  }
  txSeq++;
}
