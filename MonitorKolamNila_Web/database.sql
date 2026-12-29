-- Database untuk Sistem Monitor Kolam Nila (ESP32 + Python Flask + MySQL)
-- Bisa di-import lewat phpMyAdmin (XAMPP), atau otomatis dibuat saat menjalankan `python app.py`

CREATE DATABASE IF NOT EXISTS monitor_kolam_nila
  CHARACTER SET utf8mb4
  COLLATE utf8mb4_unicode_ci;

USE monitor_kolam_nila;

-- 1. Tabel Riwayat Data Sensor
CREATE TABLE IF NOT EXISTS sensor_log (
  id INT AUTO_INCREMENT PRIMARY KEY,
  waktu DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP,
  suhu FLOAT NOT NULL,
  ph FLOAT NOT NULL,
  kekeruhan_ntu FLOAT NOT NULL,
  sisa_pakan FLOAT NOT NULL,
  INDEX idx_waktu (waktu)
);

-- 2. Tabel Log Pemberian Pakan
CREATE TABLE IF NOT EXISTS log_pakan (
  id INT AUTO_INCREMENT PRIMARY KEY,
  waktu DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP,
  sumber VARCHAR(30) NOT NULL,
  hasil VARCHAR(30) NOT NULL DEFAULT 'Berhasil',
  INDEX idx_log_waktu (waktu)
);

-- 3. Tabel Jadwal Pakan Otomatis (Pagi, Siang, Sore)
CREATE TABLE IF NOT EXISTS jadwal_pakan (
  id INT PRIMARY KEY,
  nama VARCHAR(20) NOT NULL,
  jam VARCHAR(5) NOT NULL,
  aktif TINYINT(1) NOT NULL DEFAULT 1
);

INSERT IGNORE INTO jadwal_pakan (id, nama, jam, aktif) VALUES
  (0, 'Pagi',  '07:00', 1),
  (1, 'Siang', '12:00', 1),
  (2, 'Sore',  '17:00', 1);

-- 4. Tabel Pengaturan Ambang Batas & Info Perangkat
CREATE TABLE IF NOT EXISTS pengaturan (
  kunci VARCHAR(50) PRIMARY KEY,
  nilai VARCHAR(100) NOT NULL
);

INSERT IGNORE INTO pengaturan (kunci, nilai) VALUES
  ('suhu_min', '25.0'),
  ('suhu_max', '30.0'),
  ('ph_min', '6.5'),
  ('ph_max', '8.5'),
  ('ntu_max', '100'),
  ('durasi_servo_detik', '3'),
  ('esp32_ip', ''),
  ('esp32_last_seen', ''),
  ('rtc_time', '--:--:--');

-- 5. Tabel Antrean Perintah dari Web ke ESP32
CREATE TABLE IF NOT EXISTS perintah_esp32 (
  id INT AUTO_INCREMENT PRIMARY KEY,
  perintah VARCHAR(30) NOT NULL,
  parameter VARCHAR(100) DEFAULT '',
  status VARCHAR(20) NOT NULL DEFAULT 'pending',
  dibuat_pada DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP
);
