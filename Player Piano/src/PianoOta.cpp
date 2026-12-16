#include "PianoOta.h"
#include "MaintenanceGate.h"

#include <Arduino.h>
#include <Preferences.h>
#include <WiFi.h>
#include <algorithm>
#include <cstring>
#include <esp_app_desc.h>
#include <esp_app_format.h>
#include <esp_https_server.h>
#include <esp_ota_ops.h>
#include <mbedtls/sha256.h>

extern "C" {
#include <mbedtls/constant_time.h>
}

#ifdef PIANO_OTA_PROVISION
#include "OtaProvision.h"
#endif

extern "C" bool verifyRollbackLater() {
  return true;
}

#ifdef PIANO_OTA_PROVISION
#define PIANO_IMAGE_FAMILY "piano-usb-v1"
#else
#define PIANO_IMAGE_FAMILY "piano-ota-v1"
#endif
extern "C" const char piano_ota_image_family[16]
    __attribute__((section(".rodata_custom_desc"), used)) = PIANO_IMAGE_FAMILY;

namespace pianoOta {
namespace {
using State = MaintenanceGate::State;

constexpr size_t digestBytes = 32;
constexpr size_t digestChars = digestBytes * 2;
constexpr size_t descriptorOffset = sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t);
constexpr size_t familyOffset = descriptorOffset + sizeof(esp_app_desc_t);
constexpr char acceptedFamily[sizeof(piano_ota_image_family)] = "piano-ota-v1";
constexpr size_t prefixBytes = familyOffset + sizeof(acceptedFamily);
constexpr uint32_t uploadDeadlineMs = 300000;
constexpr uint32_t verifyDeadlineMs = 60000;

struct Configuration {
  char ssid[33];
  char wifiPassword[65];
  char playbackHost[254];
  uint16_t playbackPort;
  char token[digestChars + 1];
  char certificate[2048];
  char privateKey[1024];
};

// Separate from Configuration so existing OTA images can read the original
// provisioning blob if they are restored by rollback.
struct StaticAddress {
  char address[16];
  char gateway[16];
  char netmask[16];
};

struct BootAttempt {
  uint8_t image[digestBytes];
  uint32_t partitionAddress;
};

Configuration config{};
StaticAddress staticAddress{};
MaintenanceGate gate;
std::atomic<bool> networkReady{false};
std::atomic<bool> webReady{false};
std::atomic<bool> awaitingVerification{false};
std::atomic<const char *> bootStatus{"ready"};
httpd_handle_t server = nullptr;
bool configured = false;
BootAttempt attempt{};
uint32_t verifyStartedAt;

bool decodeDigest(const char *text, uint8_t (&value)[digestBytes]) {
  auto digit = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
  };
  for (size_t i = 0; i < digestBytes; ++i) {
    const int high = digit(text[i * 2]);
    const int low = digit(text[i * 2 + 1]);
    if (high < 0 || low < 0) return false;
    value[i] = static_cast<uint8_t>((high << 4) | low);
  }
  return true;
}

bool validConfiguration() {
  uint8_t token[digestBytes];
  return config.ssid[0] && strnlen(config.ssid, sizeof(config.ssid)) < sizeof(config.ssid) &&
         strnlen(config.wifiPassword, sizeof(config.wifiPassword)) < sizeof(config.wifiPassword) &&
         strnlen(config.playbackHost, sizeof(config.playbackHost)) < sizeof(config.playbackHost) &&
         config.playbackPort && strnlen(config.token, sizeof(config.token)) == digestChars &&
         decodeDigest(config.token, token) &&
         config.certificate[0] && strnlen(config.certificate, sizeof(config.certificate)) < sizeof(config.certificate) &&
         config.privateKey[0] && strnlen(config.privateKey, sizeof(config.privateKey)) < sizeof(config.privateKey);
}

bool authenticated(httpd_req_t *request) {
  char token[digestChars + 1];
  return httpd_req_get_hdr_value_len(request, "X-Piano-Token") == digestChars &&
         httpd_req_get_hdr_value_str(request, "X-Piano-Token", token, sizeof(token)) == ESP_OK &&
         mbedtls_ct_memcmp(token, config.token, digestChars) == 0;
}

void setResponseHeaders(httpd_req_t *request) {
  httpd_resp_set_hdr(request, "Cache-Control", "no-store");
  httpd_resp_set_hdr(request, "X-Content-Type-Options", "nosniff");
  httpd_resp_set_hdr(request, "X-Frame-Options", "DENY");
}

esp_err_t reject(httpd_req_t *request, const char *status, const char *message) {
  setResponseHeaders(request);
  httpd_resp_set_status(request, status);
  httpd_resp_set_type(request, "text/plain");
  httpd_resp_sendstr(request, message);
  return ESP_FAIL;  // Close the connection even if its request body was unread.
}

constexpr char updatePage[] = R"html(<!doctype html>
<html lang="en"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Player Piano firmware</title>
<style>
body{font:1rem system-ui,sans-serif;max-width:36rem;margin:3rem auto;padding:0 1rem;color:#171c23}
form{display:grid;gap:.8rem}label{display:grid;gap:.25rem}input,button{font:inherit}button{justify-self:start}
</style>
<h1>Player Piano firmware</h1>
<p id="version"></p>
<form id="upload">
<label>Firmware image<input type="file" id="firmware" accept=".bin" required></label>
<label>Update token<input id="token" autocomplete="off" required minlength="64" maxlength="64" type="password"></label>
<button id="submit">Install and restart</button>
</form>
<p id="status" role="status"></p>
<script>
const form = document.querySelector('#upload');
const message = document.querySelector('#status');
const version = document.querySelector('#version');
async function readStatus() {
  const response = await fetch('/status', {cache: 'no-store'});
  if (!response.ok) throw new Error('Unable to read device status');
  const state = await response.json();
  version.textContent = 'Running image ' + state.image + ' · ' + state.result;
  return state;
}
readStatus().catch(error => message.textContent = error.message);
form.onsubmit = async event => {
  event.preventDefault();
  const file = document.querySelector('#firmware').files[0];
  if (!file || !confirm('Install this image and restart the piano?')) return;
  const button = document.querySelector('#submit');
  button.disabled = true;
  message.textContent = 'Checking image…';
  try {
    if (file.size > 1310720) throw new Error('Image exceeds the application slot');
    const digest = await crypto.subtle.digest('SHA-256', await file.arrayBuffer());
    const hex = Array.from(new Uint8Array(digest), byte => byte.toString(16).padStart(2, '0')).join('');
    message.textContent = 'Uploading firmware…';
    const response = await fetch('/firmware', {method: 'POST', body: file,
      headers: {'Content-Type': 'application/octet-stream',
        'X-Piano-Token': document.querySelector('#token').value, 'X-Piano-SHA256': hex}});
    if (!response.ok) throw new Error(await response.text());
    const next = (await response.json()).image;
    message.textContent = 'Restarting piano…';
    for (let seconds = 0; seconds < 90; seconds += 2) {
      await new Promise(resolve => setTimeout(resolve, 2000));
      const state = await readStatus().catch(() => null);
      if (!state || state.result === 'verifying') continue;
      if (state.image === next && state.result === 'confirmed') {
        message.textContent = 'Update confirmed.';
        return;
      }
      if (state.result === 'previous image retained') throw new Error('The previous image is running.');
    }
    throw new Error('The piano has not confirmed the update. Check device status before retrying.');
  } catch (error) {
    message.textContent = error.message;
  } finally {
    document.querySelector('#token').value = '';
    button.disabled = false;
  }
};
</script>
</html>)html";

void encodeImage(const uint8_t *digest, char (&text)[17]) {
  constexpr char hex[] = "0123456789abcdef";
  for (size_t i = 0; i < 8; ++i) {
    text[2 * i] = hex[digest[i] >> 4];
    text[2 * i + 1] = hex[digest[i] & 0xf];
  }
  text[16] = '\0';
}

esp_err_t showPage(httpd_req_t *request) {
  setResponseHeaders(request);
  httpd_resp_set_type(request, "text/html; charset=utf-8");
  return httpd_resp_send(request, updatePage, sizeof(updatePage) - 1);
}

esp_err_t sendStatus(httpd_req_t *request) {
  char image[17];
  encodeImage(esp_app_get_description()->app_elf_sha256, image);
  const char *result = bootStatus.load();
  if (gate.state() == State::Fault) result = "actuator fault";
  else if (gate.blocksInput()) result = "maintenance";
  char json[96];
  snprintf(json, sizeof(json), "{\"image\":\"%s\",\"result\":\"%s\"}", image, result);
  setResponseHeaders(request);
  httpd_resp_set_type(request, "application/json");
  return httpd_resp_sendstr(request, json);
}

bool receiveBytes(httpd_req_t *request, char *buffer, size_t length, uint32_t started) {
  while (length && millis() - started < uploadDeadlineMs) {
    const int received = httpd_req_recv(request, buffer, length);
    if (received <= 0) return false;
    buffer += received;
    length -= received;
  }
  return length == 0;
}

bool requestMaintenance() {
  if (!gate.transition(State::Idle, State::Requested)) return false;
  const uint32_t started = millis();
  while (gate.state() == State::Requested || gate.state() == State::Preparing) {
    if (millis() - started >= 3000) {
      if (gate.transition(State::Requested, State::Idle)) return false;
      if (gate.transition(State::Preparing, State::Recover)) return false;
    }
    delay(1);
  }
  if (gate.state() == State::Granted) return true;
  gate.transition(State::Rejected, State::Idle);
  return false;
}

bool recordAttempt(const esp_partition_t *partition, const esp_app_desc_t &description) {
  BootAttempt next{};
  memcpy(next.image, description.app_elf_sha256, sizeof(next.image));
  next.partitionAddress = partition->address;
  Preferences storage;
  return storage.begin("piano-ota") &&
         storage.putBytes("attempt", &next, sizeof(next)) == sizeof(next);
}

// Once maintenance is granted, every exit leaves flash in a known state
// before asking the actuator loop to restore playback.
esp_err_t receiveImage(httpd_req_t *request, const esp_partition_t *partition,
                       const uint8_t (&expected)[digestBytes],
                       const char *prefix, const esp_app_desc_t &description, uint32_t started) {
  esp_ota_handle_t handle;
  esp_err_t result = esp_ota_begin(partition, OTA_WITH_SEQUENTIAL_WRITES, &handle);
  if (result != ESP_OK) return result;

  mbedtls_sha256_context sha;
  mbedtls_sha256_init(&sha);
  mbedtls_sha256_starts(&sha, 0);
  mbedtls_sha256_update(&sha, reinterpret_cast<const uint8_t *>(prefix), prefixBytes);
  result = esp_ota_write(handle, prefix, prefixBytes);
  char buffer[2048];
  size_t remaining = request->content_len - prefixBytes;
  while (result == ESP_OK && remaining) {
    const size_t length = std::min(remaining, sizeof(buffer));
    if (!receiveBytes(request, buffer, length, started)) {
      result = ESP_ERR_TIMEOUT;
      break;
    }
    mbedtls_sha256_update(&sha, reinterpret_cast<const uint8_t *>(buffer), length);
    result = esp_ota_write(handle, buffer, length);
    remaining -= length;
  }

  uint8_t actual[digestBytes];
  mbedtls_sha256_finish(&sha, actual);
  mbedtls_sha256_free(&sha);
  if (result == ESP_OK && mbedtls_ct_memcmp(expected, actual, sizeof(actual)) != 0)
    result = ESP_ERR_INVALID_CRC;
  if (result != ESP_OK) {
    esp_ota_abort(handle);
    return result;
  }
  result = esp_ota_end(handle);
  if (result != ESP_OK) return result;
  if (!recordAttempt(partition, description)) return ESP_FAIL;
  return esp_ota_set_boot_partition(partition);
}

esp_err_t upload(httpd_req_t *request) {
  if (!authenticated(request)) return reject(request, "403 Forbidden", "Invalid update token.");
  if (awaitingVerification.load())
    return reject(request, "409 Conflict", "The running image is being verified.");

  const esp_partition_t *partition = esp_ota_get_next_update_partition(nullptr);
  if (!partition || partition == esp_ota_get_running_partition())
    return reject(request, "503 Service Unavailable", "No inactive OTA application slot.");
  if (request->content_len < prefixBytes || request->content_len > partition->size)
    return reject(request, "413 Payload Too Large", "Firmware size is outside the application slot limits.");

  char hash[digestChars + 1];
  uint8_t expected[digestBytes];
  if (httpd_req_get_hdr_value_len(request, "X-Piano-SHA256") != digestChars ||
      httpd_req_get_hdr_value_str(request, "X-Piano-SHA256", hash, sizeof(hash)) != ESP_OK ||
      !decodeDigest(hash, expected))
    return reject(request, "400 Bad Request", "A SHA-256 digest is required.");

  const uint32_t started = millis();
  char prefix[prefixBytes];
  if (!receiveBytes(request, prefix, sizeof(prefix), started))
    return reject(request, "408 Request Timeout", "Firmware upload interrupted.");

  esp_image_header_t header;
  esp_app_desc_t description;
  memcpy(&header, prefix, sizeof(header));
  memcpy(&description, prefix + descriptorOffset, sizeof(description));
  if (header.magic != ESP_IMAGE_HEADER_MAGIC || header.chip_id != ESP_CHIP_ID_ESP32 ||
      description.magic_word != ESP_APP_DESC_MAGIC_WORD ||
      memcmp(prefix + familyOffset, acceptedFamily, sizeof(acceptedFamily)) != 0)
    return reject(request, "400 Bad Request", "Select an OTA-compatible Player Piano ESP32 image.");

  if (mbedtls_ct_memcmp(description.app_elf_sha256, esp_app_get_description()->app_elf_sha256,
                       sizeof(description.app_elf_sha256)) == 0)
    return reject(request, "409 Conflict", "This firmware image is already running.");

  if (!requestMaintenance())
    return reject(request, "409 Conflict", "Piano busy or actuator checks failed. Check status and retry when idle.");

  const esp_err_t result = receiveImage(request, partition, expected, prefix, description, started);
  if (result != ESP_OK) {
    Serial.printf("OTA upload failed: %s\n", esp_err_to_name(result));
    gate.transition(State::Granted, State::Recover);
    return reject(request, "422 Unprocessable Content", "Image rejected or transfer interrupted. The running image was retained.");
  }

  char image[17];
  encodeImage(description.app_elf_sha256, image);
  char json[40];
  snprintf(json, sizeof(json), "{\"image\":\"%s\"}", image);
  setResponseHeaders(request);
  httpd_resp_set_status(request, "202 Accepted");
  httpd_resp_set_type(request, "application/json");
  httpd_resp_sendstr(request, json);
  delay(250);
  esp_restart();
  return ESP_OK;
}

void startServer() {
  httpd_ssl_config_t settings = HTTPD_SSL_CONFIG_DEFAULT();
  settings.port_secure = 8443;
  settings.httpd.core_id = 0;
  settings.httpd.stack_size = 10240;
  settings.httpd.max_open_sockets = 3;
  settings.httpd.lru_purge_enable = true;
  settings.httpd.recv_wait_timeout = 5;
  settings.httpd.send_wait_timeout = 5;
  settings.servercert = reinterpret_cast<const uint8_t *>(config.certificate);
  settings.servercert_len = strlen(config.certificate) + 1;
  settings.prvtkey_pem = reinterpret_cast<const uint8_t *>(config.privateKey);
  settings.prvtkey_len = strlen(config.privateKey) + 1;

  esp_err_t result = httpd_ssl_start(&server, &settings);
  if (result == ESP_OK) {
    const httpd_uri_t handlers[] = {
      { .uri = "/", .method = HTTP_GET, .handler = showPage },
      { .uri = "/status", .method = HTTP_GET, .handler = sendStatus },
      { .uri = "/firmware", .method = HTTP_POST, .handler = upload },
    };
    for (const auto &handler : handlers) {
      result = httpd_register_uri_handler(server, &handler);
      if (result != ESP_OK) break;
    }
  }
  if (result != ESP_OK) {
    if (server) httpd_ssl_stop(server);
    server = nullptr;
    Serial.printf("OTA HTTPS listener failed: %s\n", esp_err_to_name(result));
  } else {
    webReady.store(true);
    Serial.println("OTA HTTPS listener available on port 8443.");
  }
}
}  // namespace

void loadConfiguration() {
  Preferences storage;
  if (storage.begin("piano-ota", true)) {
    storage.getBytes("configuration", &config, sizeof(config));
    if (storage.getBytesLength("static-ipv4") == sizeof(staticAddress))
      storage.getBytes("static-ipv4", &staticAddress, sizeof(staticAddress));
    storage.getBytes("attempt", &attempt, sizeof(attempt));
    storage.end();
  }

#ifdef PIANO_OTA_PROVISION
  static constexpr Configuration provisioned = [] {
    Configuration settings{
      PIANO_WIFI_SSID, PIANO_WIFI_PASSWORD, PIANO_SERVER_HOST, PIANO_SERVER_PORT, {}, {}, {}
    };
    static_assert(sizeof(PIANO_OTA_TOKEN) == sizeof(settings.token));
    static_assert(sizeof(PIANO_OTA_CERTIFICATE) <= sizeof(settings.certificate));
    static_assert(sizeof(PIANO_OTA_PRIVATE_KEY) <= sizeof(settings.privateKey));
    std::copy_n(PIANO_OTA_TOKEN, sizeof(PIANO_OTA_TOKEN), settings.token);
    std::copy_n(PIANO_OTA_CERTIFICATE, sizeof(PIANO_OTA_CERTIFICATE), settings.certificate);
    std::copy_n(PIANO_OTA_PRIVATE_KEY, sizeof(PIANO_OTA_PRIVATE_KEY), settings.privateKey);
    return settings;
  }();
  if (memcmp(&config, &provisioned, sizeof(config)) != 0) {
    if (!storage.begin("piano-ota") ||
        storage.putBytes("configuration", &provisioned, sizeof(provisioned)) != sizeof(provisioned)) {
      Serial.println("Unable to save OTA configuration.");
    } else {
      config = provisioned;
      Serial.println("OTA configuration saved.");
    }
    storage.end();
  }
#ifdef PIANO_OTA_STATIC_IP
  constexpr StaticAddress provisionedAddress{
    PIANO_OTA_STATIC_IP, PIANO_OTA_GATEWAY, PIANO_OTA_NETMASK
  };
#else
  constexpr StaticAddress provisionedAddress{};
#endif
  if (memcmp(&staticAddress, &provisionedAddress, sizeof(staticAddress)) != 0) {
    if (storage.begin("piano-ota") &&
        storage.putBytes("static-ipv4", &provisionedAddress, sizeof(provisionedAddress)) ==
          sizeof(provisionedAddress)) {
      staticAddress = provisionedAddress;
    } else {
      Serial.println("Unable to save the provisioned IPv4 settings.");
    }
    storage.end();
  }
#endif

  configured = validConfiguration();
  const esp_partition_t *running = esp_ota_get_running_partition();
  esp_ota_img_states_t state;
  if (esp_ota_get_state_partition(running, &state) == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY) {
    awaitingVerification.store(true);
    bootStatus.store("verifying");
    verifyStartedAt = millis();
  } else if (attempt.partitionAddress) {
    const bool matches = attempt.partitionAddress == running->address &&
      memcmp(attempt.image, esp_app_get_description()->app_elf_sha256, sizeof(attempt.image)) == 0;
    bootStatus.store(matches ? "confirmed" : "previous image retained");
  }
}

bool configureWifiAddress() {
  if (!staticAddress.address[0]) return true;
  IPAddress address, gateway, netmask;
  return strnlen(staticAddress.address, sizeof(staticAddress.address)) < sizeof(staticAddress.address) &&
         strnlen(staticAddress.gateway, sizeof(staticAddress.gateway)) < sizeof(staticAddress.gateway) &&
         strnlen(staticAddress.netmask, sizeof(staticAddress.netmask)) < sizeof(staticAddress.netmask) &&
         address.fromString(staticAddress.address) && gateway.fromString(staticAddress.gateway) &&
         netmask.fromString(staticAddress.netmask) && WiFi.config(address, gateway, netmask, gateway);
}

const char *wifiSsid() { return configured ? config.ssid : ""; }
const char *wifiPassword() { return configured ? config.wifiPassword : ""; }
const char *playbackHost() {
  if (!configured) return "";
#ifdef PIANO_LOCAL_CALIBRATION_SERVER
  // Trial branches connect to the calibration server running on this PC.
  return "192.168.0.38";
#else
  return config.playbackHost;
#endif
}
unsigned playbackPort() { return configured ? config.playbackPort : 1234; }

void networkConnected(bool connected) {
  networkReady.store(connected);
  if (connected && configured && !server) startServer();
}

bool poll(bool (*idle)(), bool (*prepare)(), bool (*restore)(), bool boardsReady) {
  if (awaitingVerification.load()) {
    const esp_partition_t *running = esp_ota_get_running_partition();
    const bool imageMatches = attempt.partitionAddress == running->address &&
      memcmp(attempt.image, esp_app_get_description()->app_elf_sha256, sizeof(attempt.image)) == 0;
    if (boardsReady && imageMatches && networkReady.load() && webReady.load()) {
      if (esp_ota_mark_app_valid_cancel_rollback() == ESP_OK) {
        bootStatus.store("confirmed");
        awaitingVerification.store(false);
        return false;
      }
    }
    if (!boardsReady || !imageMatches || millis() - verifyStartedAt >= verifyDeadlineMs) {
      Serial.println("OTA first-boot checks failed. Rolling back.");
      esp_ota_mark_app_invalid_rollback_and_reboot();
      esp_restart();
    }
    return true;
  }

  if (gate.state() == State::Requested) {
    if (!boardsReady || !idle()) {
      gate.transition(State::Requested, State::Rejected);
    } else if (gate.transition(State::Requested, State::Preparing)) {
      const bool ready = prepare();
      gate.transition(State::Preparing, ready ? State::Granted : State::Fault);
    }
  } else if (gate.state() == State::Recover) {
    const bool ready = restore();
    gate.transition(State::Recover, ready ? State::Idle : State::Fault);
  }
  return gate.blocksInput();
}

bool blocksInput() {
  return awaitingVerification.load() || gate.blocksInput();
}
}  // namespace pianoOta
