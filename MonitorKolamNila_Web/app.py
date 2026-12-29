import json
import os
import socket
import time
import uuid
from datetime import datetime, timedelta
from flask import Flask, jsonify, render_template, request
import mysql.connector
from mysql.connector import Error
import paho.mqtt.client as mqtt

app = Flask(__name__)

# ===================== KONFIGURASI MYSQL (XAMPP) =====================
DB_CONFIG = {
    "host": os.environ.get("MYSQL_HOST", "127.0.0.1"),
    "port": int(os.environ.get("MYSQL_PORT", "3306")),
    "user": os.environ.get("MYSQL_USER", "root"),
    "password": os.environ.get("MYSQL_PASSWORD", ""),
    "database": os.environ.get("MYSQL_DB", "monitor_kolam_nila"),
}

# ===================== KONFIGURASI MQTT =====================
# Bisa pakai broker publik (broker.hivemq.com) atau Mosquitto lokal (127.0.0.1)
MQTT_BROKER = os.environ.get("MQTT_BROKER", "broker.hivemq.com")
MQTT_PORT = int(os.environ.get("MQTT_PORT", "1883"))
MQTT_PREFIX = os.environ.get("MQTT_PREFIX", "kolamnila/kelompok1")

TOPIC_SENSOR = f"{MQTT_PREFIX}/sensor"
TOPIC_LOG_PAKAN = f"{MQTT_PREFIX}/log_pakan"
TOPIC_CMD_FEED = f"{MQTT_PREFIX}/cmd/feed"
TOPIC_CMD_SCHEDULE = f"{MQTT_PREFIX}/cmd/schedule"
TOPIC_CMD_SETTINGS = f"{MQTT_PREFIX}/cmd/settings"
TOPIC_CMD_SYNC_RTC = f"{MQTT_PREFIX}/cmd/sync_rtc"

mqtt_connected = False
DB_LOG_INTERVAL_SECONDS = 3600  # Simpan riwayat sensor ke MySQL setiap 1 jam (3600 detik)
last_db_log_time = None
latest_live_sensor = None


def get_db(use_db=True):
    cfg = dict(DB_CONFIG)
    if not use_db:
        cfg.pop("database", None)
    return mysql.connector.connect(**cfg)


def init_database():
    """Membuat database dan semua tabel otomatis jika belum ada."""
    conn = get_db(use_db=False)
    cur = conn.cursor()
    cur.execute(
        f"CREATE DATABASE IF NOT EXISTS `{DB_CONFIG['database']}` "
        "CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci"
    )
    conn.commit()
    cur.close()
    conn.close()

    conn = get_db(use_db=True)
    cur = conn.cursor()
    cur.execute("""
        CREATE TABLE IF NOT EXISTS sensor_log (
            id INT AUTO_INCREMENT PRIMARY KEY,
            waktu DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP,
            suhu FLOAT NOT NULL,
            ph FLOAT NOT NULL,
            kekeruhan_ntu FLOAT NOT NULL,
            sisa_pakan FLOAT NOT NULL,
            INDEX idx_waktu (waktu)
        )
    """)
    cur.execute("""
        CREATE TABLE IF NOT EXISTS log_pakan (
            id INT AUTO_INCREMENT PRIMARY KEY,
            waktu DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP,
            sumber VARCHAR(30) NOT NULL,
            hasil VARCHAR(30) NOT NULL DEFAULT 'Berhasil',
            INDEX idx_log_waktu (waktu)
        )
    """)
    cur.execute("""
        CREATE TABLE IF NOT EXISTS jadwal_pakan (
            id INT PRIMARY KEY,
            nama VARCHAR(20) NOT NULL,
            jam VARCHAR(5) NOT NULL,
            aktif TINYINT(1) NOT NULL DEFAULT 1
        )
    """)
    cur.executemany(
        "INSERT IGNORE INTO jadwal_pakan (id, nama, jam, aktif) VALUES (%s, %s, %s, %s)",
        [(0, "Pagi", "07:00", 1), (1, "Siang", "12:00", 1), (2, "Sore", "17:00", 1)],
    )
    cur.execute("""
        CREATE TABLE IF NOT EXISTS pengaturan (
            kunci VARCHAR(50) PRIMARY KEY,
            nilai VARCHAR(100) NOT NULL
        )
    """)
    default_settings = [
        ("suhu_min", "25.0"),
        ("suhu_max", "30.0"),
        ("ph_min", "6.5"),
        ("ph_max", "8.5"),
        ("ntu_max", "100"),
        ("durasi_servo_detik", "3"),
        ("esp32_ip", ""),
        ("esp32_last_seen", ""),
        ("rtc_time", "--:--:--"),
    ]
    cur.executemany(
        "INSERT IGNORE INTO pengaturan (kunci, nilai) VALUES (%s, %s)",
        default_settings,
    )
    conn.commit()
    cur.close()
    conn.close()


def get_settings_dict(cur):
    cur.execute("SELECT kunci, nilai FROM pengaturan")
    return {k: v for k, v in cur.fetchall()}


def set_setting(cur, kunci, nilai):
    cur.execute(
        "INSERT INTO pengaturan (kunci, nilai) VALUES (%s, %s) "
        "ON DUPLICATE KEY UPDATE nilai = VALUES(nilai)",
        (kunci, str(nilai)),
    )


def get_schedules_list(cur):
    cur.execute("SELECT id, nama, jam, aktif FROM jadwal_pakan ORDER BY id ASC")
    return [
        {"id": r[0], "nama": r[1], "jam": r[2], "aktif": bool(r[3])}
        for r in cur.fetchall()
    ]


# ===================== MQTT CLIENT (SUBSCRIBE & PUBLISH) =====================
def on_mqtt_connect(client, userdata, flags, reason_code, properties=None):
    global mqtt_connected
    if reason_code == 0:
        mqtt_connected = True
        print(f"[MQTT] Terhubung ke {MQTT_BROKER}:{MQTT_PORT}")
        client.subscribe([(TOPIC_SENSOR, 0), (TOPIC_LOG_PAKAN, 0)])
        print(f"[MQTT] Subscribe: {TOPIC_SENSOR}, {TOPIC_LOG_PAKAN}")
    else:
        mqtt_connected = False
        print(f"[MQTT] Gagal konek, code={reason_code}")


def on_mqtt_disconnect(client, userdata, flags, reason_code=0, properties=None):
    global mqtt_connected
    mqtt_connected = False
    print(f"[MQTT] Terputus dari broker (reason={reason_code}), mencoba konek ulang...")


def on_mqtt_message(client, userdata, msg):
    global last_db_log_time, latest_live_sensor
    topic = msg.topic
    try:
        payload_str = msg.payload.decode("utf-8", errors="ignore").strip()
        data = json.loads(payload_str)
    except Exception as e:
        print(f"[MQTT] Payload bukan JSON valid di {topic}: {e}")
        return

    now_dt = datetime.now()
    now_str = now_dt.strftime("%Y-%m-%d %H:%M:%S")
    try:
        conn = get_db()
        cur = conn.cursor()
        if topic == TOPIC_SENSOR:
            suhu = float(data.get("suhu", 0))
            ph = float(data.get("ph", 7))
            kekeruhan = float(data.get("kekeruhan", 0))
            sisa_pakan = float(data.get("sisa_pakan", 0))
            rtc_time = str(data.get("rtc_time", "--:--:--"))
            esp_ip = str(data.get("ip", ""))

            # Simpan nilai live di memori agar Dashboard tetap real-time
            latest_live_sensor = {
                "waktu": now_str,
                "suhu": round(suhu, 1),
                "ph": round(ph, 1),
                "kekeruhan": round(kekeruhan, 0),
                "sisa_pakan": round(sisa_pakan, 0),
            }

            # Simpan ke tabel sensor_log MySQL hanya per 1 jam (atau data pertama kali)
            if last_db_log_time is None or (now_dt - last_db_log_time).total_seconds() >= DB_LOG_INTERVAL_SECONDS:
                cur.execute(
                    "INSERT INTO sensor_log (waktu, suhu, ph, kekeruhan_ntu, sisa_pakan) "
                    "VALUES (%s, %s, %s, %s, %s)",
                    (now_str, suhu, ph, kekeruhan, sisa_pakan),
                )
                last_db_log_time = now_dt
                print(f"[MYSQL] Data sensor per-jam tersimpan pada {now_str}")

            set_setting(cur, "esp32_ip", esp_ip)
            set_setting(cur, "esp32_last_seen", now_str)
            set_setting(cur, "rtc_time", rtc_time)
            conn.commit()
        elif topic == TOPIC_LOG_PAKAN:
            sumber = str(data.get("sumber", "Manual"))[:30]
            hasil = str(data.get("hasil", "Berhasil"))[:30]
            cur.execute(
                "INSERT INTO log_pakan (waktu, sumber, hasil) VALUES (%s, %s, %s)",
                (now_str, sumber, hasil),
            )
            conn.commit()
        cur.close()
        conn.close()
    except Error as e:
        print(f"[MYSQL] Gagal simpan data MQTT: {e}")


def create_mqtt_client():
    cid = f"Flask-KolamNila-{uuid.uuid4().hex[:8]}"
    if hasattr(mqtt, "CallbackAPIVersion"):
        client = mqtt.Client(
            mqtt.CallbackAPIVersion.VERSION2,
            client_id=cid,
            protocol=mqtt.MQTTv311,
        )
    else:
        client = mqtt.Client(client_id=cid, protocol=mqtt.MQTTv311)
    client.on_connect = on_mqtt_connect
    client.on_disconnect = on_mqtt_disconnect
    client.on_message = on_mqtt_message
    client.reconnect_delay_set(min_delay=2, max_delay=10)
    return client


mqtt_client = create_mqtt_client()


def start_mqtt():
    try:
        # Paksa resolusi IPv4 agar Windows/hotspot tidak macet mencoba IPv6 ke broker.hivemq.com
        try:
            broker_ip = socket.gethostbyname(MQTT_BROKER)
            print(f"[MQTT] Resolusi IPv4 {MQTT_BROKER} -> {broker_ip}")
        except Exception:
            broker_ip = MQTT_BROKER
        mqtt_client.connect_async(broker_ip, MQTT_PORT, keepalive=30)
        mqtt_client.loop_start()
        print(f"[MQTT] Memulai koneksi ke {broker_ip}:{MQTT_PORT} ...")
    except Exception as e:
        print(f"[MQTT] Gagal memulai MQTT: {e}")


# ===================== HALAMAN WEB UTAMA =====================
@app.route("/")
def index():
    return render_template("index.html")


# ===================== API UNTUK WEB DASHBOARD =====================
@app.route("/api/latest", methods=["GET"])
def api_latest():
    conn = get_db()
    cur = conn.cursor()
    try:
        latest = latest_live_sensor
        if latest is None:
            cur.execute(
                "SELECT waktu, suhu, ph, kekeruhan_ntu, sisa_pakan "
                "FROM sensor_log ORDER BY id DESC LIMIT 1"
            )
            row = cur.fetchone()
            if row:
                latest = {
                    "waktu": row[0].strftime("%Y-%m-%d %H:%M:%S"),
                    "suhu": round(float(row[1]), 1),
                    "ph": round(float(row[2]), 1),
                    "kekeruhan": round(float(row[3]), 0),
                    "sisa_pakan": round(float(row[4]), 0),
                }

        cur.execute(
            "SELECT waktu, suhu, ph, kekeruhan_ntu FROM sensor_log "
            "ORDER BY id DESC LIMIT 20"
        )
        recent = list(reversed(cur.fetchall()))
        chart = {
            "labels": [r[0].strftime("%H:%M:%S") for r in recent],
            "suhu": [round(float(r[1]), 2) for r in recent],
            "ph": [round(float(r[2]), 2) for r in recent],
            "kekeruhan": [round(float(r[3]), 0) for r in recent],
        }

        settings = get_settings_dict(cur)
        schedules = get_schedules_list(cur)

        online = False
        last_seen = settings.get("esp32_last_seen", "")
        if last_seen:
            try:
                dt = datetime.strptime(last_seen, "%Y-%m-%d %H:%M:%S")
                online = (datetime.now() - dt).total_seconds() <= 20
            except ValueError:
                online = False

        return jsonify({
            "latest": latest,
            "chart": chart,
            "settings": settings,
            "schedules": schedules,
            "online": online,
            "mqtt_connected": mqtt_connected,
            "server_time": datetime.now().strftime("%H:%M:%S"),
        })
    finally:
        cur.close()
        conn.close()


@app.route("/api/history", methods=["GET"])
def api_history():
    rng = request.args.get("range", "today")
    conn = get_db()
    cur = conn.cursor()
    try:
        where = ""
        params = []
        if rng == "today":
            where = "WHERE DATE(waktu) = CURDATE()"
        elif rng == "7d":
            where = "WHERE waktu >= %s"
            params.append((datetime.now() - timedelta(days=7)).strftime("%Y-%m-%d %H:%M:%S"))
        elif rng == "30d":
            where = "WHERE waktu >= %s"
            params.append((datetime.now() - timedelta(days=30)).strftime("%Y-%m-%d %H:%M:%S"))

        cur.execute(
            f"SELECT id, waktu, suhu, ph, kekeruhan_ntu, sisa_pakan "
            f"FROM sensor_log {where} ORDER BY id DESC LIMIT 300",
            params,
        )
        rows = cur.fetchall()
        items = [
            {
                "id": r[0],
                "waktu": r[1].strftime("%Y-%m-%d %H:%M:%S"),
                "suhu": round(float(r[2]), 2),
                "ph": round(float(r[3]), 2),
                "kekeruhan": round(float(r[4]), 0),
                "sisa_pakan": round(float(r[5]), 0),
            }
            for r in rows
        ]
        return jsonify({"items": items})
    finally:
        cur.close()
        conn.close()


@app.route("/api/schedule", methods=["GET", "POST"])
def api_schedule():
    conn = get_db()
    cur = conn.cursor()
    try:
        if request.method == "POST":
            payload = request.get_json(silent=True) or {}
            items = payload.get("schedules", [])
            for item in items:
                idx = int(item.get("id", 0))
                jam = str(item.get("jam", "07:00"))[:5]
                aktif = 1 if item.get("aktif", True) else 0
                cur.execute(
                    "UPDATE jadwal_pakan SET jam = %s, aktif = %s WHERE id = %s",
                    (jam, aktif, idx),
                )
            conn.commit()

            schedules = get_schedules_list(cur)
            mqtt_payload = json.dumps({
                "j0": schedules[0]["jam"], "a0": 1 if schedules[0]["aktif"] else 0,
                "j1": schedules[1]["jam"], "a1": 1 if schedules[1]["aktif"] else 0,
                "j2": schedules[2]["jam"], "a2": 1 if schedules[2]["aktif"] else 0,
            })
            mqtt_client.publish(TOPIC_CMD_SCHEDULE, mqtt_payload, qos=0, retain=True)
            return jsonify({"status": "ok", "message": "Jadwal tersimpan & langsung dikirim ke ESP32 via MQTT!"})
        return jsonify({"schedules": get_schedules_list(cur)})
    finally:
        cur.close()
        conn.close()


@app.route("/api/feed_now", methods=["POST"])
def api_feed_now():
    if not mqtt_connected:
        print(f"[MQTT] GAGAL kirim {TOPIC_CMD_FEED}: belum terhubung ke broker!")
        return jsonify({
            "status": "error",
            "message": "Gagal: Flask belum terhubung ke broker MQTT!",
        }), 503
    cmd_id = str(int(time.time() * 1000))
    info = mqtt_client.publish(TOPIC_CMD_FEED, cmd_id, qos=0, retain=False)
    print(f"[MQTT] Publish {TOPIC_CMD_FEED} = '{cmd_id}' (rc={info.rc})")
    return jsonify({
        "status": "ok",
        "message": "Perintah beri pakan terkirim ke ESP32 via MQTT!",
    })


@app.route("/api/feed_logs", methods=["GET"])
def api_feed_logs():
    conn = get_db()
    cur = conn.cursor()
    try:
        cur.execute(
            "SELECT id, waktu, sumber, hasil FROM log_pakan ORDER BY id DESC LIMIT 10"
        )
        logs = [
            {
                "id": r[0],
                "waktu": r[1].strftime("%d/%m/%Y %H:%M:%S"),
                "sumber": r[2],
                "hasil": r[3],
            }
            for r in cur.fetchall()
        ]
        return jsonify({"logs": logs})
    finally:
        cur.close()
        conn.close()


@app.route("/api/settings", methods=["GET", "POST"])
def api_settings():
    conn = get_db()
    cur = conn.cursor()
    try:
        if request.method == "POST":
            payload = request.get_json(silent=True) or {}
            allowed = ["suhu_min", "suhu_max", "ph_min", "ph_max", "ntu_max", "durasi_servo_detik"]
            for k in allowed:
                if k in payload:
                    set_setting(cur, k, payload[k])
            conn.commit()

            if "durasi_servo_detik" in payload:
                durasi_ms = int(float(payload["durasi_servo_detik"]) * 1000)
                mqtt_client.publish(
                    TOPIC_CMD_SETTINGS,
                    json.dumps({"durasi_ms": durasi_ms}),
                    qos=0,
                    retain=True,
                )
            return jsonify({"status": "ok", "message": "Pengaturan disimpan & dikirim via MQTT!"})
        return jsonify({"settings": get_settings_dict(cur)})
    finally:
        cur.close()
        conn.close()


@app.route("/api/sync_rtc", methods=["POST"])
def api_sync_rtc():
    now_str = datetime.now().strftime("%Y-%m-%d %H:%M:%S")
    mqtt_client.publish(TOPIC_CMD_SYNC_RTC, now_str, qos=0, retain=False)
    return jsonify({
        "status": "ok",
        "message": f"Perintah sinkron RTC ({now_str}) langsung dikirim via MQTT!",
    })


if __name__ == "__main__":
    try:
        init_database()
        print("[OK] Database MySQL siap digunakan.")
    except Error as e:
        print(f"[PERINGATAN] Gagal konek ke MySQL: {e}")
        print("Pastikan MySQL di XAMPP sudah di-Start!")

    # use_reloader=False agar koneksi MQTT hanya jalan 1 instance dengan stabil
    start_mqtt()
    port = int(os.environ.get("PORT", "8000"))
    print(f"[WEB] Buka dashboard di: http://localhost:{port}")
    app.run(host="0.0.0.0", port=port, debug=True, use_reloader=False)
