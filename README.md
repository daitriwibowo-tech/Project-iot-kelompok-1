# Monitor Kolam Nila — IoT Monitoring & Pakan Otomatis

Sistem pemantauan kualitas air kolam nila dan pemberian pakan otomatis berbasis **ESP32**, **MQTT**, **Python (Flask)**, dan **MySQL**.

---

## Fitur Utama
- **Monitoring Real-Time 4 Sensor** (sampling setiap `100 ms`, dirata-rata setiap `1 detik`):
  - **Suhu Air** (`DS18B20`)
  - **pH Air** (`PH-4502C`)
  - **Kekeruhan / Turbidity** (`SEN0189 / TS-300B`)
  - **Sisa Pakan** (`Ultrasonik HC-SR04`)
- **Pakan Otomatis & Manual**:
  - Jadwal otomatis harian (**Pagi**, **Siang**, **Sore**) berbasis modul **RTC DS3231** yang tersimpan permanen di memori ESP32 & MySQL.
  - Tombol **"Beri Pakan Sekarang"** dari web dashboard secara real-time melalui **MQTT**.
  - Servo membuka pada sudut **30°** selama **3 detik** (dapat diubah di menu Pengaturan), lalu menutup kembali ke **80°**.
- **Dashboard Web 4 Menu (Python Flask + MySQL)**:
  1. **Dashboard**: Kartu nilai sensor live dengan indikator status (*Normal / Peringatan / Bahaya*), grafik live, dan tombol cepat beri pakan.
  2. **Riwayat**: Tabel riwayat sensor (disimpan per 1 jam ke MySQL, menampilkan 10 data terakhir dengan filter *Hari Ini / 7 Hari / 30 Hari / Semua*).
  3. **Pakan Otomatis**: Pengaturan jadwal Pagi/Siang/Sore, tombol beri pakan manual, dan 10 log pemberian pakan terakhir.
  4. **Pengaturan**: Batas ambang normal sensor, durasi buka servo, status koneksi ESP32, dan tombol sinkronisasi jam RTC.

---

## Struktur Folder

```text
Project_iot/
├── kode esp/
│   └── ProyekIoT_gabungan.ino      # Firmware ESP32 (full backend + MQTT)
├── MonitorKolamNila_Web/
│   ├── app.py                      # Backend Python Flask + MQTT + MySQL
│   ├── database.sql                # Skema database MySQL
│   ├── requirements.txt            # Daftar library Python
│   └── templates/
│       └── index.html              # Antarmuka Web Dashboard (4 menu)
├── .gitignore
└── README.md
```

---

## Rangkaian / Wiring ESP32

| Komponen | Pin Komponen | Pin ESP32 / Jalur | Keterangan / Komponen Tambahan |
| :--- | :--- | :--- | :--- |
| **Sensor pH** (PH-4502C) | `VCC` / `GND` / `Po` | `5V` / `GND` / `GPIO 34` | Input analog (`ADC1_CH6`) |
| **Sensor Turbidity** | `VCC` / `GND` / `OUT` | `5V` / `GND` / `GPIO 35` | Pembagi tegangan: `OUT` → **10kΩ** → `GPIO 35` → **20kΩ** → `GND` |
| **Sensor Suhu DS18B20** | `VCC` / `GND` / `DATA` | `3V3` / `GND` / `GPIO 4` | Pasang **2× resistor 10kΩ secara paralel (~5kΩ)** sebagai pull-up antara `GPIO 4` dan `3V3` |
| **Ultrasonik HC-SR04** | `VCC` / `GND` / `TRIG` / `ECHO` | `5V` / `GND` / `GPIO 5` / `GPIO 18` | Pembagi tegangan ECHO: `ECHO` → **1kΩ** → `GPIO 18` → **2kΩ** → `GND` |
| **Servo Pakan** | `SIG` / `VCC` / `GND` | `GPIO 13` / **5V (min. 2A)** / `GND` | Disarankan catu daya 5V terpisah dengan **Common GND** ke ESP32 |
| **RTC DS3231** (I2C) | `VCC` / `GND` / `SDA` / `SCL` | `3V3` / `GND` / `GPIO 21` / `GPIO 22` | Jika pakai DS1307, ubah `RTC_DS3231` ke `RTC_DS1307` di kode |

> **Penting:** Semua pin `GND` (ESP32, sensor, servo, RTC, dan resistor pembagi tegangan) wajib terhubung bersama (**Common GND**).

---

## Petunjuk Penggunaan

### 1. Upload Kode ke ESP32 (Arduino IDE)
1. Buka file `kode esp/ProyekIoT_gabungan.ino` di **Arduino IDE**.
2. Pastikan library berikut sudah terpasang lewat **Library Manager**:
   - `PubSubClient` *(Nick O'Leary)*
   - `RTClib` *(Adafruit)*
   - `ESP32Servo` *(Kevin Harrington / John K. Bennett)*
   - `OneWire` *(Paul Stoffregen)*
   - `DallasTemperature` *(Miles Burton)*
3. Sesuaikan nama & password WiFi pada baris berikut jika perlu:
   ```cpp
   const char* ssid = "5k 1Gb";
   const char* password = "123456789";
   ```
4. Pilih board **ESP32 Dev Module**, pilih port COM yang sesuai, lalu klik **Upload**.

### 2. Menjalankan Database MySQL (Laragon / XAMPP)
1. Buka **Laragon** (atau **XAMPP**) lalu jalankan layanan **MySQL** (`host: 127.0.0.1`, `port: 3306`, `user: root`, `password: ""`).
2. Database `monitor_kolam_nila` dan seluruh tabelnya akan **otomatis dibuat** saat `app.py` pertama kali dijalankan (atau bisa import manual file `MonitorKolamNila_Web/database.sql` lewat phpMyAdmin / HeidiSQL).

### 3. Menjalankan Web Dashboard (Python Flask)
Buka terminal PowerShell / Laragon Terminal, lalu jalankan:

```powershell
cd "MonitorKolamNila_Web"
pip install -r requirements.txt
python app.py
```

Setelah server berjalan, buka browser dan akses:
- **Dari laptop yang sama:** `http://localhost:8000`
- **Dari HP/perangkat lain (1 jaringan WiFi):** `http://<IP-Laptop>:8000` *(lihat IP yang muncul di terminal saat `python app.py` dijalankan)*

---

## Kalibrasi Cepat & Pengujian (Serial Monitor)
Buka **Serial Monitor** di Arduino IDE pada baudrate **`115200`**, lalu ketik perintah berikut dan tekan Enter:
- **`c`** — Kalibrasi **pH 7.0** (celupkan probe pH ke air PAM/netral lalu ketik `c`; tersimpan permanen di memori ESP32).
- **`k`** — Kalibrasi **Turbidity 0 NTU** (celupkan sensor kekeruhan ke air jernih lalu ketik `k`; tersimpan permanen).
- **`p`** — Tes buka servo pakan secara langsung (`30°` selama 3 detik → tutup `80°`).
- **`r`** — Reset nilai kalibrasi pH & turbidity kembali ke default.

---

## Daftar Topik MQTT
Broker default: `broker.hivemq.com` (Port `1883`)

| Arah | Topik | Keterangan |
| :--- | :--- | :--- |
| ESP32 → Web/MySQL | `kolamnila/kelompok1/sensor` | Kirim data sensor (suhu, pH, kekeruhan, sisa pakan, waktu RTC, IP) tiap 5 detik |
| ESP32 → Web/MySQL | `kolamnila/kelompok1/log_pakan` | Kirim catatan riwayat pemberian pakan |
| Web → ESP32 | `kolamnila/kelompok1/cmd/feed` | Perintah buka servo langsung (*Beri Pakan Sekarang*) |
| Web → ESP32 | `kolamnila/kelompok1/cmd/schedule` | Sinkronisasi jadwal Pagi/Siang/Sore ke ESP32 |
| Web → ESP32 | `kolamnila/kelompok1/cmd/settings` | Sinkronisasi durasi buka servo ke ESP32 |
| Web → ESP32 | `kolamnila/kelompok1/cmd/sync_rtc` | Sinkronisasi waktu RTC DS3231 dengan jam server |
