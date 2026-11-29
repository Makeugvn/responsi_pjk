#include <Wire.h>

// Pengaturan kecepatan komunikasi kabel USB (UART) dan kabel antar-ESP32 (I2C)
#define BAUD_RATE 500000
#define I2C_ADDR 0x42
#define I2C_FREQ 400000
#define SDA_PIN 21
#define SCL_PIN 22

// Ukuran 1 amplop paket (244 byte) dan tampungan 1 gelombang (maksimal 32 paket)
#define PKT_SIZE 244
#define MAX_WAVE_PKTS 32
#define WAVE_BUF_SIZE (MAX_WAVE_PKTS * PKT_SIZE) // 7808 byte

// Kode perintah I2C dan sinyal status 4 byte
#define CMD_POLL_ACK 0x01    // Minta daftar tanda terima (ACK/NACK) dari ESP32 #2
#define CMD_CHECK_READY 0x02 // Tanya apakah Bluetooth di ESP32 #2 sudah siap
#define MSG_ACK_I2C 0x10     // Tanda 1 paket diterima utuh oleh ESP32 #2 lewat I2C
#define MSG_READY 0x67       // Tanda Bluetooth siap mengirim

// Penampung sementara seluruh paket dalam 1 gelombang sebelum dikirim ke I2C
uint8_t waveBuffer[WAVE_BUF_SIZE];

// Mengambil hingga 16 sinyal balasan (64 byte) dari ESP32 #2 lalu meneruskannya ke Laptop 1
void pollAcksAndForward() {
  Wire.beginTransmission(I2C_ADDR);
  Wire.write(CMD_POLL_ACK);
  if (Wire.endTransmission() != 0) return;

  delayMicroseconds(500);
  if (Wire.requestFrom(I2C_ADDR, 64) != 64) return;

  for (int i = 0; i < 64; i += 4) {
    uint8_t sig[4];
    for (int k = 0; k < 4; k++) sig[k] = Wire.read();
    // Slot kosong dari slave bernilai 0x00 atau 0xFF, hanya teruskan sinyal valid
    if (sig[0] != 0x00 && sig[0] != 0xFF) {
      Serial.write(sig, 4);
    }
  }
}

void setup() {
  // Perbesar ruang tunggu RX USB (>2x ukuran gelombang) agar tidak perlu pin CTS
  Serial.setRxBufferSize(16384);
  Serial.begin(BAUD_RATE);
  Serial.setTimeout(2000);

  // Perbesar ruang tampung I2C agar paket 244 byte bisa dikirim utuh sekaligus
  Wire.setBufferSize(512);
  Wire.begin(SDA_PIN, SCL_PIN, I2C_FREQ);

  // Terus tanyakan status ESP32 #2 sampai Bluetooth tersambung dan siap (READY)
  while (true) {
    Wire.beginTransmission(I2C_ADDR);
    Wire.write(CMD_CHECK_READY);
    if (Wire.endTransmission() == 0) {
      delayMicroseconds(500);
      if (Wire.requestFrom(I2C_ADDR, 4) == 4) {
        uint8_t sig[4];
        for (int i = 0; i < 4; i++) sig[i] = Wire.read();
        if (sig[0] == MSG_READY) {
          Serial.write(sig, 4);
          break;
        }
      }
    }
    delay(100);
  }
}

void loop() {
  // Jika belum ada gelombang baru dari Laptop 1, cek apakah masih ada balasan ACK tertinggal
  if (Serial.available() < 1) {
    pollAcksAndForward();
    delay(5);
    return;
  }

  // Byte pertama adalah jumlah paket dalam gelombang ini (1..32)
  uint8_t count = (uint8_t)Serial.read();
  if (count == 0 || count > MAX_WAVE_PKTS) return;

  size_t totalBytes = (size_t)count * PKT_SIZE;
  size_t got = Serial.readBytes(waveBuffer, totalBytes);
  if (got != totalBytes) return;

  // Kirim setiap paket satu per satu lewat I2C; ulangi di tempat bila gagal atau nomor urut salah
  for (uint8_t i = 0; i < count; i++) {
    uint8_t *pkt = waveBuffer + (i * PKT_SIZE);
    while (true) {
      Wire.beginTransmission(I2C_ADDR);
      Wire.write(pkt, PKT_SIZE);
      if (Wire.endTransmission() != 0) {
        delay(2);
        continue;
      }

      delayMicroseconds(500);
      if (Wire.requestFrom(I2C_ADDR, 4) == 4) {
        uint8_t ack[4];
        for (int j = 0; j < 4; j++) ack[j] = Wire.read();
        if (ack[0] == MSG_ACK_I2C && ack[1] == pkt[0] && ack[2] == pkt[1]) {
          break;
        }
      }
      delay(2);
    }
  }

  // Ambil antrean tanda terima akhir dari ESP32 #2 hingga semua paket terkonfirmasi (maks 3 detik)
  int forwarded = 0;
  unsigned long start = millis();
  while (forwarded < count && (millis() - start < 3000)) {
    Wire.beginTransmission(I2C_ADDR);
    Wire.write(CMD_POLL_ACK);
    if (Wire.endTransmission() == 0) {
      delayMicroseconds(500);
      if (Wire.requestFrom(I2C_ADDR, 64) == 64) {
        for (int i = 0; i < 64; i += 4) {
          uint8_t sig[4];
          for (int k = 0; k < 4; k++) sig[k] = Wire.read();
          if (sig[0] != 0x00 && sig[0] != 0xFF) {
            Serial.write(sig, 4);
            forwarded++;
          }
        }
      }
    }
    if (Serial.available() > 0) break;
    delay(3);
  }
}
