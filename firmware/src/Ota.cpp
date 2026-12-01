#include "Ota.h"

#include <Update.h>
#include <esp_ota_ops.h>

#ifndef FW_VERSION
#define FW_VERSION "dev"
#endif

// Keep a freshly installed image in "pending verification" until it has
// proven healthy (see tick()); the Arduino core would otherwise accept it
// immediately at boot and the bootloader could never roll it back.
extern "C" bool verifyRollbackLater() { return true; }

namespace ota {

namespace {

constexpr uint32_t HEALTHY_AFTER_MS = 60000;

bool pending = false;       // running image still awaits verification
bool active = false;        // an upload is in progress
bool headerChecked = false;
size_t received = 0;
MarkerScanner scanner(FIRMWARE_MARKER);

const char* stateName(esp_ota_img_states_t state) {
  switch (state) {
    case ESP_OTA_IMG_NEW: return "new";
    case ESP_OTA_IMG_PENDING_VERIFY: return "pending";
    case ESP_OTA_IMG_VALID: return "valid";
    case ESP_OTA_IMG_INVALID: return "invalid";
    case ESP_OTA_IMG_ABORTED: return "aborted";
    default: return "undefined";
  }
}

const esp_partition_t* otherSlot() {
  return esp_ota_get_next_update_partition(nullptr);
}

bool slotHasApp(const esp_partition_t* slot) {
  esp_app_desc_t desc;
  return slot && esp_ota_get_partition_description(slot, &desc) == ESP_OK;
}

}  // namespace

const char* version() { return FW_VERSION; }

void begin() {
  const esp_partition_t* running = esp_ota_get_running_partition();
  esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
  if (running && esp_ota_get_state_partition(running, &state) == ESP_OK)
    pending = state == ESP_OTA_IMG_PENDING_VERIFY;
  const esp_partition_t* invalid = esp_ota_get_last_invalid_partition();
  Serial.printf("[ota] firmware %s (%s, built %s %s) in %s%s\n", FW_VERSION,
                FIRMWARE_MARKER, __DATE__, __TIME__, running ? running->label : "?",
                pending ? ", pending verification" : "");
  if (invalid)
    Serial.printf("[ota] the firmware in %s failed and was rolled back\n", invalid->label);
}

void tick() {
  if (!pending || millis() < HEALTHY_AFTER_MS) return;
  pending = false;
  if (esp_ota_mark_app_valid_cancel_rollback() == ESP_OK)
    Serial.println("[ota] new firmware ran 60 s without problems: marked valid");
}

void status(JsonObject out) {
  out["version"] = FW_VERSION;
  out["built"] = __DATE__ " " __TIME__;
  const esp_partition_t* running = esp_ota_get_running_partition();
  if (running) out["slot"] = running->label;
  out["pending_verification"] = pending;
  const esp_partition_t* invalid = esp_ota_get_last_invalid_partition();
  out["rolled_back"] = invalid != nullptr;
  const esp_partition_t* other = otherSlot();
  esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
  const bool previous = slotHasApp(other) &&
      !(esp_ota_get_state_partition(other, &state) == ESP_OK &&
        (state == ESP_OTA_IMG_INVALID || state == ESP_OTA_IMG_ABORTED));
  out["previous_available"] = previous;
  if (other && esp_ota_get_state_partition(other, &state) == ESP_OK)
    out["previous_state"] = stateName(state);
  out["uploading"] = active;
}

bool uploading() { return active; }

bool uploadBegin(size_t total, String& err) {
  if (active || Update.isRunning()) {
    err = "another firmware upload is in progress";
    return false;
  }
  const esp_partition_t* target = otherSlot();
  if (!target) {
    err = "this flash layout has no second firmware slot; flash once over USB (flash.py)";
    return false;
  }
  if (total && total > target->size) {
    err = "the image is larger than the firmware slot";
    return false;
  }
  if (!Update.begin(total ? total : UPDATE_SIZE_UNKNOWN, U_FLASH)) {
    err = String("cannot start the update: ") + Update.errorString();
    return false;
  }
  active = true;
  headerChecked = false;
  received = 0;
  scanner.reset();
  Serial.printf("[ota] receiving firmware into %s\n", target->label);
  return true;
}

bool uploadWrite(const uint8_t* data, size_t len, String& err) {
  if (!active) {
    err = "no firmware upload in progress";
    return false;
  }
  if (!headerChecked) {
    if (!validImageHeader(data, len, err)) {
      uploadAbort();
      return false;
    }
    headerChecked = true;
  }
  scanner.feed(data, len);
  if (Update.write(const_cast<uint8_t*>(data), len) != len) {
    err = String("flash write failed: ") + Update.errorString();
    uploadAbort();
    return false;
  }
  received += len;
  return true;
}

bool uploadEnd(String& err) {
  if (!active) {
    err = "no firmware upload in progress";
    return false;
  }
  if (!scanner.found()) {
    err = "this is not a Deye Gateway ESP32-S3 Full firmware";
    uploadAbort();
    return false;
  }
  // end(true) checks the image (segments, SHA-256 appended by the build)
  // and selects it for the next boot.
  if (!Update.end(true)) {
    err = String("the image is incomplete or damaged: ") + Update.errorString();
    active = false;
    return false;
  }
  active = false;
  Serial.printf("[ota] firmware received (%u bytes) and verified; reboot to start it\n",
                (unsigned)received);
  return true;
}

void uploadAbort() {
  if (Update.isRunning()) Update.abort();
  active = false;
}

bool selectPrevious(String& err) {
  const esp_partition_t* other = otherSlot();
  esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
  if (!slotHasApp(other) ||
      (esp_ota_get_state_partition(other, &state) == ESP_OK &&
       (state == ESP_OTA_IMG_INVALID || state == ESP_OTA_IMG_ABORTED))) {
    err = "no usable previous firmware";
    return false;
  }
  if (esp_ota_set_boot_partition(other) != ESP_OK) {
    err = "failed to select the previous firmware";
    return false;
  }
  Serial.printf("[ota] previous firmware in %s selected for the next boot\n", other->label);
  return true;
}

}  // namespace ota
