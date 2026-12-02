#include "timemore_dot.h"
#include "esphome/core/log.h"

#include <cmath>
#include <esp32-hal-bt.h>
#include <esp_bt.h>
#include <esp_heap_caps.h>

// Root cause of esp_bt_controller_init() failing with ESP_ERR_INVALID_STATE
// (confirmed via esp-idf v5.5's components/bt/controller/esp32/bt.c: that
// error is returned immediately, before the controller status is even
// checked, if the BLE controller's DRAM region was already released) --
// arduino-esp32's initArduino(), which runs before any ESPHome component
// code at all, frees that DRAM back to the heap at boot unless a strong
// definition of bleInUse()/btInUse() overrides its weak default (which
// just returns false). This project's earlier reliance on calling
// btStarted() at runtime (see start_ble_stack_()) turned out to be from an
// older arduino-esp32 core generation's opt-out mechanism and no longer
// works against the core version this ESP-IDF/ESPHome combination pulls
// in -- these are the two mechanisms (old and current) it actually checks,
// as plain strong C symbols so they link regardless of which one a given
// arduino-esp32 core version actually declares weak.
extern "C" bool btInUse(void) { return true; }
extern "C" bool bleInUse(void) { return true; }

namespace esphome {
namespace timemore_dot {

static const char *const TAG = "timemore_dot";

// Captured from a real session against a live Dot scale (see HANDOFF.md,
// "BLE protocol" section). The CRC trailer bytes are hardcoded constants,
// NOT computed -- the reference driver this was ported from
// (gaggimate/esp-arduino-ble-scales, src/scales/dot.cpp) doesn't compute or
// verify a CRC either, it just replays these exact captured bytes.
static const uint8_t TARE_FRAME[] = {0xA5, 0x5A, 0x02, 0x04, 0x00, 0x00, 0x9A, 0x00};
static const uint8_t TARE_FOLLOWUP_FRAME[] = {0xA5, 0x5A, 0x03, 0x0D, 0x00, 0x00, 0x64, 0xD1};

// Reconnect backoff -- avoid hammering a scale that's simply out of range
// or asleep.
static const uint32_t RECONNECT_INTERVAL_MS = 5000;

class TimemoreDotClientCallbacks : public NimBLEClientCallbacks {
 public:
  explicit TimemoreDotClientCallbacks(TimemoreDot *parent) : parent_(parent) {}
  void onConnect(NimBLEClient *client) override { parent_->on_connect(); }
  void onDisconnect(NimBLEClient *client, int reason) override { parent_->on_disconnect(reason); }

 protected:
  TimemoreDot *parent_;
};

class TimemoreDotScanCallbacks : public NimBLEScanCallbacks {
 public:
  explicit TimemoreDotScanCallbacks(TimemoreDot *parent) : parent_(parent) {}
  void onResult(const NimBLEAdvertisedDevice *device) override { parent_->on_scan_result(device); }
  void onScanEnd(const NimBLEScanResults &results, int reason) override { parent_->on_scan_end(reason); }

 protected:
  TimemoreDot *parent_;
};

// Publish cadence for the periodic diagnostic sensors (scan active, adverts
// seen, scale last seen).
static const uint32_t DIAG_INTERVAL_MS = 30000;

static const char *disconnect_reason_text(int reason) {
  switch (reason) {
    case 0x208:
      return "supervision timeout";
    case 0x213:
      return "remote user terminated";
    case 0x214:
      return "remote low resources";
    case 0x215:
      return "remote power off";
    case 0x216:
      return "local host terminated";
    case 0x222:
      return "LL response timeout";
    case 0x23B:
      return "unacceptable conn params";
    case 0x23E:
      return "failed to establish";
    case 0x205:
      return "authentication failure";
    case 0x206:
      return "key missing";
    default:
      return "other";
  }
}

void TimemoreDot::setup() {
  // Deliberately does nothing heavy here -- see start_ble_stack_()'s
  // comment in the header for why. loop() decides when to actually start
  // the BLE stack, once wifi is confirmed connected rather than just past
  // its own setup().
  ESP_LOGI(TAG, "TimemoreDot::setup() entered, deferring BLE start until wifi connects");
  if (connected_sensor_ != nullptr) {
    connected_sensor_->publish_initial_state(false);
  }
}

void TimemoreDot::start_ble_stack_() {
  ESP_LOGI(TAG, "Starting BLE stack");

  // btStarted() is Arduino's own "is BLE in use" check (esp32-hal-bt.c).
  // Calling it here forces that translation unit to link -- without any
  // reference to it, Arduino's initArduino() (which runs before any
  // ESPHome component code) sees no strong definition claiming BLE is
  // wanted and calls esp_bt_controller_mem_release(ESP_BT_MODE_BTDM),
  // freeing the BLE controller's RAM entirely before we ever get here.
  // NimBLEDevice::init() then fails every one of its esp_bt_controller_*
  // calls permanently for the rest of this boot (returns false, no crash --
  // this component's own error handling below is what caught that on the
  // previous real-hardware test). Confirmed via NimBLE-Arduino's own
  // source (src/NimBLEDevice.cpp) that init() checks esp_err_t from
  // nvs_flash_init()/esp_bt_controller_init()/enable()/esp_nimble_hci_init()
  // and only returns false on those specific failures.
  ESP_LOGI(TAG, "btStarted()=%d controller_status=%d (0=IDLE 1=INITED 2=ENABLED)", (int) btStarted(),
           (int) esp_bt_controller_get_status());
  ESP_LOGI(TAG, "free heap=%u internal=%u largest_internal_block=%u", (unsigned) esp_get_free_heap_size(),
           (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned) heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));

  bool ok = NimBLEDevice::init("");
  ESP_LOGI(TAG, "NimBLEDevice::init() returned %s", ok ? "true" : "false");
  if (!ok) {
    // Previously ignored this return value entirely and fell through to
    // configure security / start scanning against whatever partial state
    // init() left behind -- if init() fails partway through (bad sdkconfig,
    // controller/radio contention with wifi, etc.) that's a very plausible
    // way to crash deep in NimBLE's own code with no log of our own to
    // show for it. Bail out instead; loop() will never get a working scale
    // connection, but at least it won't crash-loop the whole board.
    ESP_LOGE(TAG, "NimBLEDevice::init() failed -- scale connection will not work this boot");
    return;
  }

  // "Just works" bonding: the scale has no display/keyboard to confirm a
  // passkey against, and the reference driver doesn't do passkey entry
  // either. Bonding (not just an ad-hoc encrypted link) is required --
  // the scale will not emit weight notifications on an unbonded/insecure
  // link (see HANDOFF.md, "Critical constraint").
  NimBLEDevice::setSecurityAuth(/*bonding=*/true, /*mitm=*/false, /*secure_connections=*/true);
  NimBLEDevice::setSecurityIOCap(BLE_HS_IO_NO_INPUT_OUTPUT);

  // Owned for the process lifetime -- NimBLE keeps raw pointers to these
  // and there's only ever one TimemoreDot instance (a single ESP32 has one
  // BLE radio).
  client_callbacks_ = new TimemoreDotClientCallbacks(this);
  scan_callbacks_ = new TimemoreDotScanCallbacks(this);

  start_scan_();
}

void TimemoreDot::start_scan_() {
  ESP_LOGD(TAG, "Scanning for a device advertising name prefix '%s'", DEVICE_NAME_PREFIX);
  NimBLEScan *scan = NimBLEDevice::getScan();
  scan->setScanCallbacks(scan_callbacks_, false);
  scan->setActiveScan(true);
  // interval == window was a 100% BLE scan duty cycle, leaving wifi no gaps
  // to use the shared radio -- the reference driver uses 500/100 (a 20%
  // duty cycle) instead, which is friendlier to wifi/BLE coexistence.
  scan->setInterval(500);
  scan->setWindow(100);

  // scan->start() can fail (observed on real hardware: "Unable to scan -
  // connection in progress", when a just-timed-out connect attempt's
  // client object hadn't finished its own async teardown yet, racing this
  // immediate retry). Previously scanning_ was set true unconditionally
  // here regardless of whether start() actually succeeded -- if it failed,
  // the component was then permanently stuck: loop()'s reconnect check
  // requires !scanning_, nothing else ever clears scanning_ back to false,
  // and on_scan_result()/on_disconnect() (the only other place that
  // touches it) never fire because no scan is actually running. That
  // silently stopped all reconnect attempts for the rest of the boot.
  bool started = scan->start(0 /* duration: scan until we stop it ourselves */, false);
  if (!started) {
    ESP_LOGW(TAG, "scan->start() failed, will retry");
    scanning_ = false;
    mark_for_reconnect_();
    return;
  }
  scanning_ = true;
  marked_for_reconnect_ = false;
  set_status_(BleStatus::SCANNING);
}

void TimemoreDot::mark_for_reconnect_() {
  marked_for_reconnect_ = true;
  last_reconnect_attempt_ = millis();
  set_status_(BleStatus::RECONNECTING);
}

void TimemoreDot::set_status_(BleStatus status) {
  pending_status_ = status;
  status_dirty_ = true;
}

void TimemoreDot::on_scan_result(const NimBLEAdvertisedDevice *device) {
  adverts_seen_++;
  if (!device->haveName() || device->getName().rfind(DEVICE_NAME_PREFIX, 0) != 0)
    return;

  last_scale_seen_ms_ = millis();
  ESP_LOGI(TAG, "Found %s (%s), will connect from loop()", device->getName().c_str(),
           device->getAddress().toString().c_str());
  pending_address_ = device->getAddress();
  have_pending_connect_ = true;
}

void TimemoreDot::connect_(const NimBLEAddress &address) {
  target_address_ = address.toString();
  set_status_(BleStatus::CONNECTING);

  // A fresh client, not a reused one -- matches the reference driver and
  // avoids retrying against a client object left in a bad state by a
  // previous failure.
  //
  // Only ONE attempt here, not several in an inline retry loop like this
  // used to do (3 attempts with a blocking delay(500) between each). Every
  // call in this chain -- connect(), secureConnection(), service/
  // characteristic discovery below -- is itself a blocking NimBLE call
  // that can legitimately take a second or more (bonding especially, on a
  // scale's first-ever pairing with this ESP32). connect_() runs on
  // loop(), ESPHome's main task, which also drives LVGL's render tick --
  // real hardware showed a ~3.5-3.8s "took a long time" warning on every
  // connection attempt, and on one real boot the display's "not
  // connected" screen failed to visually clear despite every sensor/
  // binary_sensor state publishing correctly (confirmed via the HA log),
  // strongly suggesting LVGL missed a redraw during that stall.
  // Tripling the worst case via 3 inline attempts made that materially
  // worse for no real benefit -- mark_for_reconnect_() below already
  // feeds back into the exact same start_scan_()-then-connect_() cycle on
  // the normal 5s backoff if this single attempt fails, with no need to
  // duplicate that retry logic inline here.
  if (client_ != nullptr) {
    NimBLEDevice::deleteClient(client_);
    client_ = nullptr;
  }
  client_ = NimBLEDevice::createClient(address);
  client_->setClientCallbacks(client_callbacks_, false);

  if (!client_->connect()) {
    ESP_LOGW(TAG, "Connect to %s failed, will retry", target_address_.c_str());
    mark_for_reconnect_();
    return;
  }

  // This is the step the reference driver treats as load-bearing: it checks
  // secureConnection() after connect and aborts (disconnects) if the link
  // isn't secure, because the scale silently withholds weight notifications
  // otherwise rather than returning an error.
  if (!client_->secureConnection()) {
    ESP_LOGW(TAG, "Bonding/secure connection to %s failed, disconnecting and retrying", target_address_.c_str());
    client_->disconnect();
    mark_for_reconnect_();
    return;
  }

  NimBLERemoteService *service = client_->getService(SERVICE_UUID);
  if (service == nullptr) {
    ESP_LOGE(TAG, "Service %s not found on %s", SERVICE_UUID, target_address_.c_str());
    client_->disconnect();
    mark_for_reconnect_();
    return;
  }

  NimBLERemoteCharacteristic *notify_char = service->getCharacteristic(NOTIFY_CHAR_UUID);
  write_char_ = service->getCharacteristic(WRITE_CHAR_UUID);
  if (notify_char == nullptr || write_char_ == nullptr) {
    ESP_LOGE(TAG, "Characteristics %s/%s not found on %s", NOTIFY_CHAR_UUID, WRITE_CHAR_UUID,
              target_address_.c_str());
    client_->disconnect();
    mark_for_reconnect_();
    return;
  }

  // subscribe()'s return value matters: if the CCCD write fails, the BLE
  // link stays up but no notifications will ever arrive, and nothing else
  // here would have noticed -- the component would sit "connected" at the
  // link level forever with no data and no retry.
  bool subscribed = notify_char->subscribe(
      true, [this](NimBLERemoteCharacteristic *c, uint8_t *data, size_t length, bool is_notify) {
        this->on_notify(data, length);
      });
  if (!subscribed) {
    ESP_LOGE(TAG, "Failed to subscribe to notifications on %s", target_address_.c_str());
    client_->disconnect();
    mark_for_reconnect_();
    return;
  }

  // Connection is established once bonding, service/characteristic
  // discovery, and the CCCD subscription above all succeed -- this no
  // longer waits for on_notify() to see a first frame (see that
  // function's comment for why: an idle scale sitting at 0.0g with no
  // weight perturbation emits no notifications at all on its own, which
  // left connected_/connected_sensor_ stuck false -- and with it,
  // disconnected_view -- indefinitely despite a perfectly healthy link).
  connected_ = true;
  pending_connected_ = true;
  connected_dirty_ = true;
  set_status_(BleStatus::CONNECTED);

  // Prompt the scale for its current state immediately rather than
  // waiting for it to volunteer one -- the same handshake/poll frame
  // tare() sends as its second write (see HANDOFF.md, "BLE protocol"
  // section). Without this, an idle scale that isn't actively being
  // weighed on may not send anything until its next periodic frame
  // (battery reports roughly every 30s per the reference driver), even
  // though connected_ above is already correctly true.
  write_frame_(TARE_FOLLOWUP_FRAME, sizeof(TARE_FOLLOWUP_FRAME));
}

void TimemoreDot::on_connect() { ESP_LOGI(TAG, "Connected to %s", target_address_.c_str()); }

void TimemoreDot::on_scan_end(int reason) {
  // The scan is started with no duration, so it should only end when
  // loop() stops it to connect. Anything else means it stopped by itself.
  ESP_LOGW(TAG, "BLE scan ended (reason=%d)", reason);
}

void TimemoreDot::on_disconnect(int reason) {
  ESP_LOGW(TAG, "Disconnected from %s, reason=0x%03X (%s)", target_address_.c_str(), reason,
           disconnect_reason_text(reason));
  last_disconnect_reason_ = reason;
  disconnect_count_++;
  disconnect_dirty_ = true;
  connected_ = false;
  write_char_ = nullptr;
  rx_buffer_.clear();
  pending_connected_ = false;
  connected_dirty_ = true;
  // The last weight reading is stale the instant the link drops -- without
  // this, the display/HA kept showing whatever grams were last seen (e.g.
  // a full cup) as if it were still live, with no indication it's actually
  // frozen. Zero it out rather than leaving it alone.
  pending_weight_ = 0.0f;
  weight_dirty_ = true;
  last_weight_report_ms_ = 0;
  mark_for_reconnect_();
}

void TimemoreDot::loop() {
  // Publishing sensor state is the only thing loop() does unconditionally
  // on every call, ahead of everything else below -- see the members'
  // comment in the header for why this can't happen directly from
  // on_notify()/on_disconnect() (NimBLE host task) instead.
  if (connected_dirty_.exchange(false) && connected_sensor_ != nullptr)
    connected_sensor_->publish_state(pending_connected_.load());
  if (weight_dirty_.exchange(false) && weight_sensor_ != nullptr)
    weight_sensor_->publish_state(pending_weight_.load());
  if (battery_dirty_.exchange(false) && battery_sensor_ != nullptr)
    battery_sensor_->publish_state(pending_battery_.load());
  if (status_dirty_.exchange(false) && status_sensor_ != nullptr) {
    static const char *const STATUS_TEXT[] = {
        "Waiting for wifi", "Scanning", "Connecting", "Connected", "Reconnecting",
    };
    status_sensor_->publish_state(STATUS_TEXT[static_cast<int>(pending_status_.load())]);
  }
  publish_diagnostics_();

  if (!ble_started_) {
    // wifi::global_wifi_component is always non-null once the wifi
    // component has been set up (guaranteed here since this component's
    // own setup_priority is AFTER_WIFI); is_connected() specifically means
    // actually associated, not just "wifi's own setup() has returned" --
    // the distinction that matters, see the header comment.
    if (wifi::global_wifi_component != nullptr && wifi::global_wifi_component->is_connected()) {
      ble_started_ = true;
      start_ble_stack_();
    }
    return;
  }

  // Checked before the reconnect backoff below: a pending connect target
  // should be acted on immediately, not made to wait out
  // RECONNECT_INTERVAL_MS like a plain retry. See on_scan_result()'s
  // comment for why the connect itself has to happen here (ESPHome's own
  // task) rather than in that NimBLE scan callback.
  if (have_pending_connect_) {
    have_pending_connect_ = false;

    // A real boot hit this: the scan callback can queue one more result
    // (from just before scan->stop() actually took effect) that only gets
    // processed after a connection has already succeeded -- without this
    // check, that stale match would tear down a perfectly healthy
    // connection to "reconnect" to the exact same device.
    if (client_ != nullptr && client_->isConnected()) {
      ESP_LOGD(TAG, "Ignoring stale scan match, already connected");
      return;
    }

    NimBLEDevice::getScan()->stop();
    scanning_ = false;
    connect_(pending_address_);
    return;
  }

  if (marked_for_reconnect_ && !scanning_ && millis() - last_reconnect_attempt_ > RECONNECT_INTERVAL_MS) {
    last_reconnect_attempt_ = millis();
    start_scan_();
  }
}

void TimemoreDot::publish_diagnostics_() {
  if (disconnect_dirty_.exchange(false)) {
    if (disconnect_count_sensor_ != nullptr)
      disconnect_count_sensor_->publish_state(disconnect_count_.load());
    if (last_disconnect_sensor_ != nullptr) {
      int reason = last_disconnect_reason_.load();
      char buf[48];
      snprintf(buf, sizeof(buf), "0x%03X %s", reason, disconnect_reason_text(reason));
      last_disconnect_sensor_->publish_state(buf);
    }
  }

  // Everything below needs NimBLE initialised (scan_callbacks_ is only set
  // once init() succeeds).
  if (scan_callbacks_ == nullptr)
    return;
  uint32_t now = millis();
  if (now - last_diag_publish_ms_ < DIAG_INTERVAL_MS)
    return;
  last_diag_publish_ms_ = now;

  bool active = NimBLEDevice::getScan()->isScanning();
  if (scanning_ && !active)
    ESP_LOGW(TAG, "Scan should be running but NimBLE reports it stopped");
  if (scanning_sensor_ != nullptr)
    scanning_sensor_->publish_state(active);
  if (adverts_seen_sensor_ != nullptr)
    adverts_seen_sensor_->publish_state(adverts_seen_.load());
  if (scale_last_seen_sensor_ != nullptr) {
    uint32_t seen = last_scale_seen_ms_.load();
    scale_last_seen_sensor_->publish_state(seen == 0 ? NAN : (now - seen) / 1000.0f);
  }
}

void TimemoreDot::on_notify(const uint8_t *data, size_t length) {
  // connected_/connected_sensor_ are normally already set by connect_()
  // once subscribe() succeeds (see that function's comment for why
  // waiting for a first frame here doesn't work: an idle scale can go
  // indefinitely without sending one). This is just belt-and-braces in
  // case a frame arrives before loop() has drained connected_dirty_ --
  // harmless no-op once connected_ is already true.
  if (!connected_) {
    connected_ = true;
    pending_connected_ = true;
    connected_dirty_ = true;
  }

  rx_buffer_.insert(rx_buffer_.end(), data, data + length);

  // Guard against runaway buffer growth from corrupted stream desync
  if (rx_buffer_.size() > 256) {
    ESP_LOGW(TAG, "rx_buffer_ exceeded 256 bytes, clearing to resync");
    rx_buffer_.clear();
    return;
  }

  // Frame: A5 5A [class] [type] [len_hi len_lo] [payload...] [crc_hi crc_lo]
  // total length = payload len + 8. CRC bytes are not verified here, same
  // as the reference driver -- see the CRC comment above TARE_FRAME.
  while (rx_buffer_.size() >= 8) {
    if (rx_buffer_[0] != 0xA5 || rx_buffer_[1] != 0x5A) {
      // Lost sync (e.g. after a dropped/partial notification) -- drop one
      // byte and try again rather than discarding the whole buffer.
      rx_buffer_.erase(rx_buffer_.begin());
      continue;
    }

    uint16_t payload_len = (static_cast<uint16_t>(rx_buffer_[4]) << 8) | rx_buffer_[5];
    // Sanity check: valid Timemore Dot frames have small payloads (weight is 9,
    // battery is 2). If payload_len is suspiciously large, we hit a false A5 5A
    // sync inside payload data -- drop one byte and continue to find real header.
    if (payload_len > 64) {
      rx_buffer_.erase(rx_buffer_.begin());
      continue;
    }

    size_t frame_len = static_cast<size_t>(payload_len) + 8;
    if (rx_buffer_.size() < frame_len)
      break;  // rest of the frame hasn't arrived yet

    uint8_t frame_class = rx_buffer_[2];
    uint8_t frame_type = rx_buffer_[3];
    handle_frame_(&rx_buffer_[6], payload_len, frame_class, frame_type);

    rx_buffer_.erase(rx_buffer_.begin(), rx_buffer_.begin() + frame_len);
  }
}

void TimemoreDot::handle_frame_(const uint8_t *payload, size_t payload_len, uint8_t frame_class, uint8_t frame_type) {
  if (frame_class == 0x01 && frame_type == 0x01 && payload_len >= 4) {
    // Signed big-endian int32, grams * 10. Bytes [4..8] of the 9-byte
    // payload (flow/secondary metric per the reference driver's comment)
    // are intentionally ignored -- unconfirmed, see HANDOFF.md.
    int32_t raw = (static_cast<int32_t>(payload[0]) << 24) | (static_cast<int32_t>(payload[1]) << 16) |
                  (static_cast<int32_t>(payload[2]) << 8) | static_cast<int32_t>(payload[3]);
    float grams = raw / 10.0f;
    uint32_t now = millis();
    // Throttle duplicate weight readings: the scale streams identical values at 10-20Hz.
    // Constantly publishing unchanged values floods the ESPHome loop, dynamic string
    // heap allocations (str_sprintf in YAML), LVGL redraws, and Wi-Fi API network queues,
    // which starves the ESP32's internal RAM and causes memory crashes.
    // Only flag dirty if weight changed by >= 0.05g, or periodically (1000ms heartbeat).
    if (std::abs(grams - pending_weight_.load()) >= 0.05f || (now - last_weight_report_ms_ >= 1000)) {
      pending_weight_ = grams;
      weight_dirty_ = true;
      last_weight_report_ms_ = now;
    }
  } else if (frame_class == 0x01 && frame_type == 0x05 && payload_len >= 2) {
    // payload[0] is a fixed status/category byte (0x02 in the reference
    // driver's own capture), NOT the battery level -- confirmed against
    // gaggimate/esp-arduino-ble-scales' dot.cpp, which reads the actual
    // percentage from payload[1]. Reading payload[0] here instead was why
    // the battery sensor always showed the same fixed value on real
    // hardware regardless of the scale's actual charge.
    uint8_t battery = payload[1];
    if (battery != pending_battery_.load()) {
      pending_battery_ = battery;
      battery_dirty_ = true;
    }
  } else {
    ESP_LOGV(TAG, "Unhandled frame class=0x%02X type=0x%02X len=%u", frame_class, frame_type,
             static_cast<unsigned>(payload_len));
  }
}

bool TimemoreDot::write_frame_(const uint8_t *data, size_t length) {
  if (write_char_ == nullptr) {
    ESP_LOGW(TAG, "Not connected, dropping write");
    return false;
  }
  return write_char_->writeValue(data, length, false);
}

void TimemoreDot::tare() {
  ESP_LOGD(TAG, "Tare requested");
  write_frame_(TARE_FRAME, sizeof(TARE_FRAME));
  // The scale doesn't actually zero until this second, distinct frame lands
  // as a follow-up -- see HANDOFF.md, "BLE protocol" section.
  write_frame_(TARE_FOLLOWUP_FRAME, sizeof(TARE_FOLLOWUP_FRAME));
}

void TimemoreDot::dump_config() {
  ESP_LOGCONFIG(TAG, "Timemore Dot BLE scale:");
  ESP_LOGCONFIG(TAG, "  Target device name prefix: %s", DEVICE_NAME_PREFIX);
}

}  // namespace timemore_dot
}  // namespace esphome
