#include "captive_portal.h"
#ifdef USE_CAPTIVE_PORTAL
#include "esphome/core/log.h"
#include "esphome/core/application.h"
#include "esphome/components/wifi/wifi_component.h"
#include "captive_index.h"
#ifdef CAPTIVE_PORTAL_WIFI_ONLY
#include "wifi_only_index.h"
#endif

namespace esphome {
namespace captive_portal {

static const char *const TAG = "captive_portal";

void CaptivePortal::handle_config(AsyncWebServerRequest *request) {
  AsyncResponseStream *stream = request->beginResponseStream("application/json");
  stream->addHeader("cache-control", "public, max-age=0, must-revalidate");
  stream->printf(R"({"mac":"%s","name":"%s","aps":[{})", get_mac_address_pretty().c_str(), App.get_name().c_str());

  for (auto &scan : wifi::global_wifi_component->get_scan_result()) {
    if (scan.get_is_hidden())
      continue;

    // Assumes no " in ssid, possible unicode isses?
    stream->printf(R"(,{"ssid":"%s","rssi":%d,"lock":%d})", scan.get_ssid().c_str(), scan.get_rssi(),
                   scan.get_with_auth());
  }
  stream->print(F("]}"));
  request->send(stream);
}
void CaptivePortal::handle_wifisave(AsyncWebServerRequest *request) {
  std::string ssid = request->arg("ssid").c_str();
  std::string psk = request->arg("psk").c_str();
  ESP_LOGI(TAG, "Captive Portal Requested WiFi Settings Change:");
  ESP_LOGI(TAG, "  SSID='%s'", ssid.c_str());
  ESP_LOGI(TAG, "  Password=" LOG_SECRET("'%s'"), psk.c_str());
  wifi::global_wifi_component->save_wifi_sta(ssid, psk);
  wifi::global_wifi_component->start_scanning();
  request->redirect("/?save");
}

void CaptivePortal::setup() {}
void CaptivePortal::loop() {
#ifdef USE_ARDUINO
  if (!this->active_)
    return;

  if (this->dns_server_ == nullptr) {
#ifdef USE_ESP32
    // ESPHome 2024.12's wifi_soft_ap_ip() returns 0.0.0.0 on this ESP32-C3
    // even though the AP owns 192.168.4.1. Arduino's API reports it correctly.
    network::IPAddress ip(WiFi.softAPIP());
#else
    network::IPAddress ip = wifi::global_wifi_component->wifi_soft_ap_ip();
#endif
    if (!ip.is_set())
      return;

    ESP_LOGI(TAG, "Starting captive DNS on %s", ip.str().c_str());
    this->dns_server_ = make_unique<DNSServer>();
    this->dns_server_->setErrorReplyCode(DNSReplyCode::NoError);
    if (!this->dns_server_->start(53, "*", ip)) {
      ESP_LOGE(TAG, "Failed to start captive DNS");
      this->dns_server_ = nullptr;
      return;
    }
  }

  this->dns_server_->processNextRequest();
#endif
}

void CaptivePortal::start() {
  this->base_->init();
  if (!this->initialized_) {
    this->base_->add_handler(this);
#ifndef CAPTIVE_PORTAL_WIFI_ONLY
    this->base_->add_ota_handler();
#endif
  }

  this->initialized_ = true;
  this->active_ = true;
}

void CaptivePortal::handleRequest(AsyncWebServerRequest *req) {
  if (req->url() == "/config.json") {
    this->handle_config(req);
    return;
  } else if (req->url() == "/wifisave") {
    this->handle_wifisave(req);
    return;
  }

#ifdef CAPTIVE_PORTAL_WIFI_ONLY
  auto *response = req->beginResponse_P(200, "text/html; charset=utf-8",
                                      reinterpret_cast<const uint8_t *>(WIFI_ONLY_INDEX), sizeof(WIFI_ONLY_INDEX) - 1);
#else
  auto *response = req->beginResponse_P(200, "text/html", INDEX_GZ, sizeof(INDEX_GZ));
  response->addHeader("Content-Encoding", "gzip");
#endif
  response->addHeader("Cache-Control", "no-store");
  response->addHeader("Connection", "close");
  req->send(response);
}

CaptivePortal::CaptivePortal(web_server_base::WebServerBase *base) : base_(base) { global_captive_portal = this; }
float CaptivePortal::get_setup_priority() const {
  // Before WiFi
  return setup_priority::WIFI + 1.0f;
}
void CaptivePortal::dump_config() { ESP_LOGCONFIG(TAG, "Captive Portal:"); }

CaptivePortal *global_captive_portal = nullptr;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)

}  // namespace captive_portal
}  // namespace esphome
#endif
