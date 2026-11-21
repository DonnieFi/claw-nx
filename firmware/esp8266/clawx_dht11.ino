/*
 * claw-nx ESP8266 + DHT22 local-LAN sensor firmware (claw-nx-pxl.4)
 *
 * Emits signed compact canonical protocol/v1 sensor_observation UDP frames to QNX 8.0.
 * Operates strictly on local LAN without WAN or NTP dependencies: monotonic timestamps
 * drive freshness/deadlines on QNX, while *_utc uses NTP if synced or uptime ISO-8601.
 */

#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <WiFiUdp.h>
#include <bearssl/bearssl_hmac.h>
#include <DHT.h>
#include <time.h>
#include <math.h>
#include <inttypes.h>

#include "secrets.h"

#define DHT_TYPE DHT22
#define MAX_FRAME_BYTES 2048
#define MAX_CONSECUTIVE_READ_FAILS 3
#define WIFI_RETRY_INTERVAL_MS 15000ULL

static DHT g_dht(DHT_PIN, DHT_TYPE);
static WiFiUDP g_udp;

static char g_boot_id[32];
static uint32_t g_seq = 0;
static uint32_t g_last_millis = 0;
static uint64_t g_mono_high = 0;
static uint64_t g_next_sample_ms = 0;
static uint64_t g_last_wifi_attempt_ms = 0;
static bool g_wifi_started = false;
static uint8_t g_read_fails = 0;

static uint64_t mono_now_ms() {
  uint32_t now = millis();
  if (now < g_last_millis) {
    g_mono_high += (1ULL << 32);
  }
  g_last_millis = now;
  return g_mono_high | (uint64_t)now;
}

/* Avoids %llu / PRIu64 newlib-nano formatting bugs on ESP8266. */
static void format_u64(char *buf, size_t cap, uint64_t val) {
  char tmp[24];
  size_t pos = 0;
  size_t out = 0;
  if (cap == 0) {
    return;
  }
  do {
    tmp[pos++] = (char)('0' + (val % 10ULL));
    val /= 10ULL;
  } while (val > 0ULL && pos < sizeof(tmp));
  while (pos > 0 && out + 1 < cap) {
    buf[out++] = tmp[--pos];
  }
  buf[out] = '\0';
}

static void format_utc_iso(char *buf, size_t cap, uint64_t mono_ms) {
  time_t now = time(nullptr);
  time_t t = (now > 1700000000) ? now : (time_t)(mono_ms / 1000ULL);
  struct tm tm_utc;
  if (gmtime_r(&t, &tm_utc) != nullptr && strftime(buf, cap, "%Y-%m-%dT%H:%M:%SZ", &tm_utc) > 0) {
    return;
  }
  snprintf(buf, cap, "1970-01-01T00:00:00Z");
}

static void format_tenths(char *buf, size_t cap, float value) {
  int32_t tenths = (int32_t)lroundf(value * 10.0f);
  int32_t abs_t = (tenths < 0) ? -tenths : tenths;
  if ((abs_t % 10) == 0) {
    snprintf(buf, cap, "%s%" PRId32, (tenths < 0 && abs_t > 0) ? "-" : "", abs_t / 10);
  } else {
    snprintf(buf, cap, "%s%" PRId32 ".%" PRId32, (tenths < 0) ? "-" : "", abs_t / 10, abs_t % 10);
  }
}

static void hmac_sha256_hex(const char *secret, const char *msg, size_t msg_len, char hex_out[65]) {
  static const char HEX_DIGITS[] = "0123456789abcdef";
  br_hmac_key_context kc;
  br_hmac_context ctx;
  uint8_t digest[32];

  br_hmac_key_init(&kc, &br_sha256_vtable, secret, strlen(secret));
  br_hmac_init(&ctx, &kc, 0);
  br_hmac_update(&ctx, msg, msg_len);
  br_hmac_out(&ctx, digest);

  for (size_t i = 0; i < 32; ++i) {
    hex_out[i * 2] = HEX_DIGITS[(digest[i] >> 4) & 0x0f];
    hex_out[i * 2 + 1] = HEX_DIGITS[digest[i] & 0x0f];
  }
  hex_out[64] = '\0';
}

static void send_observation(bool ok, float temp_c, float hum_pct) {
  static char unsigned_buf[MAX_FRAME_BYTES + 1];
  static char signed_buf[MAX_FRAME_BYTES + 1];
  char utc_iso[32];
  char mono_str[24];
  char temp_str[16];
  char hum_str[16];
  char mac_hex[65];

  if (WiFi.status() != WL_CONNECTED) {
    return;
  }

  uint64_t obs_ms = mono_now_ms();
  format_u64(mono_str, sizeof(mono_str), obs_ms);
  format_utc_iso(utc_iso, sizeof(utc_iso), obs_ms);
  uint32_t next_seq = g_seq + 1;

  int n_uns;
  int n_out;
  if (ok) {
    format_tenths(temp_str, sizeof(temp_str), temp_c);
    format_tenths(hum_str, sizeof(hum_str), hum_pct);

    n_uns = snprintf(
      unsigned_buf,
      sizeof(unsigned_buf),
      "{\"auth\":{\"key_id\":\"%s\",\"scheme\":\"hmac-sha256\"},"
      "\"boot_id\":\"%s\",\"device_id\":\"%s\",\"entity_id\":\"%s\","
      "\"freshness_ttl_ms\":%u,\"kind\":\"sensor_observation\","
      "\"locality\":\"local_lan\",\"location_scope\":\"indoor\","
      "\"observed_mono_ms\":%s,\"observed_utc\":\"%s\","
      "\"peer_id\":\"%s\",\"quality\":\"ok\","
      "\"readings\":{\"humidity_pct\":%s,\"temp_c\":%s},"
      "\"schema_version\":\"1.0.0\",\"sent_mono_ms\":%s,"
      "\"sent_utc\":\"%s\",\"seq\":%" PRIu32 ","
      "\"units\":{\"humidity_pct\":\"%%RH\",\"temp_c\":\"degC\"}}",
      CLAWX_KEY_ID,
      g_boot_id,
      CLAWX_PEER_ID,
      CLAWX_ENTITY_ID,
      (unsigned)FRESHNESS_TTL_MS,
      mono_str,
      utc_iso,
      CLAWX_PEER_ID,
      hum_str,
      temp_str,
      mono_str,
      utc_iso,
      next_seq
    );
  } else {
    n_uns = snprintf(
      unsigned_buf,
      sizeof(unsigned_buf),
      "{\"auth\":{\"key_id\":\"%s\",\"scheme\":\"hmac-sha256\"},"
      "\"boot_id\":\"%s\",\"device_id\":\"%s\",\"entity_id\":\"%s\","
      "\"freshness_ttl_ms\":%u,\"kind\":\"sensor_observation\","
      "\"locality\":\"local_lan\",\"location_scope\":\"indoor\","
      "\"observed_mono_ms\":%s,\"observed_utc\":\"%s\","
      "\"peer_id\":\"%s\",\"quality\":\"unavailable\","
      "\"readings\":{},\"schema_version\":\"1.0.0\","
      "\"sent_mono_ms\":%s,\"sent_utc\":\"%s\","
      "\"seq\":%" PRIu32 ",\"units\":{}}",
      CLAWX_KEY_ID,
      g_boot_id,
      CLAWX_PEER_ID,
      CLAWX_ENTITY_ID,
      (unsigned)FRESHNESS_TTL_MS,
      mono_str,
      utc_iso,
      CLAWX_PEER_ID,
      mono_str,
      utc_iso,
      next_seq
    );
  }

  if (n_uns <= 0 || (size_t)n_uns >= sizeof(unsigned_buf)) {
    return;
  }

  hmac_sha256_hex(CLAWX_HMAC_SECRET, unsigned_buf, (size_t)n_uns, mac_hex);

  if (ok) {
    n_out = snprintf(
      signed_buf,
      sizeof(signed_buf),
      "{\"auth\":{\"key_id\":\"%s\",\"mac\":\"%s\",\"scheme\":\"hmac-sha256\"},"
      "\"boot_id\":\"%s\",\"device_id\":\"%s\",\"entity_id\":\"%s\","
      "\"freshness_ttl_ms\":%u,\"kind\":\"sensor_observation\","
      "\"locality\":\"local_lan\",\"location_scope\":\"indoor\","
      "\"observed_mono_ms\":%s,\"observed_utc\":\"%s\","
      "\"peer_id\":\"%s\",\"quality\":\"ok\","
      "\"readings\":{\"humidity_pct\":%s,\"temp_c\":%s},"
      "\"schema_version\":\"1.0.0\",\"sent_mono_ms\":%s,"
      "\"sent_utc\":\"%s\",\"seq\":%" PRIu32 ","
      "\"units\":{\"humidity_pct\":\"%%RH\",\"temp_c\":\"degC\"}}",
      CLAWX_KEY_ID,
      mac_hex,
      g_boot_id,
      CLAWX_PEER_ID,
      CLAWX_ENTITY_ID,
      (unsigned)FRESHNESS_TTL_MS,
      mono_str,
      utc_iso,
      CLAWX_PEER_ID,
      hum_str,
      temp_str,
      mono_str,
      utc_iso,
      next_seq
    );
  } else {
    n_out = snprintf(
      signed_buf,
      sizeof(signed_buf),
      "{\"auth\":{\"key_id\":\"%s\",\"mac\":\"%s\",\"scheme\":\"hmac-sha256\"},"
      "\"boot_id\":\"%s\",\"device_id\":\"%s\",\"entity_id\":\"%s\","
      "\"freshness_ttl_ms\":%u,\"kind\":\"sensor_observation\","
      "\"locality\":\"local_lan\",\"location_scope\":\"indoor\","
      "\"observed_mono_ms\":%s,\"observed_utc\":\"%s\","
      "\"peer_id\":\"%s\",\"quality\":\"unavailable\","
      "\"readings\":{},\"schema_version\":\"1.0.0\","
      "\"sent_mono_ms\":%s,\"sent_utc\":\"%s\","
      "\"seq\":%" PRIu32 ",\"units\":{}}",
      CLAWX_KEY_ID,
      mac_hex,
      g_boot_id,
      CLAWX_PEER_ID,
      CLAWX_ENTITY_ID,
      (unsigned)FRESHNESS_TTL_MS,
      mono_str,
      utc_iso,
      CLAWX_PEER_ID,
      mono_str,
      utc_iso,
      next_seq
    );
  }

  if (n_out <= 0 || n_out > MAX_FRAME_BYTES) {
    return;
  }

  if (g_udp.beginPacket(QNX_TARGET_IP, QNX_INGRESS_PORT)) {
    g_udp.write((const uint8_t *)signed_buf, (size_t)n_out);
    if (g_udp.endPacket() == 1) {
      g_seq = next_seq;
    }
  }
}

/* Non-blocking rate-limited Wi-Fi reconnect so ESP8266 auto-reconnect backoff is preserved. */
static void maintain_wifi(uint64_t now) {
  if (WiFi.status() == WL_CONNECTED) {
    return;
  }
  if (!g_wifi_started || (now - g_last_wifi_attempt_ms) >= WIFI_RETRY_INTERVAL_MS) {
    g_wifi_started = true;
    g_last_wifi_attempt_ms = now;
    WiFi.begin(WIFI_SSID, WIFI_PASS);
  }
}

void setup() {
  Serial.begin(115200);
  g_dht.begin();
  snprintf(
    g_boot_id,
    sizeof(g_boot_id),
    "esp-%06x-%08x",
    (unsigned)(ESP.getChipId() & 0xffffffu),
    (unsigned)ESP.random()
  );
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  maintain_wifi(mono_now_ms());
  g_next_sample_ms = mono_now_ms();
}

void loop() {
  uint64_t now = mono_now_ms();
  maintain_wifi(now);
  if (now < g_next_sample_ms) {
    delay(50);
    return;
  }
  g_next_sample_ms = now + SAMPLE_INTERVAL_MS;

  float hum = g_dht.readHumidity();
  float temp_c = g_dht.readTemperature(false);
  Serial.printf("DHT temperature_c=%.1f humidity_pct=%.1f\n", temp_c, hum);
  if (!isfinite(hum) || !isfinite(temp_c)) {
    if (g_read_fails < MAX_CONSECUTIVE_READ_FAILS) {
      g_read_fails += 1;
    }
    if (g_read_fails >= MAX_CONSECUTIVE_READ_FAILS) {
      send_observation(false, 0.0f, 0.0f);
    }
    return;
  }

  g_read_fails = 0;
  send_observation(true, temp_c, hum);
}
