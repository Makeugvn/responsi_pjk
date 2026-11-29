# Panduan Kerja & Standar Pengiriman Data Proyek (Dual-Lane)

Dokumen ini adalah **panduan bersama** untuk cabang **`dual-lane`** agar setiap kelompok tahu **bagian mana yang harus dikerjakan**, **bentuk data yang harus dikirim**, **urutan alur pengirimannya**, dan **format sinyal balasan (ACK/NACK)** sehingga pekerjaan semua tim bisa langsung nyambung saat digabungkan.

---

## 1. Gambaran Besar Alur Pengiriman

Kita ingin mengirim sebuah **gambar** dari **Laptop 1** ke **Laptop 3** secara **2 jalur paralel (*dual-lane*)**. Gambar dipotong-potong menjadi ratusan hingga ribuan **"amplop paket" kecil** (masing-masing **244 byte**), lalu dikirim per gelombang (**32 paket = `7808 byte`** pada gelombang normal) secara paralel melewati **Jalur A** dan **Jalur B**:

```mermaid
flowchart LR
    L1["Laptop 1\n(Sub-Tim UART)\ntransmitter.py (--ports)"] -->|"1A. USB A (UART)"| ESP1A["ESP32 #1A\n(Sub-Tim I2C)"]
    L1 -->|"1B. USB B (UART)"| ESP1B["ESP32 #1B\n(Sub-Tim I2C)"]
    ESP1A -->|"2A. I2C (0x42)"| ESP2A["ESP32 #2A\nESP32_IMG_BRIDGE_A"]
    ESP1B -->|"2B. I2C (0x42)"| ESP2B["ESP32 #2B\nESP32_IMG_BRIDGE_B"]
    ESP2A -->|"3A. BLE (NimBLE)"| L2["Laptop 2\n(Sub-Tim HTTP)\nlaptop2_ble_http.py"]
    ESP2B -->|"3B. BLE (NimBLE)"| L2
    L2 -->|"4. Wi-Fi (HTTP /batch)"| L3["Laptop 3\n(Sub-Tim HTTP)\nreceiver.py"]
```

---

## 2. Pembagian Tugas Tiap Sub-Tim

| Sub-Tim | Alat yang Dipegang | Input yang Diterima | Output yang Dikirim | Tugas Utama |
| :--- | :--- | :--- | :--- | :--- |
| **1. Sub-Tim UART** | **Laptop 1** | File gambar (`.jpg`/`.png`, < 2 MB) + Sinyal Balasan 4 byte (`READY`/`ACK`/`NACK`) dari ESP32 #1A & #1B | Header 1 byte jumlah paket (`1..32`) + potongan paket 244 byte ke **2 port USB paralel** (`500000` baud) | Memotong gambar jadi paket 244 byte (`little`-endian), menunggu `READY` kedua jalur, mengirim `0xFFFF` lewat jalur pertama, lalu membagi gelombang (`32 paket`) ke kedua jalur lewat antrean bersama (`wave_q`) dan mengirim ulang jika ada `NACK`/timeout. |
| **2. Sub-Tim I2C** | **ESP32 #1A & #1B** | Header + gelombang paket (`maks 7808 byte`) dari USB + Sinyal Balasan dari pasangan ESP32 #2 | Paket utuh ke ESP32 #2 lewat kabel I2C (`1×244 byte`) + teruskan Sinyal Balasan (`READY`/`ACK`/`NACK`) ke Laptop 1 | Memperbesar buffer RX Serial (`16384 byte` > 2× ukuran gelombang) dan buffer I2C (`512 byte`), menampung kiriman USB ke `waveBuffer[7808]`, mengirim paket **utuh 244 byte sekali jalan** via I2C ke ESP32 #2 pasangannya, lalu mengambil antrean ACK dari ESP32 #2. |
| **3. Sub-Tim BLE** | **ESP32 #2A & #2B** | Paket `1×244 byte` dari ESP32 #1 lewat I2C + Sinyal Balasan 4 byte (`ACK BLE 0x12` & `ACK/NACK Akhir 0x02/0x03`) dari Laptop 2 lewat BLE | Pancaran Bluetooth `NimBLE-Arduino` (maks **2 paket = 488 byte** menyesuaikan MTU, min `1 paket = 244 byte` pada MTU 247) ke Laptop 2 + Sinyal Balasan (`READY`/`ACK`/`NACK`) ke ESP32 #1 lewat I2C | Memperbesar buffer I2C (`512 byte`), memakai **`NimBLE-Arduino`** dengan `setMTU(517)`, interval koneksi cepat (`7,5–12,5 ms`), dan nama perangkat berbeda (`ESP32_IMG_BRIDGE_A` dan `ESP32_IMG_BRIDGE_B`), mengecek CRC-8 paket I2C, menggabungkan 2 paket (*coalescing* `10 ms`), mengirim maks **2 paket** per notify secara beruntun hingga jendela **8 notify** (`BLE_ACK_WINDOW = 8`) berbasis **`ACK BLE (0x12)`** dari Laptop 2, serta menaruh `ACK/NACK Akhir` ke antrean I2C. |
| **4. Sub-Tim HTTP** | **Laptop 2 & Laptop 3** | Pancaran Bluetooth paralel dari ESP32 #2A & #2B di Laptop 2 | Sinyal `ACK BLE (0x12)` & `ACK/NACK Akhir (0x02/0x03)` ke masing-masing ESP32 #2 via BLE + Kiriman 1 gelombang (`HTTP POST /batch`, maks **32 paket = 7808 byte**) ke Laptop 3 + File gambar utuh & preview OpenCV di Laptop 3 | **Di Laptop 2:** Menjalankan 2 worker BLE paralel (`asyncio.gather` + `scan_lock`), langsung membalas `ACK BLE (0x12)` sebelum HTTP, mengumpulkan hingga 32 paket (langsung kirim untuk `0xFFFF`, batas tunggu `350 ms` untuk gelombang tak penuh) lalu mengirim **`HTTP POST /batch`** (Keep-Alive) ke Laptop 3, dan menulis balik sinyal `0x02`/`0x03` berjeda `5 ms`. **Di Laptop 3:** Menerima `HTTP POST /batch`, mengecek CRC-8 tiap paket, menyusun gambar berdasarkan nomor `seq` (tahan urutan acak dari 2 jalur), dan menampilkan preview OpenCV (`Live Receiver Preview`). |

> [!IMPORTANT]
> **Catatan Pemasangan Kabel I2C (ESP32 #1 ↔ ESP32 #2):**
> Kedua ESP32 sama-sama bekerja di tegangan **3.3 Volt**, sehingga **tidak perlu Level Shifter** lagi. Sambungkan pin **`SDA = GPIO 21` (`21 ↔ 21`)**, **`SCL = GPIO 22` (`22 ↔ 22`)**, dan **`GND ↔ GND`** dengan kabel pendek (disarankan pasang resistor *pull-up* `2.2 kΩ – 4.7 kΩ` ke `3.3V` pada jalur SDA dan SCL agar komunikasi `400000 Hz` tetap stabil).

---

## 3. Aturan "Amplop Paket" Data Gambar (244 Byte — Wajib Sama di Semua Tim)

Semua tim memakai ukuran amplop yang sama persis, yaitu **244 byte** per paket. Dari awal sampai akhir, **satu-satunya nomor identitas paket adalah Nomor Urut di amplop 244 byte ini**:

| Bagian Amplop | Ukuran | Isi / Gunanya |
| :--- | :---: | :--- |
| **Nomor Urut** | 2 byte | Penanda urutan potongan gambar (`0x0000` s/d `0xFFFE` atau `0` s/d `65534`). Khusus nomor **`0xFFFF`** (`65535`) adalah **Paket Pembuka** (lihat rincian di bawah). |
| **Panjang Isi** | 1 byte | Memberi tahu berapa banyak isi gambar di dalam paket ini (`1` sampai `240` byte). |
| **Isi Potongan Gambar** | 240 byte | Potongan data gambar yang sebenarnya (atau info file jika ini Paket Pembuka `0xFFFF`). |
| **Kode Cek Rusak (CRC)** | 1 byte | Angka hasil hitungan otomatis untuk mengecek apakah paket ini rusak/berubah di tengah jalan. |

### Spesifik Isi Paket Pembuka (`Nomor Urut = 0xFFFF`)
Karena nomor urut berukuran 2 byte, nilai maksimalnya adalah `0xFFFF` (`65535`). Nilai ini dipesan khusus sebagai **Paket Pembuka**. Isi bagian **payload** (`byte 3..242` pada amplop 244 byte) adalah:
- **Byte isi `0..3` (4 byte, yaitu byte `3..6` amplop):** Ukuran total file gambar dalam byte (contoh: `136097` byte).
- **Byte isi `4..59` (maks 56 byte dari `transmitter.py`, yaitu byte `7..62` amplop):** Nama file gambar (contoh: `"img.jpeg"`).

### Mekanisme Pembuatan & Pengecekan Kode Cek Rusak (`CRC-8`)
1. **Dibuat di Laptop 1 (Pengirim):** Menghitung nilai `CRC-8 Maxim` dari byte ke-`0` sampai `242`, lalu menaruh hasilnya di byte ke-`243`.
2. **Dicek di Titik 1 — ESP32 #2 (Tepat setelah menerima `1×244 byte` dari I2C):**
   - Jika cocok: masukkan ke antrean BLE, balas `ACK I2C (0x10)`.
   - Jika tidak cocok: buang paket dan balas `NACK I2C (0x11, kode error 1)` agar ESP32 #1 mengirim ulang saat itu juga.
3. **Dicek di Titik 2 — Laptop 3 (Tepat setelah menerima `HTTP POST /batch`):**
   - Laptop 3 memeriksa setiap paket di dalam batch: paket yang valid **tetap disimpan**, sedangkan paket yang rusak dicatat nomor urutnya.
   - Jika semua valid: Laptop 3 membalas **`200 OK`** (`{"status": "batch_ok"}`).
   - Jika ada yang rusak: Laptop 3 membalas **`400 Error`** berisi daftar nomor urut yang gagal (`{"status": "batch_error", "failed": [5]}`). Laptop 2 membaca respon ini lalu membuatkan `NACK (0x03)` untuk nomor `5` saja dan `ACK (0x02)` untuk paket lainnya yang valid.

*(Catatan: **ESP32 #1** dan **Laptop 2** tidak perlu menghitung CRC-8 agar kerjanya tetap ringan dan cepat).*

---

## 4. Alur Lengkap Pengiriman (Dari Awal Sampai Siap Gelombang ke-2)

```mermaid
sequenceDiagram
    participant L1 as Laptop 1 (UART)
    participant ESP1 as ESP32 #1 (UART + I2C)
    participant ESP2 as ESP32 #2 (I2C + BLE)
    participant L2 as Laptop 2 (BLE + HTTP)
    participant L3 as Laptop 3 (HTTP)

    Note over L1,L3: TAHAP 0: Persiapan Awal & Negosiasi BLE (READY = 0x67 di Jalur A & B)
    L2->>ESP2: Koneksi BLE (A & B) & setMTU(517) (maks 2 paket = 488B/notify; MTU 247 = 1 paket)
    ESP1->>ESP2: ESP32 #1 kirim 0x02 (cek READY) via I2C
    ESP2-->>ESP1: Balas READY [0x67, 0, 0, 0] jika BLE terhubung & MTU >= 247
    ESP1-->>L1: Teruskan READY [0x67, 0, 0, 0] via USB (Laptop 1 tunggu semua jalur)

    Note over L1,L3: TAHAP 1: Paket Pembuka (0xFFFF) via Jalur Pertama
    L1->>ESP1: Header jumlah=1 + Paket Pembuka (0xFFFF, 244 byte)
    ESP1->>ESP2: Kirim 1x244B utuh -> Ambil ACK I2C 4 byte (0x10)
    ESP2->>L2: BLE Notify (1 paket = 244 byte)
    L2-->>ESP2: Balas ACK BLE [0x12, 0, 0, 0] (sebelum HTTP)
    L2->>L3: HTTP POST /batch (244 byte)
    L3-->>L2: Respon HTTP 200 OK
    Note over L2: Laptop 2 membuat sinyal ACK [0x02, 0xFF, 0xFF, 0]
    L2-->>ESP2: BLE Tulis ACK [0x02, 0xFF, 0xFF, 0] (4 byte)
    ESP2-->>ESP1: ESP32 #1 ambil antrean ACK via I2C
    ESP1-->>L1: Teruskan ACK [0x02, 0xFF, 0xFF, 0] via USB

    Note over L1,L3: TAHAP 2: Kirim Gelombang Paralel (Jalur A & B, masing-masing maks 32 Paket = 7808B)
    L1->>ESP1: Header jumlah=32 + Paket (7808 byte) via USB ke tiap jalur aktif
    Note over ESP1: Buffer RX Serial (16384B) menampung aman >2x ukuran gelombang!<br/>ESP32 #1 pindahkan ke waveBuffer[7808].

    loop Ulangi untuk setiap paket dari waveBuffer
        ESP1->>ESP2: Kirim 1x244 byte utuh via I2C
        Note over ESP2: Cek CRC-8 & masukkan ke antrean BLE
        ESP2-->>ESP1: Balas 4 byte ACK I2C (0x10) / NACK I2C (0x11)
        Note over ESP1: Jika 0x11 atau nomor urut tidak cocok, ulangi dari waveBuffer!
    end

    Note over ESP2,L3: TAHAP 3: Pancaran BLE (Maks 2 Paket = 488B) & 1x HTTP /batch (32 Paket)
    loop Ulangi hingga 32 paket terkirim (16x2 paket pada MTU 517)
        ESP2->>L2: BLE Notify (maks 2 paket = 488 byte, menyesuaikan MTU)
        L2-->>ESP2: Balas ACK BLE [0x12, 0, 0, 0] (sebelum HTTP)
    end
    L2->>L3: 1x HTTP POST /batch (maks 32 paket = 7808 byte sekaligus)
    L3-->>L2: Respon HTTP 200 OK (atau 400 + daftar gagal)
    Note over L2: Laptop 2 membuat 32 sinyal ACK/NACK dari respon HTTP
    L2-->>ESP2: BLE Tulis Sinyal Balasan ACK (jeda 5 ms antar potongan write)

    Note over L1,ESP2: TAHAP 4: ACK Pulang ke Laptop 1 -> Siap Gelombang 2
    ESP2-->>ESP1: ESP32 #1 kirim perintah 0x01 lalu ambil antrean ACK (maks 16 sinyal = 64B per ambil)
    ESP1-->>L1: Teruskan Sinyal Balasan ACK (0x02, 0..31) via USB
    Note over L1: Semua 32 ACK lengkap -> Laptop 1 langsung kirim Gelombang 2 (32..63)!
```

### Penjelasan Rinci Tiap Tahap:

1. **Tahap 0 — Persiapan Awal & Pengaturan MTU BLE (`0x67` = `READY`):**
   - Laptop 3 menyalakan `receiver.py` (HTTP + jendela preview OpenCV `Live Receiver Preview`), Laptop 2 menyalakan `laptop2_ble_http.py` dan tersambung paralel ke `ESP32_IMG_BRIDGE_A` & `ESP32_IMG_BRIDGE_B`.
   - **Pengaturan MTU BLE:** Bawaan BLE hanya mengizinkan maksimal `20 byte` sekali kirim (tidak cukup untuk 1 paket `244 byte`). Karena itu ESP32 #2 memakai `NimBLE-Arduino` dengan `setMTU(517)` dan interval koneksi cepat (`7,5–12,5 ms`) agar sanggup memancarkan hingga **2 paket (`2 × 244 = 488 byte`)** pada MTU `517` (atau **`1 paket = 244 byte`** pada MTU `247` di Windows).
   - Begitu BLE tersambung **dan `currentMtu >= 247`**, ESP32 #2 membalas `READY` (`0x67`) saat ESP32 #1 mengirim perintah **`0x02` (`CHECK_READY`)** via I2C untuk diteruskan ke Laptop 1. Laptop 1 mereset seluruh ESP32 #1 (`RTS`) saat membuka port USB dan menunggu `[0x67, 0, 0, 0]` dari **semua jalur**.

2. **Tahap 1 — Paket Pembuka (`0xFFFF`):**
   - Laptop 1 mengirim `header jumlah=1` + Paket Pembuka `0xFFFF` (`244 byte`) lewat jalur pertama (`sers[0]`) berisi ukuran total dan nama file (`little`-endian), lalu menunggu `ACK (0x02)` untuk `0xFFFF` pulang sebelum mulai mendistribusikan gelombang ke kedua jalur.

3. **Tahap 2 — Mengirim Gelombang Paralel (`Header Jumlah` + `waveBuffer[7808]` + `1×244 Byte` I2C):**
   - **Di Laptop 1 → ESP32 #1A & #1B (UART tanpa `CTS`):**
     - Karena ESP32 #1 menggunakan `Serial.setRxBufferSize(16384)` (**16384 byte**, lebih dari **2× ukuran 1 gelombang `7808 byte`**) dan setiap jalur menunggu ACK gelombang sebelumnya selesai sebelum mengambil gelombang baru dari antrean `wave_q`, maka **`CTS` tidak diperlukan lagi**.
     - Laptop 1 mengirim **1 byte header jumlah paket (`1..32`)** diikuti paket-paket gambarnya ke masing-masing jalur yang siap. Pada gelombang normal jumlahnya **32 paket (`7808 byte`)**; header 1 byte dipakai agar ESP32 #1 juga langsung tahu ukuran saat **gelombang terakhir** atau saat **kirim ulang (*retry*)**.
     - ESP32 #1 membaca `N × 244 byte` tersebut ke dalam `waveBuffer[7808]` sebelum mulai mengirim ke I2C.
   - **Di ESP32 #1 → ESP32 #2 (I2C — `1×244 Byte` Utuh):**
     - Kedua ESP32 memanggil `Wire.setBufferSize(512)` sebelum `Wire.begin(...)` agar buffer I2C cukup menampung paket `244 byte` utuh sekaligus.
     - ESP32 #1 mengirim tiap paket `244 byte` dari `waveBuffer` dalam **1× transaksi I2C**, memberi jeda singkat **`500 µs` (`0,5 ms`)** agar ESP32 #2 sempat menyiapkan balasan, lalu membaca **4 byte ACK I2C (`0x10` / `0x11`)** dan **wajib mencocokkan nomor urutnya** dengan paket yang baru dikirim. Jika `0x11` atau nomor urut salah, ESP32 #1 langsung mengirim ulang paket itu dari `waveBuffer`.

4. **Tahap 3 — Pancaran Bluetooth (`Maks 2 Paket`) + `ACK BLE (0x12)` & 1× HTTP `/batch`:**
   - **Di ESP32 #2A & #2B → Laptop 2 (BLE `NimBLE-Arduino`):**
     - ESP32 #2 menunggu singkat hingga **`10 ms`** (*coalescing*, kecuali paket pembuka `0xFFFF`) bila baru ada 1 paket di antrean, agar 2 paket I2C tergabung penuh (**`488 byte`** pada MTU `517`, atau **`1 paket = 244 byte`** pada MTU `247`) dalam satu notify BLE.
     - ESP32 #2 memakai *sliding window* **`BLE_ACK_WINDOW = 8`**: dapat memancarkan hingga **8 notify beruntun** sambil menerima `ACK BLE (0x12)` dari Laptop 2, dan baru menahan kirim (timeout **`500 ms`**) ketika 8 notify belum terbalas, agar antrean Bluetooth tidak pernah penuh tanpa henti tiap 1 notify.
     - **Di Laptop 2:** Begitu menerima satu notify BLE, masing-masing worker **langsung membalas `ACK BLE (0x12)`** ke ESP32 #2 pasangannya *sebelum* mengirim ke HTTP.
   - **Di Laptop 2 → Laptop 3 (HTTP):**
     - Masing-masing worker di Laptop 2 mengumpulkan paket hingga genap **32 paket** (langsung dikirim tanpa menunggu untuk paket pembuka `0xFFFF`, atau setelah batas tunggu **`350 ms`** jika gelombang terakhir/retry kurang dari 32 paket), lalu mengirimkannya sekaligus dalam **1 kali `HTTP POST /batch`** (koneksi TCP **Keep-Alive** lewat `HttpBatchPoster`) ke Laptop 3.
     - Begitu Laptop 3 memeriksa CRC-8 seluruh paket dan membalas **`200 OK`** (atau **`400 Error`** jika ada yang rusak), **Laptop 2 membuatkan Sinyal Balasan 4 byte (`0x02` / `0x03`)** untuk setiap paket di batch tadi dan mengirimkannya balik ke ESP32 #2 lewat Bluetooth menggunakan `Write Without Response` (`response=False`), dipecah sesuai batas kapasitas tulis karakteristik (`rx_char.max_write_without_response_size`, kelipatan 4) dengan jeda **`5 ms`** antar potongan, memakai `Lock` terhadap `ACK BLE (0x12)`, serta *auto-reconnect* jika BLE sempat terputus.

5. **Tahap 4 — ACK Sampai di Laptop 1 & Siap Kirim Gelombang ke-2:**
   - Setelah ke-32 paket (atau sisa paket gelombang akhir/retry) selesai dikirim ke ESP32 #2, ESP32 #1 mengambil antrean sinyal balasan dari ESP32 #2 lewat I2C (mengirim **1 byte perintah `0x01`**, jeda `500 µs`, lalu membaca **`64 byte` = maks 16 sinyal** per pengambilan, diulang hingga antrean kosong) dan meneruskannya lewat USB ke Laptop 1.
   - **Di Laptop 1:**
     - Jika ada paket yang mendapat `NACK (0x03)` (atau belum mendapat ACK dalam batas waktu **`15.000 ms`**), Laptop 1 mengirim ulang paket tersebut saja pada giliran berikutnya.
     - Begitu seluruh 32 paket (`0..31`) mendapat `ACK (0x02)`, Laptop 1 **langsung mengirim Gelombang 2 (`32..63`)** hingga seluruh gambar selesai.

---

## 5. Aturan Seragam "Sinyal Balasan" (Format 4 Byte)

Semua jalur (**UART, I2C, dan BLE**) memakai format **Sinyal Balasan tetap 4 byte**:

| Kotak ke- | Ukuran | Isinya | Pilihan Nilai (Hexadesimal) |
| :--- | :---: | :--- | :--- |
| **Kotak 1** | 1 byte | **Jenis Pesan** | `0x67` = **`READY`** (ESP32 #2 & Bluetooth siap)<br>`0x02` = **`ACK` Akhir** (paket diterima valid oleh Laptop 3, dibuat oleh Laptop 2)<br>`0x03` = **`NACK` Akhir** (gagal di BLE/HTTP, dibuat oleh Laptop 2 untuk kirim ulang)<br>`0x10` = **`ACK` I2C** (paket utuh masuk ESP32 #2 & siap lanjut)<br>`0x11` = **`NACK` I2C** (rusak di kabel I2C, ulangi di tempat)<br>`0x12` = **`ACK` BLE** (pancaran BLE diterima Laptop 2, ESP32 #2 siap kirim pancaran berikutnya) |
| **Kotak 2 & 3** | 2 byte | **Nomor Urut Paket** | Angka `0x0000` sampai `0xFFFF` (diisi `0x0000` untuk `READY` dan `ACK BLE`) |
| **Kotak 4** | 1 byte | **Kode Penyebab Error** | `0` = Aman/Sukses, `1` = Data rusak (CRC salah), `2` = Gagal kirim BLE/HTTP |

---

## 6. Rincian ACK/NACK di Setiap Jalur Komunikasi

### A. Jalur 1 — HTTP (Laptop 3 ↔ Laptop 2)
- **Kapan terjadi:** Setiap kali Laptop 2 selesai mengumpulkan paket 1 gelombang (`32 paket = 7808 byte`, atau sisa paket gelombang terakhir/retry) dari Bluetooth dan mengirimkannya dalam **1 kali `POST /batch`** ke Laptop 3.
- **Bentuk respon HTTP dari Laptop 3:**
  - Semua paket di batch valid → **`200 OK`** (`{"status": "batch_ok"}`).
  - Ada sebagian paket yang rusak → Laptop 3 tetap menyimpan paket yang valid, lalu membalas **`400 Error`** berisi daftar nomor urut yang rusak (`{"status": "batch_error", "failed": [5]}`).
- **Apa yang dilakukan Laptop 2:** Membaca respon HTTP dari Laptop 3, lalu **Laptop 2 membuatkan Sinyal Balasan 4 byte** (`0x02` = ACK untuk yang lolos, `0x03` = NACK untuk yang ada di `failed`) untuk setiap paket di batch tadi, menjejerkannya jadi satu pesan (misal 32 paket = `128 byte`), dan mengirimkannya ke ESP32 #2 lewat Bluetooth.

### B. Jalur 2 — BLE / Bluetooth (Laptop 2 ↔ ESP32 #2)
Di jalur BLE, ada **2 jenis sinyal balasan** yang dikirim Laptop 2 ke ESP32 #2 (`RX_CHAR`):
1. **ACK Khusus BLE (`0x12` — 4 byte):**
   - Dikirim oleh Laptop 2 **segera setelah menerima 1 pancaran BLE** (maks 2 paket = 488 byte pada MTU 517, atau 1 paket = 244 byte pada MTU 247) *sebelum* mengirim HTTP ke Laptop 3.
   - Menjamin ESP32 #2 tidak pernah membanjiri antrean Bluetooth.
2. **Jejeran ACK/NACK Akhir (`0x02` / `0x03` — kelipatan 4 byte):**
   - Dikirim oleh Laptop 2 setelah mendapat respon HTTP dari Laptop 3.
   - ESP32 #2 memisahkannya per 4 byte dan menaruhnya ke antrean untuk diambil ESP32 #1 lewat I2C.

### C. Jalur 3 — I2C (ESP32 #2 ↔ ESP32 #1)
Pada jalur I2C, ESP32 #2 harus menyiapkan data balasan **sebelum** ESP32 #1 membacanya (ESP32 #1 memberi jeda **`500 µs`** antara kirim perintah/paket dan membaca balasan). Setiap pengambilan balasan didahului penanda yang jelas:
1. **Cek `READY` (`0x02` — 4 byte):**
   - Saat baru menyala, ESP32 #1 mengirim **1 byte perintah `0x02`** ke ESP32 #2, lalu membaca `4 byte` (`0x67` jika BLE sudah tersambung & `MTU >= 247`, atau `0x00` jika belum).
2. **ACK/NACK Khusus I2C (`0x10` / `0x11` — 4 byte):**
   - Begitu 1 paket utuh (`244 byte`) diterima ESP32 #2, ESP32 #2 langsung menyiapkan 4 byte status paket tersebut (`0x10` atau `0x11`). ESP32 #1 membacanya (`4 byte`) dan **mencocokkan nomor urutnya**.
3. **Antrean ACK Akhir (`0x02` / `0x03`) — maks 16 sinyal (`64 byte`):**
   - Sebelum membaca antrean `64 byte`, ESP32 #1 mengirim **1 byte perintah (`0x01`)** ke ESP32 #2 agar ESP32 #2 menyiapkan hingga 16 sinyal balasan dari antrean (slot kosong diisi `[0x00, 0x00, 0x00, 0x00]`), baru kemudian ESP32 #1 membaca `64 byte` tersebut (bisa dilakukan berulang hingga seluruh 32 ACK gelombang tersebut selesai diambil).

### D. Jalur 4 — UART / Kabel USB (ESP32 #1 ↔ Laptop 1)
- **Kirim Data (Laptop 1 → ESP32 #1):** Laptop 1 mengirim `1 byte jumlah paket (1..32)` diikuti paket `244 byte` langsung ke USB tanpa menunggu `CTS`, karena buffer RX Serial ESP32 #1 (`16384 byte`) menampung >2× ukuran gelombang penuh.
- **Penerusan Balasan (ESP32 #1 → Laptop 1):** ESP32 #1 meneruskan Sinyal Balasan 4 byte (`0x67`, `0x02`, `0x03`) dari ESP32 #2 apa adanya ke Laptop 1 lewat kabel USB.
- **Laptop 1** menunggu `READY` (`0x67`) di awal, lalu menunggu seluruh 32 paket di Gelombang 1 mendapat `0x02` (`ACK`) sebelum langsung mengirim Gelombang 2 (`32..63`).

---

## 7. Cara Tiap Tim Mengetes Bagiannya Sendiri (Sebelum Digabung)

- **Sub-Tim UART:** Uji kirim [samples/img.jpg](file:///home/maaku/responsi_pjk/samples/img.jpg) dalam format `1 byte jumlah + paket 244 byte` (maks 32 paket per gelombang), dan pastikan timeout (`15.000 ms`) & retry bekerja saat sebagian ACK dihilangkan.
- **Sub-Tim I2C:** Uji ESP32 #1 menerima `1 + 7808 byte` via Serial (`setRxBufferSize(16384)`) ke `waveBuffer[7808]`, mengirim `1×244 byte` utuh ke ESP32 #2 dengan baca `4 byte` (`0x10`), serta kirim perintah `0x01` sebelum baca `64 byte` antrean ACK.
- **Sub-Tim BLE:** Uji ESP32 #2 (`NimBLE-Arduino`) menggabungkan hingga 2 paket (`coalescing 10 ms`, `488 byte` pada MTU 517 atau `244 byte` pada MTU 247) per kirim lewat BLE, mengatur jendela kirim beruntun berbasis `ACK BLE (0x12)` (`BLE_ACK_WINDOW = 8`), serta menerima jejeran `ACK Akhir (0x02/0x03)` dan menaruhnya ke antrean I2C.
- **Sub-Tim HTTP:** Uji program di **Laptop 2** (menerima data BLE, membalas `ACK BLE 0x12`, mengumpulkan 32 paket — langsung *flush* untuk `0xFFFF` atau tunggu `350 ms` — mengirim `POST /batch` Keep-Alive ke Laptop 3, dan membuat sinyal 4 byte `0x02`/`0x03` dari respon HTTP) serta program di **Laptop 3** (menerima `POST /batch` yang salah satu paketnya sengaja dirusak CRC-nya, memastikan paket yang benar tetap tersimpan, `failed` berisi nomor paket yang rusak saja, dan gambar tersusun utuh).

---

## 8. Catatan Angka Wajib Sama (Untuk Dipakai Saat Menulis Kode)

- **Kecepatan & Buffer Kabel USB (UART):** `500000` baud; ESP32 #1 wajib memanggil `Serial.setRxBufferSize(16384)` sebelum `Serial.begin(500000)` serta `Serial.setTimeout(2000)` (`2.000 ms`)
- **Ukuran Gelombang & Antrean RAM ESP32:** Maksimal **32 paket (`7808 byte`)** per gelombang (`uint8_t waveBuffer[7808]`) di ESP32 #1; di ESP32 #2 memakai antrean **`bleQueue[64]`** (`64` paket `244 B` I2C → BLE) dan **`ackQueue[256]`** (`256` sinyal balasan BLE → I2C)
- **Batas Waktu (*Timeout*) & Polling ESP32 #1:** Timeout tunggu ACK Akhir di Laptop 1 **`15.000 ms`** per gelombang; batas tunggu gelombang tidak penuh di Laptop 2 **`350 ms`** (paket `0xFFFF` langsung dikirim); di ESP32 #1: polling `0x02` tiap **`100 ms`** saat menunggu `READY`, polling `0x01` tiap **`3 ms`** setelah kirim I2C (hingga semua `count` ACK diterima atau timeout **`3.000 ms`**, berhenti lebih awal jika ada data Serial baru), dan polling `0x01` tiap **`5 ms`** saat *idle*
- **Pin, Alamat, Kecepatan, & Ukuran Transaksi I2C:** Pin **`SDA = GPIO 21`**, **`SCL = GPIO 22`**, alamat ESP32 #2 `0x42`, kecepatan `400000` Hz; kedua ESP32 wajib memanggil `Wire.setBufferSize(512)` sebelum `Wire.begin(...)`; kirim **`1×244 byte` utuh** per paket (ulangi dengan jeda `2 ms` jika gagal/NACK); beri jeda **`500 µs`** sebelum `Wire.requestFrom(...)`; kirim `0x02` lalu baca `4 byte` untuk cek `READY`; baca `4 byte` untuk ACK I2C; kirim `0x01` lalu baca `64 byte` (maks 16 sinyal) untuk antrean ACK Akhir
- **Pengaturan BLE ESP32 #2 & Laptop 2:** Menggunakan **`NimBLE-Arduino`** dengan `setMTU(517)` dan `updateConnParams(..., 6, 10, 0, 400)` (interval koneksi **`7,5–12,5 ms`**, *supervision timeout* **`4.000 ms`**); `CMD_CHECK_READY (0x02)` membalas `0x67` hanya saat `deviceConnected && currentMtu >= 247`; jumlah paket per notify = `min(2, (MTU - 3) / 244)` (maks `2 paket = 488 byte` pada MTU 517, atau `1 paket = 244 byte` pada MTU 247) dengan *coalescing* **`10 ms`** (kecuali `0xFFFF`) dan *sliding window* **`BLE_ACK_WINDOW = 8`** berbasis **`ACK BLE (0x12)`** (timeout **`500 ms`** saat jendela penuh); Laptop 2 memakai HTTP **Keep-Alive**, membaca kapasitas tulis dari `rx_char.max_write_without_response_size`, dan menulis balik ACK dengan `response=False` berjeda **`5 ms`** antar potongan jika dipecah, memakai `Lock`, serta *auto-reconnect*; **Sub-Tim BLE** (`ESP32 #2`) dan **Sub-Tim HTTP** (`Laptop 2`) wajib memakai nama perangkat **`ESP32_IMG_BRIDGE_A`** / **`ESP32_IMG_BRIDGE_B`** (sesuaikan `DEVICE_NAME` di `esp32_ble_slave.ino` saat upload ke masing-masing board) serta UUID yang sama:
  - `SERVICE_UUID`: `12345678-1234-5678-1234-56789abcdef0`
  - `TX_CHAR_UUID` (Notify ESP32 #2 → Laptop 2): `12345678-1234-5678-1234-56789abcdef1`
  - `RX_CHAR_UUID` (Write / Write NR Laptop 2 → ESP32 #2): `12345678-1234-5678-1234-56789abcdef2`
- **Alamat Penerima Wi-Fi / Ethernet (HTTP):** `http://<IP_LAPTOP_3>:5000/batch`

---

## 9. Glosarium Istilah Teknis

| Istilah | Arti Sederhana |
| :--- | :--- |
| **`Serial.setRxBufferSize(16384)`** | Perintah di ESP32 #1 untuk memperbesar buffer terima USB dari `256 byte` menjadi `16.384 byte` (>2× ukuran 1 gelombang `7.808 byte`), sehingga kiriman dari Laptop 1 tidak pernah meluap dan tidak perlu sinyal `CTS`. |
| **`waveBuffer[7808]`** | Variabel array di memori RAM ESP32 #1 berukuran `7.808 byte` untuk menampung sementara 1 gelombang penuh (`32 paket × 244 byte`) yang baru masuk dari kabel USB, sebelum dikirim per paket lewat I2C. |
| **`Wire.setBufferSize(512)`** | Perintah di kedua ESP32 untuk memperbesar buffer I2C menjadi `512 byte`, sehingga 1 paket `244 byte` bisa dikirim utuh dalam 1× transaksi I2C (dan antrean ACK bisa diambil hingga 16 sinyal = `64 byte` sekaligus). |
| **Resistor *Pull-Up* I2C** | Resistor (`2.2 kΩ – 4.7 kΩ`) yang dipasang dari jalur `SDA` dan `SCL` ke `3.3V` agar sinyal I2C tetap tajam pada kecepatan `400000 Hz`. |
| **`ATT_MTU` / `MTU`** | Batas maksimal ukuran data (dalam byte) yang bisa dikirim dalam sekali pancaran Bluetooth. Bawaannya hanya `23 byte` (`20 byte` isi), maka ESP32 #2 memanggil `setMTU(517)` dan mensyaratkan `MTU >= 247` agar bisa mengirim `1–2 paket` (`244–488 byte`) sekaligus. |
| **`CRC-8` (*Cyclic Redundancy Check*)** | Angka cek 1 byte yang dihitung dari isi paket untuk mendeteksi apakah ada data yang rusak atau berubah di tengah jalan. |
| **`ACK` / `NACK`** | `ACK` (*Acknowledge*) = tanda paket diterima dengan benar; `NACK` (*Negative Acknowledge*) = tanda paket rusak/gagal dan harus dikirim ulang. |
