#include <WiFi.h>
#include <PubSubClient.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include <ESP32Servo.h>
#include <Preferences.h>
#include <Wire.h>
#include <RTClib.h>

// ===================== KONFIGURASI PIN =====================
#define PIN_PH 34              // Sensor pH (ADC1_CH6)
const int PIN_TURBIDITY = 35;  // Sensor Turbidity SEN0189 / TS-300B (ADC1_CH7) lewat pembagi tegangan 10k & 20k
const int PIN_DS18B20 = 4;     // Sensor Suhu DS18B20 (OneWire + pull-up 4.7k ke 3.3V)
const int PIN_TRIG = 5;        // Ultrasonik HC-SR04 TRIG
const int PIN_ECHO = 18;       // Ultrasonik HC-SR04 ECHO (lewat pembagi tegangan 5V -> 3.3V)
const int PIN_SERVO = 13;      // Servo Pakan (PWM)
const int PIN_SDA = 21;        // RTC DS3231 SDA (I2C)
const int PIN_SCL = 22;        // RTC DS3231 SCL (I2C)

#define SOUND_SPEED 0.0343

// ===================== KONFIGURASI PAKAN & SERVO =====================
const float JARAK_PENUH = 3.0;
const float JARAK_KOSONG = 17.1;
const int SUDUT_BUKA = 30;
const int SUDUT_TUTUP = 80;
const int SUDUT_AWAL = SUDUT_TUTUP;      // Posisi awal saat nyala: tertutup (80 derajat)
unsigned long durasiBukaServo = 3000;    // Servo membuka selama 3 detik (bisa diubah via MQTT)

// ===================== KONFIGURASI WIFI & MQTT =====================
const char* ssid = "5k 1Gb";
const char* password = "123456789";

// Broker & topik harus sama dengan di app.py (Flask)
const char* MQTT_BROKER = "broker.hivemq.com";
const int MQTT_PORT = 1883;
const char* TOPIC_SENSOR       = "kolamnila/kelompok1/sensor";
const char* TOPIC_LOG_PAKAN    = "kolamnila/kelompok1/log_pakan";
const char* TOPIC_CMD_FEED     = "kolamnila/kelompok1/cmd/feed";
const char* TOPIC_CMD_SCHEDULE = "kolamnila/kelompok1/cmd/schedule";
const char* TOPIC_CMD_SETTINGS = "kolamnila/kelompok1/cmd/settings";
const char* TOPIC_CMD_SYNC_RTC = "kolamnila/kelompok1/cmd/sync_rtc";

// ===================== KALIBRASI SENSOR PH =====================
// Celup di air PAM/pH 7 lalu ketik 'c' di Serial Monitor untuk kalibrasi otomatis
const float DEFAULT_VOLT_NETRAL = 3.03;
float voltNetral = DEFAULT_VOLT_NETRAL;
const float sensitivitas = 0.148;

// ===================== KALIBRASI SENSOR TURBIDITY =====================
const float R1_TURB = 10000.0;           // Resistor seri (OUT -> 10k -> GPIO35)
const float R2_TURB = 20000.0;           // Resistor ke GND (GPIO35 -> 20k -> GND)
// Celup di air jernih lalu ketik 'k' di Serial Monitor untuk kalibrasi otomatis
const float DEFAULT_V_AIR_JERNIH = 2.40;
float vAirJernih = DEFAULT_V_AIR_JERNIH;
const float RENTANG_VOLT_TURB = 1.50;    // Penurunan 1.50 V dari air jernih = 1000 NTU
const float DEADBAND_TURB = 0.03;        // Toleransi noise ±0.03 V agar air jernih tetap 0 NTU

// ===================== INTERVAL NON-BLOCKING =====================
const unsigned long intervalBaca = 100;       // Ambil data semua sensor tiap 100 ms
const unsigned long intervalTampil = 1000;    // Rata-rata & cek jadwal tiap 1 detik
const unsigned long intervalKirimMQTT = 5000; // Kirim data sensor via MQTT tiap 5 detik

unsigned long waktuBacaTerakhir = 0;
unsigned long waktuTampilTerakhir = 0;
unsigned long waktuKirimMQTTTerakhir = 0;
unsigned long waktuReconnectMQTTTerakhir = 0;
bool adaDS18B20 = false;
bool adaRTC = false;

// ===================== RTC & JADWAL PAKAN OTOMATIS =====================
// Gunakan RTC_DS3231 (jika pakai modul DS1307, ganti ke RTC_DS1307)
RTC_DS3231 rtc;
String waktuRTCString = "--:--:--";
int jadwalJam[3] = {7, 12, 17};
int jadwalMenit[3] = {0, 0, 0};
bool jadwalAktif[3] = {true, true, true};
long hariTerakhirJalan[3] = {0, 0, 0};

// ===================== STATE SERVO =====================
Servo servoPakan;
bool perintahFeedDariMQTT = false;
String lastFeedCmdId = "";

// ===================== VARIABEL DATA SENSOR =====================
// pH (sampling tiap 100 ms -> rata-rata tiap 1 detik)
float totalVoltPH = 0.0;
float totalPH = 0.0;
int jumlahDataPH = 0;
float rataVoltPHTerakhir = 0.0;
float rataPHTerakhir = 7.0;

// Turbidity (sampling tiap 100 ms -> rata-rata tiap 1 detik)
long totalMvTurbidity = 0;
int jumlahSampelTurbidity = 0;
float vMentahTurbTerakhir = 0.0;
float ntuTerakhir = 0.0;

// Suhu DS18B20 (resolusi 9-bit ~94 ms, sampling tiap 100 ms -> rata-rata tiap 1 detik)
float totalSuhu = 0.0;
int jumlahDataSuhu = 0;
float suhuTerakhir = 28.0;

// Ultrasonik Sisa Pakan (sampling tiap 100 ms -> rata-rata tiap 1 detik)
float totalJarak = 0.0;
int jumlahDataJarak = 0;
float rataJarakTerakhir = 0.0;
float sisaPakanTerakhir = 0.0;

// ===================== OBJEK UTAMA =====================
OneWire oneWire(PIN_DS18B20);
DallasTemperature ds18b20(&oneWire);
Preferences prefs;
WiFiClient espClient;
PubSubClient mqttClient(espClient);

// ===================== FUNGSI BANTUAN =====================
String formatDuaDigit(int n) {
  return (n < 10 ? "0" : "") + String(n);
}

String formatJamMenit(int jam, int menit) {
  return formatDuaDigit(jam) + ":" + formatDuaDigit(menit);
}

float hitungNTU(float vMentah) {
  if (vMentah >= (vAirJernih - DEADBAND_TURB)) return 0.0;
  float vKeruhMaks = vAirJernih - RENTANG_VOLT_TURB;
  if (vMentah <= vKeruhMaks) return 1000.0;
  float ntu = ((vAirJernih - vMentah) / RENTANG_VOLT_TURB) * 1000.0;
  return constrain(ntu, 0.0, 1000.0);
}

String getStatusTurbidity(float ntu) {
  if (ntu < 25) return "Jernih";
  else if (ntu < 100) return "Agak Keruh";
  else return "Keruh";
}

String ambilNilaiJsonString(const String& json, const String& key) {
  String cari = "\"" + key + "\":\"";
  int idx = json.indexOf(cari);
  if (idx == -1) {
    cari = "\"" + key + "\": \"";
    idx = json.indexOf(cari);
    if (idx == -1) return "";
  }
  int start = idx + cari.length();
  int end = json.indexOf("\"", start);
  if (end == -1) return "";
  return json.substring(start, end);
}

int ambilNilaiJsonInt(const String& json, const String& key, int fallback) {
  String cari = "\"" + key + "\":";
  int idx = json.indexOf(cari);
  if (idx == -1) return fallback;
  int start = idx + cari.length();
  while (start < (int)json.length() && json[start] == ' ') start++;
  int end = start;
  while (end < (int)json.length() && (isDigit(json[end]) || json[end] == '-')) end++;
  if (end == start) return fallback;
  return json.substring(start, end).toInt();
}

// ===================== FUNGSI SERVO & LOG MQTT =====================
void kirimLogPakanMQTT(const String& sumber, const String& hasil) {
  if (!mqttClient.connected()) return;
  String body = "{\"sumber\":\"" + sumber + "\",\"hasil\":\"" + hasil + "\"}";
  mqttClient.publish(TOPIC_LOG_PAKAN, body.c_str());
}

void mulaiBeriPakan(const String& sumber = "Manual") {
  Serial.print(">> Servo buka (30°) selama ");
  Serial.print(durasiBukaServo / 1000);
  Serial.print(" detik [Sumber: ");
  Serial.print(sumber); Serial.println("]");

  // Sama persis dengan Tes_Servo.ino yang sudah terbukti jalan
  servoPakan.write(SUDUT_BUKA);

  // Tunggu durasi buka sambil menjaga koneksi MQTT tetap hidup (tanpa gangguan OneWire/pulseIn)
  unsigned long mulai = millis();
  while (millis() - mulai < durasiBukaServo) {
    if (mqttClient.connected()) mqttClient.loop();
    delay(10);
  }

  servoPakan.write(SUDUT_TUTUP);
  delay(400);
  Serial.println(">> Servo tutup (80°) - Pemberian pakan selesai.");
  kirimLogPakanMQTT(sumber, "Berhasil");
}

// ===================== FUNGSI MQTT =====================
void onMqttMessage(char* topic, byte* payload, unsigned int length) {
  String msg = "";
  for (unsigned int i = 0; i < length; i++) {
    msg += (char)payload[i];
  }
  msg.trim();
  String topik = String(topic);
  Serial.print("[MQTT] Masuk ["); Serial.print(topik); Serial.print("]: ");
  Serial.println(msg);

  if (topik == TOPIC_CMD_FEED) {
    if (msg.length() > 0 && msg == lastFeedCmdId) {
      return;  // Abaikan duplikat QoS 1 dengan ID sama
    }
    lastFeedCmdId = msg;
    Serial.println("================================================");
    Serial.println(">>> SINYAL PEMBERIAN PAKAN DARI MQTT DITERIMA! <<<");
    Serial.print("    Topik  : "); Serial.println(topik);
    Serial.print("    Cmd ID : "); Serial.println(msg);
    Serial.println("================================================");
    perintahFeedDariMQTT = true;
  } else if (topik == TOPIC_CMD_SETTINGS) {
    int durasiBaru = ambilNilaiJsonInt(msg, "durasi_ms", (int)durasiBukaServo);
    if (durasiBaru >= 1000 && durasiBaru <= 15000) {
      durasiBukaServo = (unsigned long)durasiBaru;
      Serial.print(">> Durasi servo diubah via MQTT: ");
      Serial.print(durasiBukaServo); Serial.println(" ms");
    }
  } else if (topik == TOPIC_CMD_SYNC_RTC) {
    if (adaRTC && msg.length() >= 19) {
      int y  = msg.substring(0, 4).toInt();
      int mo = msg.substring(5, 7).toInt();
      int d  = msg.substring(8, 10).toInt();
      int h  = msg.substring(11, 13).toInt();
      int mi = msg.substring(14, 16).toInt();
      int s  = msg.substring(17, 19).toInt();
      if (y >= 2024) {
        rtc.adjust(DateTime(y, mo, d, h, mi, s));
        Serial.print(">> RTC tersinkron via MQTT: "); Serial.println(msg);
      }
    }
  } else if (topik == TOPIC_CMD_SCHEDULE) {
    for (int i = 0; i < 3; i++) {
      String jStr = ambilNilaiJsonString(msg, "j" + String(i));
      int colon = jStr.indexOf(':');
      if (colon > 0) {
        int jamBaru = constrain(jStr.substring(0, colon).toInt(), 0, 23);
        int menBaru = constrain(jStr.substring(colon + 1).toInt(), 0, 59);
        bool aktBaru = (ambilNilaiJsonInt(msg, "a" + String(i), jadwalAktif[i] ? 1 : 0) == 1);
        jadwalJam[i] = jamBaru;
        jadwalMenit[i] = menBaru;
        jadwalAktif[i] = aktBaru;
        prefs.putInt(("jj" + String(i)).c_str(), jamBaru);
        prefs.putInt(("jm" + String(i)).c_str(), menBaru);
        prefs.putBool(("ja" + String(i)).c_str(), aktBaru);
        hariTerakhirJalan[i] = 0;
      }
    }
    Serial.println(">> Jadwal pakan diperbarui & disimpan via MQTT.");
  }
}

void cekKoneksiMQTT(unsigned long sekarang) {
  if (WiFi.status() != WL_CONNECTED) return;
  if (mqttClient.connected()) {
    mqttClient.loop();
    return;
  }
  if (sekarang - waktuReconnectMQTTTerakhir < 5000) return;
  waktuReconnectMQTTTerakhir = sekarang;

  String clientId = "ESP32-KolamNila-" + String((uint32_t)ESP.getEfuseMac(), HEX);
  Serial.print("[MQTT] Menghubungkan ke "); Serial.print(MQTT_BROKER); Serial.print(" ... ");
  if (mqttClient.connect(clientId.c_str())) {
    Serial.println("TERHUBUNG!");
    // Pakai QoS 0 (paling stabil untuk library PubSubClient di HiveMQ)
    mqttClient.subscribe(TOPIC_CMD_FEED);
    mqttClient.subscribe(TOPIC_CMD_SCHEDULE);
    mqttClient.subscribe(TOPIC_CMD_SETTINGS);
    mqttClient.subscribe(TOPIC_CMD_SYNC_RTC);
    Serial.print("[MQTT] Subscribe siap di topik: ");
    Serial.println(TOPIC_CMD_FEED);
  } else {
    Serial.print("Gagal, rc="); Serial.println(mqttClient.state());
  }
}

void kirimDataSensorMQTT() {
  if (!mqttClient.connected()) return;
  String payload = "{";
  payload += "\"suhu\":" + String(suhuTerakhir, 2) + ",";
  payload += "\"ph\":" + String(rataPHTerakhir, 2) + ",";
  payload += "\"kekeruhan\":" + String(ntuTerakhir, 0) + ",";
  payload += "\"sisa_pakan\":" + String(sisaPakanTerakhir, 0) + ",";
  payload += "\"rtc_time\":\"" + waktuRTCString + "\",";
  payload += "\"ip\":\"" + WiFi.localIP().toString() + "\"";
  payload += "}";
  mqttClient.publish(TOPIC_SENSOR, payload.c_str());
}

// ===================== SETUP =====================
void setup() {
  Serial.begin(115200);
  delay(500);

  // ADC pH & Turbidity (rentang penuh ~3.3V)
  analogSetPinAttenuation(PIN_PH, ADC_11db);
  analogSetPinAttenuation(PIN_TURBIDITY, ADC_11db);

  // Ultrasonik
  pinMode(PIN_TRIG, OUTPUT);
  pinMode(PIN_ECHO, INPUT);

  // DS18B20 (resolusi 9-bit ~94 ms untuk sampling tiap 100 ms)
  ds18b20.begin();
  ds18b20.setResolution(9);
  ds18b20.setWaitForConversion(false);
  int jumlah = ds18b20.getDeviceCount();
  Serial.print("Sensor DS18B20 terdeteksi: ");
  Serial.println(jumlah);
  if (jumlah == 0) {
    adaDS18B20 = false;
    Serial.println("Tidak ada sensor DS18B20. Cek kabel & pull-up 4.7k.");
  } else {
    adaDS18B20 = true;
    ds18b20.requestTemperatures();
  }

  // RTC DS3231 (I2C: SDA=GPIO21, SCL=GPIO22)
  Wire.begin(PIN_SDA, PIN_SCL);
  if (!rtc.begin()) {
    adaRTC = false;
    Serial.println("Modul RTC DS3231 tidak terdeteksi! Cek SDA(21)/SCL(22).");
  } else {
    adaRTC = true;
    if (rtc.lostPower()) {
      Serial.println("RTC kehilangan daya, menyetel ke waktu compile...");
      rtc.adjust(DateTime(F(__DATE__), F(__TIME__)));
    }
    DateTime now = rtc.now();
    waktuRTCString = formatDuaDigit(now.hour()) + ":" + formatDuaDigit(now.minute()) + ":" + formatDuaDigit(now.second());
    Serial.print("RTC DS3231 aktif! Waktu: "); Serial.println(waktuRTCString);
  }

  // Muat kalibrasi & jadwal tersimpan dari memori ESP32 (NVS)
  prefs.begin("kalibrasi", false);
  voltNetral = prefs.getFloat("voltPH7", DEFAULT_VOLT_NETRAL);
  vAirJernih = prefs.getFloat("vJernih", DEFAULT_V_AIR_JERNIH);
  for (int i = 0; i < 3; i++) {
    jadwalJam[i] = prefs.getInt(("jj" + String(i)).c_str(), jadwalJam[i]);
    jadwalMenit[i] = prefs.getInt(("jm" + String(i)).c_str(), jadwalMenit[i]);
    jadwalAktif[i] = prefs.getBool(("ja" + String(i)).c_str(), jadwalAktif[i]);
  }
  Serial.print("Kalibrasi aktif -> voltNetral pH7: "); Serial.print(voltNetral, 2);
  Serial.print(" V | vAirJernih: "); Serial.print(vAirJernih, 2); Serial.println(" V");

  // WiFi
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid, password);
  Serial.print("Menghubungkan ke WiFi");
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.println();
  Serial.print("WiFi Terhubung! IP ESP32: ");
  Serial.println(WiFi.localIP());
  Serial.println("Perintah Serial: 'p'=beri pakan | 'c'=kalibrasi pH 7 | 'k'=kalibrasi air jernih 0 NTU | 'r'=reset kalibrasi");

  // MQTT (keepalive & timeout lebih responsif)
  mqttClient.setServer(MQTT_BROKER, MQTT_PORT);
  mqttClient.setBufferSize(512);
  mqttClient.setKeepAlive(10);
  mqttClient.setSocketTimeout(5);
  mqttClient.setCallback(onMqttMessage);

  // Servo Pakan di-attach TERAKHIR (setelah WiFi/sensor/I2C) sama persis dengan Tes_Servo.ino
  servoPakan.attach(PIN_SERVO);
  servoPakan.write(SUDUT_AWAL);
  Serial.println("Servo siap di GPIO 13 (posisi awal 80° - TUTUP).");
}

// ===================== LOOP UTAMA =====================
void loop() {
  unsigned long sekarang = millis();
  cekKoneksiMQTT(sekarang);

  // Jalankan perintah beri pakan dari MQTT di luar callback PubSubClient
  if (perintahFeedDariMQTT) {
    perintahFeedDariMQTT = false;
    mulaiBeriPakan("Web/MQTT");
  }

  // 0. Perintah Serial & update servo non-blocking
  if (Serial.available()) {
    char perintah = Serial.read();
    if (perintah == 'p' || perintah == 'P') {
      mulaiBeriPakan("Serial");
    } else if (perintah == 'c' || perintah == 'C') {
      if (rataVoltPHTerakhir > 0.1) {
        voltNetral = rataVoltPHTerakhir;
        prefs.putFloat("voltPH7", voltNetral);
        Serial.print(">> Kalibrasi pH 7.0 tersimpan! voltNetral = ");
        Serial.print(voltNetral, 3); Serial.println(" V");
      } else {
        Serial.println(">> Tunggu 1 detik dulu hingga data pH terbaca.");
      }
    } else if (perintah == 'k' || perintah == 'K') {
      if (vMentahTurbTerakhir > 0.1) {
        vAirJernih = vMentahTurbTerakhir;
        prefs.putFloat("vJernih", vAirJernih);
        Serial.print(">> Kalibrasi air jernih (0 NTU) tersimpan! vAirJernih = ");
        Serial.print(vAirJernih, 3); Serial.println(" V");
      } else {
        Serial.println(">> Tunggu 1 detik dulu hingga data turbidity terbaca.");
      }
    } else if (perintah == 'r' || perintah == 'R') {
      voltNetral = DEFAULT_VOLT_NETRAL;
      vAirJernih = DEFAULT_V_AIR_JERNIH;
      prefs.putFloat("voltPH7", voltNetral);
      prefs.putFloat("vJernih", vAirJernih);
      Serial.println(">> Kalibrasi di-reset ke nilai default.");
    }
  }

  // 1. AMBIL DATA SEMUA SENSOR SETIAP 100 ms
  if (sekarang - waktuBacaTerakhir >= intervalBaca) {
    waktuBacaTerakhir = sekarang;

    // a) pH (analogReadMilliVolts terkalibrasi pabrik ESP32, cepat agar tidak ganggu MQTT)
    long mvSumPH = 0;
    const int sampleCountPH = 20;
    for (int i = 0; i < sampleCountPH; i++) {
      mvSumPH += analogReadMilliVolts(PIN_PH);
      delayMicroseconds(200);
    }
    float voltPH = ((float)mvSumPH / sampleCountPH) / 1000.0;
    float ph = constrain(7.0 + ((voltNetral - voltPH) / sensitivitas), 0.0, 14.0);
    totalVoltPH += voltPH;
    totalPH += ph;
    jumlahDataPH++;

    // b) Turbidity (10 sampel per 100 ms -> ~100 sampel/detik)
    for (int i = 0; i < 10; i++) {
      totalMvTurbidity += analogReadMilliVolts(PIN_TURBIDITY);
      delayMicroseconds(200);
    }
    jumlahSampelTurbidity += 10;

    // c) Ultrasonik Sisa Pakan (timeout 12 ms = maks ~200 cm, tidak menghambat MQTT)
    digitalWrite(PIN_TRIG, LOW);
    delayMicroseconds(2);
    digitalWrite(PIN_TRIG, HIGH);
    delayMicroseconds(10);
    digitalWrite(PIN_TRIG, LOW);

    unsigned long duration = pulseIn(PIN_ECHO, HIGH, 12000UL);
    if (duration > 0) {
      float distanceCm = duration * SOUND_SPEED / 2.0;
      totalJarak += distanceCm;
      jumlahDataJarak++;
    }

    // d) Suhu DS18B20 (non-blocking 9-bit ~94 ms)
    if (adaDS18B20 && ds18b20.isConversionComplete()) {
      float suhuC = ds18b20.getTempCByIndex(0);
      if (suhuC != DEVICE_DISCONNECTED_C) {
        totalSuhu += suhuC;
        jumlahDataSuhu++;
      }
      ds18b20.requestTemperatures();
    }

    // Proses pesan MQTT segera setelah sampling
    if (mqttClient.connected()) mqttClient.loop();
  }

  // 2. RATA-RATA, CEK JADWAL RTC, & TAMPILKAN DI SERIAL SETIAP 1 DETIK
  if (sekarang - waktuTampilTerakhir >= intervalTampil) {
    waktuTampilTerakhir = sekarang;

    Serial.print("---------- DATA RATA-RATA 1 DETIK [MQTT: ");
    Serial.print(mqttClient.connected() ? "OK" : "PUTUS");
    Serial.println("] ----------");

    // RTC & Jadwal Otomatis
    if (adaRTC) {
      DateTime now = rtc.now();
      waktuRTCString = formatDuaDigit(now.hour()) + ":" + formatDuaDigit(now.minute()) + ":" + formatDuaDigit(now.second());
      Serial.print("Waktu RTC: ");
      Serial.print(formatDuaDigit(now.day())); Serial.print("/");
      Serial.print(formatDuaDigit(now.month())); Serial.print("/");
      Serial.print(now.year()); Serial.print(" ");
      Serial.println(waktuRTCString);

      long kodeHari = (long)now.year() * 10000L + (long)now.month() * 100L + (long)now.day();
      for (int i = 0; i < 3; i++) {
        if (jadwalAktif[i] && now.hour() == jadwalJam[i] && now.minute() == jadwalMenit[i] && hariTerakhirJalan[i] != kodeHari) {
          hariTerakhirJalan[i] = kodeHari;
          Serial.print(">> Jadwal pakan otomatis terpicu (");
          Serial.print(formatJamMenit(jadwalJam[i], jadwalMenit[i]));
          Serial.println(")");
          mulaiBeriPakan("Jadwal");
        }
      }
    }

    // Suhu
    if (jumlahDataSuhu > 0) {
      suhuTerakhir = totalSuhu / jumlahDataSuhu;
      Serial.print("Suhu ("); Serial.print(jumlahDataSuhu); Serial.print(" sampel): ");
      Serial.print(suhuTerakhir, 2); Serial.println(" °C");
      totalSuhu = 0.0;
      jumlahDataSuhu = 0;
    } else if (adaDS18B20) {
      Serial.println("Suhu: gagal membaca DS18B20.");
    }

    // pH
    if (jumlahDataPH > 0) {
      rataVoltPHTerakhir = totalVoltPH / jumlahDataPH;
      rataPHTerakhir = totalPH / jumlahDataPH;
      Serial.print("pH ("); Serial.print(jumlahDataPH); Serial.print(" sampel): ");
      Serial.print(rataPHTerakhir, 1); Serial.print(" | Volt: ");
      Serial.print(rataVoltPHTerakhir, 2); Serial.println(" V");
      totalVoltPH = 0.0;
      totalPH = 0.0;
      jumlahDataPH = 0;
    }

    // Turbidity
    if (jumlahSampelTurbidity > 0) {
      float rataMv = (float)totalMvTurbidity / jumlahSampelTurbidity;
      vMentahTurbTerakhir = (rataMv / 1000.0) * (R1_TURB + R2_TURB) / R2_TURB;
      ntuTerakhir = hitungNTU(vMentahTurbTerakhir);
      Serial.print("Turbidity ("); Serial.print(jumlahSampelTurbidity); Serial.print(" sampel): ");
      Serial.print(ntuTerakhir, 0); Serial.print(" NTU | V mentah: ");
      Serial.print(vMentahTurbTerakhir, 2); Serial.print(" V | Status: ");
      Serial.println(getStatusTurbidity(ntuTerakhir));
      totalMvTurbidity = 0;
      jumlahSampelTurbidity = 0;
    }

    // Ultrasonik Sisa Pakan
    if (jumlahDataJarak > 0) {
      rataJarakTerakhir = totalJarak / jumlahDataJarak;
      sisaPakanTerakhir = constrain(((JARAK_KOSONG - rataJarakTerakhir) / (JARAK_KOSONG - JARAK_PENUH)) * 100.0, 0.0, 100.0);
      Serial.print("Pakan ("); Serial.print(jumlahDataJarak); Serial.print(" sampel): ");
      Serial.print((int)sisaPakanTerakhir); Serial.print(" % | Jarak: ");
      Serial.print(rataJarakTerakhir, 1); Serial.println(" cm");
      totalJarak = 0.0;
      jumlahDataJarak = 0;
    } else {
      Serial.println("Ultrasonik: tidak terbaca (cek kabel).");
    }
  }

  // 3. KIRIM DATA SENSOR KE PYTHON FLASK/MYSQL VIA MQTT SETIAP 5 DETIK
  if (sekarang - waktuKirimMQTTTerakhir >= intervalKirimMQTT) {
    waktuKirimMQTTTerakhir = sekarang;
    kirimDataSensorMQTT();
  }
}
