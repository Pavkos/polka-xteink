/**
 * @file OtaUpdater.cpp
 * @brief Definitions for OtaUpdater.
 */

#include "OtaUpdater.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <SDCardManager.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <algorithm>

#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "HttpDownloader.h"
#include "polka/Polka.h"
#include "polka/FirmwarePackage.h"
#include "polka/ReleaseKey.h"
#include "mbedtls/pk.h"
#include "mbedtls/sha256.h"
#include "esp_ota_ops.h"
#include "esp_task_wdt.h"
#include "esp_wifi.h"

namespace {
constexpr char latestReleaseUrl[] = "https://api.github.com/repos/Pavkos/polka-xteink/releases/latest";

constexpr size_t kMaxReleaseJsonBytes = 12288;

char* local_buf = nullptr;
int output_len = 0;
size_t local_buf_cap = 0;

extern "C" {
extern esp_err_t esp_crt_bundle_attach(void* conf);
}

/** esp_http_client event handler that accumulates the GitHub release JSON response into local_buf. */
esp_err_t event_handler(esp_http_client_event_t* event) {
  if (event->event_id != HTTP_EVENT_ON_DATA) return ESP_OK;
  if (event->data == nullptr || event->data_len <= 0) return ESP_OK;

  const int chunk = event->data_len;
  const size_t need = static_cast<size_t>(output_len) + static_cast<size_t>(chunk) + 1;

  if (local_buf == nullptr) {
    const int content_len = esp_http_client_get_content_length(event->client);
    const bool chunked = esp_http_client_is_chunked_response(event->client);
    if (!chunked && content_len > 0) {
      if (static_cast<size_t>(content_len) + 1 > kMaxReleaseJsonBytes) {
        INX_SERIAL.printf("[%lu] [OTA] HTTP body too large from Content-Length (%d cap %u)\n", millis(), content_len,
                      static_cast<unsigned>(kMaxReleaseJsonBytes));
        return ESP_ERR_NO_MEM;
      }
      local_buf_cap = static_cast<size_t>(content_len) + 1;
      local_buf = static_cast<char*>(calloc(local_buf_cap, 1));
    } else {
      local_buf_cap = kMaxReleaseJsonBytes;
      local_buf = static_cast<char*>(calloc(local_buf_cap, 1));
    }
    if (local_buf == nullptr) {
      INX_SERIAL.printf("[%lu] [OTA] HTTP body buffer alloc failed (cap %u for need %u)\n", millis(),
                    static_cast<unsigned>(local_buf_cap), static_cast<unsigned>(need));
      return ESP_ERR_NO_MEM;
    }
    output_len = 0;
  }

  if (need > local_buf_cap) {
    if (need > kMaxReleaseJsonBytes) {
      INX_SERIAL.printf("[%lu] [OTA] HTTP body too large (need %u cap %u free %u largest %u)\n", millis(),
                    static_cast<unsigned>(need), static_cast<unsigned>(kMaxReleaseJsonBytes),
                    static_cast<unsigned>(ESP.getFreeHeap()),
                    static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT)));
      return ESP_ERR_NO_MEM;
    }

    size_t ncap = local_buf_cap * 2;
    if (ncap < need) {
      ncap = need;
    }
    if (ncap > kMaxReleaseJsonBytes) {
      ncap = kMaxReleaseJsonBytes;
    }
    char* nb = static_cast<char*>(realloc(local_buf, ncap));
    if (nb == nullptr) {
      INX_SERIAL.printf("[%lu] [OTA] HTTP body buffer realloc failed (cap %u need %u free %u largest %u)\n", millis(),
                    static_cast<unsigned>(ncap), static_cast<unsigned>(need), static_cast<unsigned>(ESP.getFreeHeap()),
                    static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT)));
      return ESP_ERR_NO_MEM;
    }
    local_buf = nb;
    local_buf_cap = ncap;
  }

  memcpy(local_buf + output_len, event->data, static_cast<size_t>(chunk));
  output_len += chunk;
  local_buf[output_len] = '\0';

  if (output_len % 4096 < chunk) {
    esp_task_wdt_reset();
  }

  return ESP_OK;
}
}

// Callers already wait for the result. Keep TLS and all cleanup on the calling task;
// deleting a short-lived TLS task delegates its cleanup to a small system idle stack.
OtaUpdater::OtaUpdaterError OtaUpdater::checkForUpdate() {
  updateAvailable = false;
  latestVersion.clear(); otaUrl.clear(); otaSize = 0; processedSize = 0; totalSize = 0;
#if !FREEINK_DEVICE_X4PRO
  return NO_UPDATE;
#endif
  esp_err_t esp_err;
  JsonDocument doc;

  esp_http_client_config_t client_config = {};
  client_config.url = latestReleaseUrl;
  client_config.event_handler = event_handler;
  client_config.buffer_size = 2048;
  client_config.buffer_size_tx = 1024;
  client_config.timeout_ms = 25000;
  client_config.skip_cert_common_name_check = false;
  client_config.crt_bundle_attach = esp_crt_bundle_attach;
  client_config.keep_alive_enable = false;

  if (local_buf != nullptr) {
    free(local_buf);
    local_buf = nullptr;
  }
  output_len = 0;
  local_buf_cap = 0;

  struct localBufCleaner {
    char** bufPtr;
    ~localBufCleaner() {
      if (*bufPtr) {
        free(*bufPtr);
        *bufPtr = nullptr;
      }
      output_len = 0;
      local_buf_cap = 0;
    }
  } localBufCleaner = {&local_buf};

  esp_http_client_handle_t client_handle = esp_http_client_init(&client_config);
  if (!client_handle) {
    INX_SERIAL.printf("[%lu] [OTA] HTTP Client Handle Failed\n", millis());
    return INTERNAL_UPDATE_ERROR;
  }

  esp_err = esp_http_client_set_header(client_handle, "User-Agent", "Polka-X4-Pro");
  if (esp_err != ESP_OK) {
    INX_SERIAL.printf("[%lu] [OTA] esp_http_client_set_header Failed : %s\n", millis(), esp_err_to_name(esp_err));
    esp_http_client_cleanup(client_handle);
    return INTERNAL_UPDATE_ERROR;
  }

  vTaskDelay(pdMS_TO_TICKS(200));
  esp_task_wdt_reset();

  esp_err = esp_http_client_perform(client_handle);

  esp_task_wdt_reset();
  if (esp_err != ESP_OK) {
    INX_SERIAL.printf("[%lu] [OTA] esp_http_client_perform Failed : %s\n", millis(), esp_err_to_name(esp_err));
    esp_http_client_cleanup(client_handle);
    return HTTP_ERROR;
  }

  const int httpStatus = esp_http_client_get_status_code(client_handle);
  if (httpStatus == 404) {
    INX_SERIAL.printf("[%lu] [OTA] No stable GitHub release found\n", millis());
    esp_http_client_cleanup(client_handle);
    return NO_UPDATE;
  }
  if (httpStatus < 200 || httpStatus >= 300) {
    INX_SERIAL.printf("[%lu] [OTA] GitHub release request returned HTTP %d\n", millis(), httpStatus);
    esp_http_client_cleanup(client_handle);
    return HTTP_ERROR;
  }

  esp_err = esp_http_client_cleanup(client_handle);
  if (esp_err != ESP_OK) {
    INX_SERIAL.printf("[%lu] [OTA] esp_http_client_cleanupp Failed : %s\n", millis(), esp_err_to_name(esp_err));
    return INTERNAL_UPDATE_ERROR;
  }

  if (local_buf == nullptr || output_len <= 0) {
    INX_SERIAL.printf("[%lu] [OTA] Empty HTTP body (len=%d)\n", millis(), output_len);
    return HTTP_ERROR;
  }

  const DeserializationError error = deserializeJson(doc, local_buf);
  if (error) {
    INX_SERIAL.printf("[%lu] [OTA] JSON parse failed: %s\n", millis(), error.c_str());
    return JSON_PARSE_ERROR;
  }

  if (!doc["tag_name"].is<std::string>()) {
    INX_SERIAL.printf("[%lu] [OTA] No tag_name found\n", millis());
    return JSON_PARSE_ERROR;
  }

  if (!doc["assets"].is<JsonArray>()) {
    INX_SERIAL.printf("[%lu] [OTA] No assets found\n", millis());
    return JSON_PARSE_ERROR;
  }

  const std::string tag = doc["tag_name"].as<std::string>();
  if (tag.size() < 2 || tag[0] != 'v' || (doc["prerelease"] | false) || (doc["draft"] | false)) return NO_UPDATE;
  latestVersion = tag.substr(1);
  unsigned parts[3];
  if (!polka::firmware::parseVersion(latestVersion.c_str(), parts)) return JSON_PARSE_ERROR;
  const std::string expectedAssetName = "Polka-X4-Pro-" + latestVersion + ".polka";
  for (JsonObjectConst asset : doc["assets"].as<JsonArrayConst>()) {
    if (asset["name"] != expectedAssetName) continue;
    otaSize = asset["size"] | 0U;
    if (otaSize <= polka::firmware::headerBytes || otaSize > 0x7e0000U + polka::firmware::headerBytes) return PACKAGE_ERROR;
    // Never follow an asset URL supplied by release metadata. Only this product's stable release is a source.
    otaUrl = "https://github.com/Pavkos/polka-xteink/releases/download/" + tag + "/" + expectedAssetName;
    totalSize = otaSize;
    updateAvailable = true;
    break;
  }

  if (!updateAvailable) {
    INX_SERIAL.printf("[%lu] [OTA] No %s asset found\n", millis(), expectedAssetName.c_str());
    return NO_UPDATE;
  }

  INX_SERIAL.printf("[%lu] [OTA] Found update: %s\n", millis(), latestVersion.c_str());
  return OK;
}

/** Check whether the latest known release version is newer than the running firmware. */
bool OtaUpdater::isUpdateNewer() const {
  return updateAvailable && polka::firmware::newer(latestVersion.c_str(), polka::kVersion);
}

/** Return the version string of the latest release found. */
const std::string& OtaUpdater::getLatestVersion() const { return latestVersion; }

/** Download and install the latest update over HTTPS. */
OtaUpdater::OtaUpdaterError OtaUpdater::installUpdate() {
  if (!isUpdateNewer()) return UPDATE_OLDER_ERROR;
  constexpr char temp[] = "/.system/polka-ota.part";
  const auto res = HttpDownloader::downloadToFile(otaUrl, temp, "", "", [this](size_t done, size_t total) {
    processedSize=done; totalSize=otaSize ? otaSize : total; render=true;
  });
  if (res != HttpDownloader::OK) { SdMan.remove(temp); return HTTP_ERROR; }
  const auto install = installPackage(temp, latestVersion.c_str());
  SdMan.remove(temp);
  return install;
}

/** Install a firmware image read from the SD card. */
OtaUpdater::OtaUpdaterError OtaUpdater::installUpdateFromSd(const char* firmwarePath) {
  return installPackage(firmwarePath, nullptr);
}

OtaUpdater::OtaUpdaterError OtaUpdater::installPackage(const char* path, const char* expectedVersion) {
#if !FREEINK_DEVICE_X4PRO
  return PACKAGE_ERROR;
#endif
  using namespace polka::firmware;
  if (!path) return PACKAGE_ERROR;
  FsFile file;
  if (!SdMan.openFileForRead("OTA",path,file)) return HTTP_ERROR;
  const auto* slot = esp_ota_get_next_update_partition(nullptr);
  if (!slot) return INTERNAL_UPDATE_ERROR;
  uint8_t h[headerBytes];
  uint32_t len=0;
  if (file.read(h,sizeof(h)) != sizeof(h) || !decode(h,file.size(),slot->size,len)) return PACKAGE_ERROR;
  const char* version=reinterpret_cast<const char*>(h+8);
  if (expectedVersion && std::strcmp(version,expectedVersion)) return PACKAGE_ERROR;
  uint8_t digest[32];
  mbedtls_pk_context key;
  mbedtls_pk_init(&key);
  int rc = mbedtls_pk_parse_public_key(&key,reinterpret_cast<const uint8_t*>(polkaReleaseKey),sizeof(polkaReleaseKey));
  if (!rc) rc=mbedtls_sha256(h,signedBytes,digest,0);
  if (!rc) rc=mbedtls_pk_verify(&key,MBEDTLS_MD_SHA256,digest,sizeof(digest),h+61,h[60]);
  mbedtls_pk_free(&key);
  if (rc) return PACKAGE_ERROR;
  if (!newer(version,polka::kVersion)) return UPDATE_OLDER_ERROR;

  // The running slot is untouched; boot selection changes only after the signed hash and ESP image both pass.
  esp_ota_handle_t handle=0;
  if (esp_ota_begin(slot,len,&handle)!=ESP_OK) return INTERNAL_UPDATE_ERROR;
  mbedtls_sha256_context hash;
  mbedtls_sha256_init(&hash);
  rc=mbedtls_sha256_starts(&hash,0);
  uint8_t buf[2048];
  processedSize=0; totalSize=len; render=true;
  while (!rc && processedSize<len) {
    const size_t want=std::min<size_t>(sizeof(buf),len-processedSize);
    const int got=file.read(buf,want);
    if (got<=0 || size_t(got)>want) { rc=-1; break; }
    rc=mbedtls_sha256_update(&hash,buf,got);
    if (!rc && esp_ota_write(handle,buf,got)!=ESP_OK) rc=-1;
    processedSize+=got; esp_task_wdt_reset(); vTaskDelay(1);
  }
  if (!rc) rc=mbedtls_sha256_finish(&hash,digest);
  mbedtls_sha256_free(&hash);
  file.close();
  if (rc || std::memcmp(digest,h+28,32)) { esp_ota_abort(handle); return PACKAGE_ERROR; }
  if (esp_ota_end(handle)!=ESP_OK) return PACKAGE_ERROR;
  return esp_ota_set_boot_partition(slot)==ESP_OK ? OK : INTERNAL_UPDATE_ERROR;
}
