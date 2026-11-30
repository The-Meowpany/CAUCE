#include <cstdio>

#include "cauce/app/ArchiveManager.h"
#include "cauce/app/DeepSleepController.h"
#include "cauce/app/LoRaSigning.h"
#include "cauce/app/PeerExchangeDriver.h"
#include "cauce/core/PeerKeyring.h"
#include "cauce/app/MeasurementScheduler.h"
#include "cauce/core/BootDiagnostics.h"
#include "cauce/core/DataExporter.h"
#include "cauce/core/LogStorageRepository.h"
#include "cauce/core/Logger.h"
#include "cauce/core/Metrics.h"
#include "cauce/core/Types.h"
#include "cauce/drivers/Bme280Driver.h"
#include "cauce/drivers/Bh1750Driver.h"
#include "cauce/drivers/Ccs811Driver.h"
#include "cauce/drivers/As3935Driver.h"
#include "cauce/drivers/Ds18b20Driver.h"
#include "cauce/drivers/Ds3231Rtc.h"
#include "cauce/drivers/GypsumAcDriver.h"
#include "cauce/drivers/Ltr390Driver.h"
#include "cauce/drivers/Pms5003Driver.h"
#include "cauce/drivers/HallAnemometerDriver.h"
#include "cauce/drivers/Mhz19Driver.h"
#include "cauce/drivers/SimulatedSensorDriver.h"
#include "cauce/drivers/Sps30Driver.h"
#include "cauce/drivers/Veml6075Driver.h"
#include "cauce/drivers/WeatherKitDrivers.h"
#include "cauce/app/Esp32Sleeper.h"
#include "cauce/hal/MemoryFileSystem.h"

#ifdef ARDUINO
#ifdef ARDUINO_ARCH_ESP32

#include <Arduino.h>
#include <WebServer.h>
#include <esp_sntp.h>
#include <esp_task_wdt.h>
#include <time.h>

#include "cauce/hal/Esp32Peripherals.h"
#include "cauce/hal/LoRaRegion.h"

#include "cauce/app/ApiRouter.h"
#include "cauce/app/CommandExecutor.h"
#include "cauce/core/NodeActuator.h"
#include "cauce/app/Esp32ApiServer.h"
#include "cauce/app/Esp32ChallengeSource.h"
#include "cauce/app/CertificateVerifier.h"
#include "cauce/app/NodeCertificateAuth.h"
#include "cauce/app/Esp32CaptivePortal.h"
#include "cauce/app/Esp32Ota.h"
#include "cauce/app/Esp32OtaControl.h"
#include "cauce/app/NetworkManager.h"
#include "cauce/app/OtaBootConfirm.h"
#include "cauce/app/OtaManager.h"
#include "cauce/app/SyncManager.h"
#include "cauce/hal/Esp32HttpSyncTransport.h"
#include "cauce/hal/Esp32PeerLink.h"
#include "cauce/hal/Esp32RadioBus.h"
#include "cauce/hal/Sx1276Radio.h"
#include "cauce/app/LoRaSyncTransport.h"
#include "cauce/hal/Esp32WifiController.h"
#include "cauce/app/Esp32PeerExchange.h"
#include "cauce/app/PeerWatermarks.h"
#include "cauce/app/SerialLogSink.h"
#include "cauce/core/ConfigManager.h"
#include "cauce/core/SecurityUtils.h"
#include "cauce/hal/Esp32Hal.h"

// Survives a watchdog reset, not a power cycle - which is the right trade, because the
// failure being chased is a reset loop and a power cycle is an operator action that produces a
// clean boot anyway. 64 bytes rather than the 28 the record needs, so a future field fits
// without a layout change that would invalidate every record already on a board.
RTC_NOINIT_ATTR static uint8_t g_bootRtc[64] __attribute__((aligned(4)));
static cauce::BootDiagnostics g_bootDiag{};

static cauce::hal::Esp32LittleFs g_fs;
static cauce::hal::Esp32Clock g_clock;
static cauce::hal::Esp32WireBus* g_bus = nullptr;
static cauce::app::SerialLogSink* g_sink = nullptr;
#ifdef ARDUINO
// Hall-effect switch on the anemometer rotor. GPIO4 with the internal pull-up matches the
// reference build; a node wired differently overrides this in platformio.ini rather than
// editing the firmware, because a pin that differs between nodes is a deployment fact.
static constexpr uint8_t ANEMOMETER_PIN = 4;
// Pilot station wiring. The SX1276 holds SPI (18/19/23/5), RESET 14 and DIO0 26; I2C is 21/22.
// Analogue probes use ADC1 only (32..39), because ADC2 stops working whenever Wi-Fi is on.
// GPIO 0, 2, 12 and 15 are strapping pins and stay free.
static constexpr uint8_t RAIN_GAUGE_PIN = 27;
static constexpr uint8_t LIGHTNING_IRQ_PIN = 25;
static constexpr uint8_t ONE_WIRE_PIN = 13;
static constexpr int CO2_UART_RX_PIN = 16;
static constexpr int CO2_UART_TX_PIN = 17;
// PMS5003 TX into UART1. GPIO2 is a strapping pin, but it only matters when GPIO0 is held low
// to enter the bootloader, and the sensor idles high. Its RX, SET and RESET stay unwired: the
// sensor powers up streaming and needs no commands.
static constexpr int PM_UART_RX_PIN = 2;
static constexpr uint8_t VANE_ADC_PIN = 34;
static constexpr uint8_t SOIL_MOISTURE_ADC_PIN = 35;
static constexpr uint8_t BATTERY_ADC_PIN = 36;
static constexpr uint8_t IRRADIANCE_ADC_PIN = 39;
static constexpr uint8_t LEAF_WETNESS_ADC_PIN = 32;
static constexpr uint8_t SOIL_POTENTIAL_ADC_PIN = 33;
// microSD chip select on the shared VSPI bus. GPIO15 is a strapping pin, but it only selects
// boot-log output and is sampled high, which is also the idle level of a chip select.
static constexpr uint8_t SD_CS_PIN = 15;
static constexpr uint8_t LORA_NSS_PIN = 5;
static constexpr uint32_t SD_SPI_HZ = 4000000;
#endif

static cauce::Logger* g_logger = nullptr;
static cauce::ValidationEngine* g_validator = nullptr;
static cauce::LogStorageRepository* g_store = nullptr;
static cauce::app::MeasurementScheduler* g_scheduler = nullptr;
static cauce::drivers::Bme280Driver* g_bme = nullptr;
static cauce::drivers::Bh1750Driver* g_light = nullptr;
static cauce::drivers::Ccs811Driver* g_voc = nullptr;
static cauce::drivers::HallAnemometerDriver* g_wind = nullptr;
static cauce::drivers::ISensorDriver* g_pm = nullptr;
static cauce::drivers::Mhz19Driver* g_co2 = nullptr;
static cauce::drivers::ISensorDriver* g_uv = nullptr;
static cauce::drivers::As3935Driver* g_lightning = nullptr;
static cauce::drivers::Ds18b20Driver* g_soilTemp = nullptr;
static cauce::drivers::RainGaugeDriver* g_rain = nullptr;
static cauce::drivers::Ds3231Rtc* g_rtc = nullptr;
static cauce::app::ArchiveManager* g_archive = nullptr;
static bool g_rtcWrittenFromNtp = false;
#ifndef ARDUINO
// Host build: there is no GPIO edge, so the accumulator is fed by nothing. The driver still
// runs its interval logic, which is the part worth testing off-silicon.
static cauce::drivers::IPulseSource* g_noPulseSource = nullptr;
#endif
#ifdef ARDUINO
// The anemometer's Hall switch is a GPIO edge, and an edge that arrives while the radio is
// mid-transmit still has to be counted or the speed reads low with nothing wrong. The ISR
// therefore does the counting and nothing else - it pushes into the accumulator and returns,
// which is the only thing it is safe to do from interrupt context here.
static cauce::drivers::IPulseSource* g_pulseSource = nullptr;

class Esp32PulseSource final : public cauce::drivers::IPulseSource {
 public:
  void attachPulseSink(cauce::drivers::WindPulseAccumulator* sink) override {
    sink_ = sink;
  }
  void onEdge() {
    // A reed switch bounces for a millisecond or two; 4 ms still passes 250 pulses a second.
    const uint32_t nowUs = micros();
    if (nowUs - lastEdgeUs_ < 4000u) return;
    lastEdgeUs_ = nowUs;
    if (sink_) sink_->addPulse(nowUs / 1000u);
  }

 private:
  cauce::drivers::WindPulseAccumulator* sink_{nullptr};
  uint32_t lastEdgeUs_{0};
};
static Esp32PulseSource g_esp32PulseSource{};
static void IRAM_ATTR onAnemometerEdge() { g_esp32PulseSource.onEdge(); }
// Same rule as the anemometer: count in the ISR, do everything else in the loop.
static void IRAM_ATTR onRainTip() {
  if (g_rain) g_rain->onTip(millis());
}
static void IRAM_ATTR onLightningIrq() {
  if (g_lightning) g_lightning->onInterrupt();
}
#endif
static cauce::ConfigManager* g_configManager = nullptr;
static cauce::app::SystemHealth g_health{};
static cauce::app::DeepSleepController g_sleepController{};
static size_t g_lastStoredSeen = 0;
static uint64_t g_lastMeasurementMs = 0;
static void maybeDeepSleep();

// Exactly 2 * length hex characters into `out`. The config parser has already checked the
// length and alphabet of the fields this is used on; this is the decode, not the validation.
static bool hexDecode(const char* hex, uint8_t* out, size_t length) {
  for (size_t i = 0; i < length; ++i) {
    char byteHex[3] = {hex[2 * i], hex[2 * i + 1], '\0'};
    char* end = nullptr;
    out[i] = static_cast<uint8_t>(std::strtoul(byteHex, &end, 16));
    if (end != byteHex + 2) return false;
  }
  return true;
}
static void confirmBootIfPending(uint32_t measurementCount);
static cauce::app::ApiRouter* g_apiRouter = nullptr;
static WebServer* g_webServer = nullptr;
static cauce::app::Esp32ApiServer* g_apiServer = nullptr;
static cauce::hal::Esp32HttpSyncTransport* g_syncTransport = nullptr;
// Certificate authentication. The authenticator owns the credential; the bridge is what the
// transport can call, and the challenge source is the only thing that speaks HTTP to the
// central for it.
static cauce::app::NodeAuthenticator* g_nodeAuth = nullptr;
static cauce::app::NodeCertificateAuth* g_certAuth = nullptr;
static cauce::app::Esp32ChallengeSource* g_challengeSource = nullptr;
// Certificate verification. The node checks that its own certificate was signed by the CA and
// names this node, rather than presenting whatever JSON it was configured with.
static cauce::app::CertificateVerifier* g_certVerifier = nullptr;
// LoRa. Reachable now that `ISpiBus` and `IRadioControl` have ESP32 implementations; before
// this the entire stack existed only in the test binary.
static cauce::hal::Esp32SpiBus* g_loraSpi = nullptr;
static cauce::hal::Esp32RadioControl* g_loraControl = nullptr;
static cauce::hal::Sx1276Radio* g_loraRadio = nullptr;
static cauce::app::LoRaSyncTransport* g_loraTransport = nullptr;
static cauce::app::SyncManager* g_loraSync = nullptr;
// Peer-to-peer. Both objects are held for the node's life; the exchange is enabled by
// `peer_enabled`, and an absent radio or discovery leaves it disabled rather than failing.
static cauce::hal::Esp32PeerRadio* g_peerRadio = nullptr;
static cauce::hal::Esp32PeerDiscovery* g_peerDiscovery = nullptr;
static cauce::app::PeerWatermarks* g_peerMarks = nullptr;
static cauce::app::Esp32PeerExchange* g_peerExchange = nullptr;
static cauce::app::PeerExchangeDriver* g_peerDriver = nullptr;
static cauce::PeerKeyring g_peerKeyring;
// LoRa. The forwarding gateway path, separate from the HTTP one: a node that cannot reach the
// central directly relays through a peer with a radio.
// LoRa is NOT constructed here. `Sx1276Radio` needs an `ISpiBus` and an `IRadioControl`, and
// neither has an ESP32 implementation - so the driver, the frame format, fragmentation, the
// acknowledgement and the forwarding loop are all real and all unreachable from a node.
// Naming that gap precisely is more useful than a commented-out construction that looks like
// a decision rather than an omission.
static cauce::app::SyncManager* g_syncManager = nullptr;
static cauce::app::Esp32CaptivePortal* g_portal = nullptr;
static cauce::hal::Esp32WifiController* g_netController = nullptr;
static cauce::app::NetworkManager* g_networkManager = nullptr;
static cauce::app::Esp32ManifestSource* g_otaCatalog = nullptr;
static cauce::app::Esp32FirmwareReader* g_otaReader = nullptr;
static cauce::app::Esp32FirmwareInstaller* g_otaInstaller = nullptr;
static cauce::app::OtaManager* g_otaManager = nullptr;
static cauce::app::Esp32OtaControl* g_otaControl = nullptr;
static cauce::app::CommandExecutor* g_commands = nullptr;
static cauce::NodeActuator* g_actuator = nullptr;
static cauce::app::OtaBootConfirm* g_bootConfirm = nullptr;
static bool g_ntpConfigured = false;
static cauce::NodeConfig g_activeConfig{};

namespace {

uint32_t freeHeapBytes() { return ESP.getFreeHeap(); }

void espRestartNow() { ESP.restart(); }

// Feeds the task watchdog on behalf of the OTA manager. The return value is dropped on
// purpose: there is nothing useful to do about a failed feed other than continue, and a
// failure here means the window was missed, which the reset will report on the next boot.
void feedOtaWatchdog() { (void)esp_task_wdt_reset(); }

// Reads an unsigned integer out of a small JSON payload without pulling in a
// parser. Downlink commands are flat objects written by our own central, so a
// full parser would be more dependency than the job needs.
bool jsonUintField(const char* json, const char* field, uint32_t& out) {
  if (json == nullptr || field == nullptr) return false;
  char needle[48];
  const int n = snprintf(needle, sizeof(needle), "\"%s\":", field);
  if (n <= 0 || static_cast<size_t>(n) >= sizeof(needle)) return false;
  const char* found = strstr(json, needle);
  if (found == nullptr) return false;
  found += n;
  if (*found < '0' || *found > '9') return false;
  out = static_cast<uint32_t>(strtoul(found, nullptr, 10));
  return true;
}

// Actuating handlers.
//
// These used to validate and report without changing anything, on the grounds
// that a command able to stop a node reporting is a command nobody should be able
// to send by accident. That worry was right and the response was wrong: the answer
// is bounds plus an explicit refusal, not inaction. NodeActuator owns both, and
// what reaches the central is the value that was APPLIED, so a command clamped or
// refused is visible to the operator instead of looking successful.
bool cmdSetSamplingInterval(const char* payload, char* detail, size_t cap) {
  uint32_t seconds = 0;
  if (!jsonUintField(payload, "seconds", seconds)) {
    snprintf(detail, cap, "refused:seconds_missing");
    return false;
  }
  return g_actuator != nullptr &&
         g_actuator->setSamplingInterval(seconds, detail, cap);
}

bool cmdSetSyncInterval(const char* payload, char* detail, size_t cap) {
  uint32_t seconds = 0;
  if (!jsonUintField(payload, "seconds", seconds)) {
    snprintf(detail, cap, "refused:seconds_missing");
    return false;
  }
  return g_actuator != nullptr &&
         g_actuator->setSyncInterval(seconds, detail, cap);
}

bool cmdRequestResync(const char* payload, char* detail, size_t cap) {
  (void)payload;
  return g_actuator != nullptr &&
         g_actuator->requestResync(millis(), detail, cap);
}

constexpr const char* kPeerRevokedPath = "/state/peer_revoked";

// Sent by the central to the nodes of a site when one of them is retired. Persisted, because
// the retired node's credential stays signature-valid until it expires and a reboot that
// forgot the revocation would trust it again on its next announcement.
bool cmdRevokePeer(const char* payload, char* detail, size_t cap) {
  char nodeId[16];
  uint64_t floor = 0;
  if (!cauce::app::NodeAuthenticator::jsonStringField(payload, "node_id", nodeId,
                                                      sizeof(nodeId)) ||
      !cauce::app::NodeAuthenticator::jsonUintField(payload, "not_after_ms", floor)) {
    snprintf(detail, cap, "refused:node_id_or_not_after_missing");
    return false;
  }
  if (!g_peerKeyring.revoke(nodeId, floor)) {
    snprintf(detail, cap, "refused:revocation_list_full");
    return false;
  }
  char list[cauce::PeerKeyring::kRevokedTextBytes];
  if (!g_peerKeyring.serializeRevoked(list, sizeof(list)) ||
      !g_fs.writeWholeFile(kPeerRevokedPath, reinterpret_cast<const uint8_t*>(list),
                           std::strlen(list))) {
    snprintf(detail, cap, "applied_not_persisted:%s", nodeId);
    return true;
  }
  snprintf(detail, cap, "revoked:%s", nodeId);
  return true;
}

bool cmdSetLedMode(const char* payload, char* detail, size_t cap) {
  uint32_t mode = 0;
  if (!jsonUintField(payload, "mode", mode)) {
    snprintf(detail, cap, "refused:mode_missing");
    return false;
  }
  return g_actuator != nullptr && g_actuator->setLedMode(mode, detail, cap);
}

}  // namespace


// WHY THE WATCHDOG IS FED HERE AND NOT ONLY IN loop()
//
// The board rebooted every ~9 s with rst:0x8 (TG1WDT_SYS_RESET) and the last thing in
// the log was CONFIG_LOADED - never BOOT_COMPLETE. TG1 is what esp_task_wdt uses, so that
// is the task watchdog, and the loop task is the one subscribed: on the Arduino core
// setup() and loop() both run on loopTask, so esp_task_wdt_add(NULL) inside setup()
// subscribes loopTask, not the idle task. That was worth ruling out, because an
// idle-task watchdog would trip for a different reason entirely.
//
// loop() feeds it on its first statement, so a hang inside loop() cannot be the cause.
// Nothing in setup() fed it, though, and setup() does the flash mount, the store open,
// Wi-Fi init, a web server and the OTA bookkeeping in one pass. Thirty seconds for all of
// that is not obviously generous on a cold mount, and when it is exceeded the board
// resets before BOOT_COMPLETE - which is exactly the signature observed, and exactly why
// nobody could tell which step was slow.
//
// So every step below announces itself, feeds the watchdog on entry and exit, and reports
// its own duration. A hang inside a step still resets after 30 s, but the log now names
// the step, which is what the previous code could not do.
namespace {

struct SetupStepScope {
  const char* name;
  uint32_t startedMs;
  uint16_t ordinal;

  explicit SetupStepScope(const char* stepName)
      : name(stepName), startedMs(millis()), ordinal(g_bootDiag.beginStep(stepName)) {
    esp_task_wdt_reset();
    Serial.printf("SETUP_STEP %s begin\n", name);
    Serial.flush();
  }

  ~SetupStepScope() {
    esp_task_wdt_reset();
    g_bootDiag.endStep(ordinal, true);
    Serial.printf("SETUP_STEP %s end ms=%lu\n", name,
                  static_cast<unsigned long>(millis() - startedMs));
    Serial.flush();
  }
};

}  // namespace

// The record's lines go to the serial log through the core's own reporter, so `cauce_core`
// stays free of `Arduino.h`. `Serial.printf` would be one line here and an `#include
// <Arduino.h>` in a portable component that has 13 host tests against it.
void reportBootSerialLine(void* context, const char* line) {
  (void)context;
  Serial.printf("%s\n", line);
  Serial.flush();
}

// Two levels of indirection because `##` suppresses expansion of its neighbour: pasting
// __LINE__ directly yields a variable literally named cauce_step___LINE__ and every
// invocation collides with the first.
#define CAUCE_STEP_CONCAT_INNER(a, b) a##b
#define CAUCE_STEP_CONCAT(a, b) CAUCE_STEP_CONCAT_INNER(a, b)
#define CAUCE_SETUP_STEP(name) \
  SetupStepScope CAUCE_STEP_CONCAT(cauce_step_, __LINE__)(name)

// The board's reset reason, in the form the record stores.
//
// `esp_reset_reason()` is called after the RTC read on purpose: reading it first would be fine
// on this boot, but the value belongs to *this* boot while the record describes the previous
// one, and reading it early is how the two get confused.
static uint32_t currentResetReason() {
  return static_cast<uint32_t>(esp_reset_reason());
}

void setup() {
  Serial.begin(115200);
  delay(200);

  // Read the previous boot's record before anything else, and print it while the reason is
  // still worth printing. Every line after this one competes for the same 115200 baud.
  g_bootDiag.begin(g_bootRtc, sizeof(g_bootRtc), &reportBootSerialLine, nullptr);

  // THE WATCHDOG, AND WHY THE RETURN VALUES ARE NOW CHECKED
  //
  // `esp_task_wdt_init(30, true)` does not do what it looks like. The Arduino core
  // initialises the task watchdog itself in `initArduino()` and subscribes loopTask, so this
  // call returns ESP_ERR_INVALID_STATE and the timeout stays at whatever the core set. There
  // is no `esp_task_wdt_reconfigure` in the IDF this core ships (4.4), so the timeout cannot be
  // changed afterwards at all - only `esp_task_wdt_deinit()` and `init()` again.
  //
  // The effective timeout is therefore CONFIG_ESP_TASK_WDT_TIMEOUT_S = 5 seconds, not 30. The
  // original code assumed 30, which is the worst combination: it looked generous and was not.
  //
  // Deinit-then-init is the only way to actually get 30 seconds, and it is attempted - but a
  // failure is *reported* rather than assumed away, because the difference between "the
  // watchdog is 30 s" and "the watchdog is 5 s and we are running with 5 s" is exactly the
  // kind of thing an operator needs to be told rather than to assume.
  const esp_err_t wdtDeinit = esp_task_wdt_deinit();
  esp_err_t wdtInit = wdtDeinit == ESP_OK ? esp_task_wdt_init(30, true) : ESP_FAIL;
  esp_err_t wdtAdd = ESP_OK;
  if (wdtInit == ESP_OK) {
    wdtAdd = esp_task_wdt_add(NULL);
    if (wdtAdd != ESP_OK) {
      // Already subscribed by the core. That is fine: the subscription we want already exists,
      // and re-adding it is what returned the error.
      wdtAdd = ESP_OK;
    }
  }
  Serial.printf(
      "WDT init=%d add=%d timeout_s=%u note=%s\n",
      static_cast<int>(wdtInit), static_cast<int>(wdtAdd), 30u,
      (wdtInit == ESP_OK)
          ? "30s applied"
          : "FELL BACK to the core timeout (5s); a slow setup step can reset the board");
  Serial.flush();

  {
    CAUCE_SETUP_STEP("mount_fs");
    if (!g_fs.mount()) {
      Serial.println("ERROR STORAGE_MOUNT_FAILED fs=littlefs");
      while (true) delay(1000);
    }
  }
  g_bus = new cauce::hal::Esp32WireBus(21, 22, 100000);
  g_sink = new cauce::app::SerialLogSink(Serial);
  g_logger = new cauce::Logger(*g_sink);
  g_validator = new cauce::ValidationEngine(cauce::defaultThresholds());
  // Declared at function scope, not inside the config step: every later step reads
  // config.nodeId, and a block-scoped copy would be a wall of "'config' was not declared".
  cauce::NodeConfig config;

  {
    CAUCE_SETUP_STEP("open_store");
    g_store = new cauce::LogStorageRepository(g_fs, "/data", 64u * 1024u);
    g_configManager = new cauce::ConfigManager(g_fs, "/config/cauce.conf");

    const auto status = g_configManager->load(config);
    g_activeConfig = config;
    // Before open(): the scan that rebuilds the store's counters has to know which records are
    // this node's and which were merged from peers.
    g_store->setOwnNodeId(config.nodeId);
    g_store->open();
    g_logger->eventf(cauce::LogLevel::Info, "CONFIG_LOADED", "status=%d node=%s",
                     static_cast<int>(status), config.nodeId);

    const auto validation = cauce::ConfigManager::validate(config);
    if (!validation.ok) {
      g_logger->event(cauce::LogLevel::Warn,
                      "CONFIG_INVALID_USING_DEGRADED_DEFAULTS");
    }
  }

  // Rollback bookkeeping starts as early as possible: if the image is bad
  // enough to crash before the OTA wiring, the attempt still has to be
  // counted or the guard would never reach its limit.
  {
    CAUCE_SETUP_STEP("ota_bookkeeping");
    g_otaControl = new cauce::app::Esp32OtaControl();
    g_bootConfirm = new cauce::app::OtaBootConfirm(*g_otaControl, g_fs,
                                                    *g_logger, "/state/ota_boot");
    g_bootConfirm->loadAttempts();
    if (g_otaControl->isPendingVerify()) {
      g_logger->eventf(cauce::LogLevel::Warn, "OTA_BOOT_PENDING",
                       "attempt=%lu",
                       static_cast<unsigned long>(g_bootConfirm->attempts()));
    }
  }
  {
    CAUCE_SETUP_STEP("scheduler");
    g_scheduler = new cauce::app::MeasurementScheduler(
        g_clock, *g_store, *g_validator, *g_logger);
    g_scheduler->setNodeId(config.nodeId);
    g_scheduler->setSamplingInterval(config.samplingIntervalS);
    g_scheduler->setSequenceStart(g_store->lastSequence());

    g_health.nodeState = cauce::NodeState::Ready;
    g_health.storageRecords = g_store->totalRecords();
    g_health.storageBytes = g_store->totalBytes();
  }

  {
    CAUCE_SETUP_STEP("sensors");
    g_bus->begin();
    g_bme = new cauce::drivers::Bme280Driver(*g_bus, g_clock, "BME280-1");
    g_scheduler->addSensor(g_bme);
    // Optional I2C sensors are constructed and registered only when the node is configured for
    // them. Each one that is absent leaves the node working with the BME280 alone rather than
    // refusing to start, because a node with fewer sensors is still a working node and a node
    // that will not boot is not.
    if (g_configManager->current().lightEnabled) {
      g_light = new cauce::drivers::Bh1750Driver(*g_bus, g_clock, "BH1750-1");
      if (g_light->begin()) {
        g_scheduler->addSensor(g_light);
      } else {
        delete g_light;
        g_light = nullptr;
      }
    }
    if (g_configManager->current().vocEnabled) {
      g_voc = new cauce::drivers::Ccs811Driver(*g_bus, g_clock, "CCS811-1");
      if (g_voc->begin()) {
        g_scheduler->addSensor(g_voc);
      } else {
        delete g_voc;
        g_voc = nullptr;
      }
    }
    if (g_configManager->current().windEnabled) {
#ifdef ARDUINO
      const uint8_t pin = ANEMOMETER_PIN;
      pinMode(pin, INPUT_PULLUP);
      attachInterrupt(digitalPinToInterrupt(pin), onAnemometerEdge, FALLING);
      g_pulseSource = &g_esp32PulseSource;
      g_wind = new cauce::drivers::HallAnemometerDriver(
          g_clock, "WIND-1", g_esp32PulseSource,
          g_configManager->current().windDiameterMetres,
          g_configManager->current().windPulsesPerRevolution);
#else
      g_wind = new cauce::drivers::HallAnemometerDriver(g_clock, "WIND-1", g_noPulseSource,
                                                        0.15f, 3);
#endif
      g_wind->begin();
      g_scheduler->addSensor(g_wind);
    }
#ifdef ARDUINO
    const cauce::NodeConfig& sensors = g_configManager->current();
    // The radio and the card share one bus, and whichever starts first must not find the other
    // one selected.
    digitalWrite(LORA_NSS_PIN, HIGH);
    pinMode(LORA_NSS_PIN, OUTPUT);
    digitalWrite(SD_CS_PIN, HIGH);
    pinMode(SD_CS_PIN, OUTPUT);
    // Registers a probe only when it answers, the same rule as the optional sensors above.
    auto addIfPresent = [](cauce::drivers::ISensorDriver* driver) -> bool {
      if (driver->begin()) {
        g_scheduler->addSensor(driver);
        return true;
      }
      g_logger->eventf(cauce::LogLevel::Warn, "SENSOR_ABSENT", "sensor=%s model=%s",
                       driver->metadata().id, driver->metadata().model);
      return false;
    };
    if (sensors.rtcEnabled) {
      // Seed the clock from the DS3231 before the first measurement, so a node that boots
      // without network stamps records with real time instead of TIME_UNCERTAIN. A chip whose
      // oscillator stopped is ignored: its time reads back cleanly and is wrong.
      g_rtc = new cauce::drivers::Ds3231Rtc(*g_bus);
      uint64_t rtcMs = 0;
      if (!g_rtc->present()) {
        g_logger->event(cauce::LogLevel::Warn, "RTC_ABSENT");
        delete g_rtc;
        g_rtc = nullptr;
      } else if (!g_clock.utcTimeValid() && g_rtc->timeTrustworthy() &&
                 g_rtc->readUtcMs(rtcMs)) {
        g_clock.setUtcMs(rtcMs);
        g_logger->event(cauce::LogLevel::Info, "RTC_TIME_RESTORED");
      } else if (!g_rtc->timeTrustworthy()) {
        g_logger->event(cauce::LogLevel::Warn, "RTC_TIME_UNTRUSTED oscillator stopped");
      }
    }
    if (sensors.sdArchiveEnabled) {
      // The archive reads LittleFS, so it can start before the first measurement and still
      // collect everything; a card that is absent here is retried from loop(), not fatal.
      static cauce::hal::Esp32SdCard card(SD_CS_PIN, SD_SPI_HZ);
      if (!card.mount()) g_logger->event(cauce::LogLevel::Warn, "SD_MOUNT_FAILED");
      g_archive = new cauce::app::ArchiveManager(*g_store, card, g_clock, *g_logger,
                                                 sensors.nodeId);
      g_archive->begin();
    }
    if (sensors.pmEnabled) {
      if (sensors.pmPms5003) {
        static cauce::hal::Esp32Uart pmUart(Serial1, PM_UART_RX_PIN, -1);
        g_pm = new cauce::drivers::Pms5003Driver(pmUart, g_clock, "PMS5003-1");
      } else {
        g_pm = new cauce::drivers::Sps30Driver(*g_bus, g_clock, "SPS30-1");
      }
      if (!addIfPresent(g_pm)) {
        delete g_pm;
        g_pm = nullptr;
      }
    }
    if (sensors.co2Enabled) {
      static cauce::hal::Esp32Uart co2Uart(Serial2, CO2_UART_RX_PIN, CO2_UART_TX_PIN);
      g_co2 = new cauce::drivers::Mhz19Driver(co2Uart, g_clock, "MHZ19C-1");
      if (!addIfPresent(g_co2)) {
        delete g_co2;
        g_co2 = nullptr;
      }
    }
    if (sensors.uvEnabled) {
      if (sensors.uvLtr390) {
        g_uv = new cauce::drivers::Ltr390Driver(*g_bus, "LTR390-1");
      } else {
        g_uv = new cauce::drivers::Veml6075Driver(*g_bus, "VEML6075-1");
      }
      if (!addIfPresent(g_uv)) {
        delete g_uv;
        g_uv = nullptr;
      }
    }
    if (sensors.lightningEnabled) {
      g_lightning = new cauce::drivers::As3935Driver(*g_bus, g_clock, "AS3935-1",
                                                     sensors.lightningIndoor);
      if (addIfPresent(g_lightning)) {
        pinMode(LIGHTNING_IRQ_PIN, INPUT);
        attachInterrupt(digitalPinToInterrupt(LIGHTNING_IRQ_PIN), onLightningIrq, RISING);
      } else {
        delete g_lightning;
        g_lightning = nullptr;
      }
    }
    if (sensors.soilTemperatureEnabled) {
      static cauce::hal::Esp32OneWire oneWire(ONE_WIRE_PIN);
      g_soilTemp = new cauce::drivers::Ds18b20Driver(oneWire, "DS18B20-1");
      if (!addIfPresent(g_soilTemp)) {
        delete g_soilTemp;
        g_soilTemp = nullptr;
      }
    }
    if (sensors.rainEnabled) {
      g_rain = new cauce::drivers::RainGaugeDriver("RAIN-1", sensors.rainMmPerTip);
      pinMode(RAIN_GAUGE_PIN, INPUT_PULLUP);
      attachInterrupt(digitalPinToInterrupt(RAIN_GAUGE_PIN), onRainTip, FALLING);
      g_scheduler->addSensor(g_rain);
    }
    static cauce::hal::Esp32AnalogInput adc;
    using Mapping = cauce::drivers::AnalogSensorDriver::Mapping;
    if (sensors.vaneEnabled) {
      addIfPresent(new cauce::drivers::WindVaneDriver(adc, VANE_ADC_PIN, "VANE-1", 3300.0f,
                                                      10000.0f, sensors.vaneOffsetDegrees));
    }
    if (sensors.soilMoistureEnabled) {
      addIfPresent(new cauce::drivers::AnalogSensorDriver(
          adc, SOIL_MOISTURE_ADC_PIN, "SOIL-1", "CAP-SOIL", cauce::Variable::SoilMoisture,
          Mapping::TwoPointPercent, sensors.soilMoistureDryMv, sensors.soilMoistureWetMv));
    }
    if (sensors.leafWetnessEnabled) {
      addIfPresent(new cauce::drivers::AnalogSensorDriver(
          adc, LEAF_WETNESS_ADC_PIN, "LEAF-1", "LEAF-GRID", cauce::Variable::LeafWetness,
          Mapping::TwoPointPercent, sensors.leafWetnessDryMv, sensors.leafWetnessWetMv));
    }
    if (sensors.irradianceEnabled) {
      addIfPresent(new cauce::drivers::AnalogSensorDriver(
          adc, IRRADIANCE_ADC_PIN, "IRR-1", "BPW34-TIA", cauce::Variable::SolarIrradiance,
          Mapping::Linear, sensors.irradianceIndexPerMv, 0.0f));
    }
    if (sensors.soilPotentialEnabled && sensors.soilPotentialAc) {
      addIfPresent(new cauce::drivers::GypsumAcDriver(
          *g_bus, adc, SOIL_POTENTIAL_ADC_PIN, "GYPSUM-1", sensors.soilPotentialKpaPerMv,
          sensors.soilPotentialOffsetKpa));
    } else if (sensors.soilPotentialEnabled) {
      addIfPresent(new cauce::drivers::AnalogSensorDriver(
          adc, SOIL_POTENTIAL_ADC_PIN, "GYPSUM-1", "GYPSUM-BLOCK",
          cauce::Variable::SoilWaterPotential, Mapping::Linear, sensors.soilPotentialKpaPerMv,
          sensors.soilPotentialOffsetKpa));
    }
    if (sensors.batteryMonitorEnabled) {
      addIfPresent(new cauce::drivers::AnalogSensorDriver(
          adc, BATTERY_ADC_PIN, "VBAT-1", "DIVIDER", cauce::Variable::BatteryVoltage,
          Mapping::Linear, sensors.batteryDividerRatio / 1000.0f, 0.0f));
    }
#endif
    g_scheduler->beginAllSensors();
  }

  g_apiRouter = new cauce::app::ApiRouter(*g_store, *g_configManager, g_clock,
                                          *g_logger, g_health);
  // WiFi mode is set here, before anything opens a socket, and not left to
  // NetworkManager later.
  //
  // WebServer::begin() on arduino-esp32 2.0.17 restarts the chip on hardware if the
  // radio has no mode yet: NetworkServer::begin() reaches for the default netif and
  // aborts rather than failing. It showed up as rst:0xc immediately after the route
  // registrations with 263 KB of free heap, so it was not memory, and with no
  // backtrace, so it was abort() and not a crash in our code.
  //
  // NetworkManager still sets up station and softAP; this only establishes the mode
  // early enough that opening a socket is legal.
  CAUCE_SETUP_STEP("web_server");
  WiFi.mode(WIFI_STA);
  g_webServer = new WebServer(80);
  g_apiServer = new cauce::app::Esp32ApiServer(*g_webServer, *g_apiRouter);
  g_apiServer->begin();
  g_portal = new cauce::app::Esp32CaptivePortal();
  g_portal->begin();

  {
    CAUCE_SETUP_STEP("sync_state");
    g_syncTransport = new cauce::hal::Esp32HttpSyncTransport();
    g_syncManager = new cauce::app::SyncManager(*g_store, *g_syncTransport,
                                                g_clock, *g_logger, g_fs,
                                                "/state/sync_state");
    g_syncManager->setNodeId(config.nodeId);
    g_syncManager->configureEndpoint(config.syncServerUrl, "");
    g_syncManager->setDeviceSecret(config.syncDeviceKey);
    g_syncManager->loadState();

    // Certificate authentication, when a seed *and* a certificate are both present.
    //
    // Both are required and the test is deliberately conjunctive. A seed alone cannot be used -
    // presenting a certificate header commits the central to certificate auth, and there is no
    // certificate to present - so a half-provisioned node is reported and left on HMAC rather
    // than half-migrated. The reverse (a certificate with no seed) is the same situation.
    //
    // A node with neither keeps the shared secret and is unaffected. That is the migration
    // path: re-provision with a seed and a certificate, and the next sync upgrades itself.
    const bool hasSeed = config.syncAuthSeedHex[0] != '\0';
    const bool hasCert = config.syncCertificate[0] != '\0';
    if (hasSeed != hasCert) {
      g_logger->event(cauce::LogLevel::Warn,
                      "NODE_AUTH_HALF_CONFIGURED falling back to the shared secret");
    } else if (hasSeed && hasCert) {
      uint8_t seed[32];
      if (!cauce::decodeSeedHex(config.syncAuthSeedHex, seed, sizeof(seed))) {
        // Unreachable: the parser refuses a malformed seed, so a config that loaded cannot
        // hold one. Checked anyway because the failure mode if it were wrong is a node that
        // signs with a key nobody knows, which fails as an invalid signature.
        g_logger->event(cauce::LogLevel::Error,
                        "NODE_AUTH_SEED_UNREADABLE falling back to the shared secret");
      } else {
        // Verify the certificate before it is presented. A node that cannot tell a CA-signed
        // certificate from an attacker's has no defence of its own - only the central's - and a
        // valid certificate naming a *different* node is exactly the case that passes there and
        // should not.
        g_certVerifier = new cauce::app::CertificateVerifier();
        g_certVerifier->pinCaPublicKey(config.caPublicKeyHex);
        const cauce::app::CertVerifyStatus verdict = g_certVerifier->verify(
            config.syncCertificate, config.nodeId, g_clock.utcTimeValid() ? g_clock.utcMs() : 0);
        if (verdict != cauce::app::CertVerifyStatus::Ok) {
          g_logger->eventf(cauce::LogLevel::Warn, "NODE_AUTH_CERT_REJECTED",
                           "reason=%s (%s)",
                           static_cast<int>(verdict),
                           cauce::app::describeCertVerify(verdict));
        } else {
          g_logger->eventf(cauce::LogLevel::Info, "NODE_AUTH_CERT_OK", "serial=%s",
                           g_certVerifier->serial());
        }
        g_nodeAuth = new cauce::app::NodeAuthenticator();
        g_nodeAuth->setCredential(seed, config.syncCertificate);
        g_challengeSource = new cauce::app::Esp32ChallengeSource();
        g_certAuth = new cauce::app::NodeCertificateAuth();
        g_certAuth->setAuthenticator(g_nodeAuth);
        g_certAuth->setChallengeSource(g_challengeSource);
        g_syncTransport->setAuthHeaderSource(g_certAuth);
        g_syncTransport->setNodeId(config.nodeId);
        g_logger->event(cauce::LogLevel::Info, "NODE_AUTH_CERTIFICATE enabled");
      }
    }
  }

  // Downlink. The central keeps offering a command until it sees its receipt,
  // so the executor has to remember applied ids in flash or the node would
  // re-run them on every poll.
  //
  // The actuator is loaded before the handlers are registered, because a handler
  // that arrives before it would have nothing to apply to and would report a
  // refusal for a reason the operator would not understand.
  g_actuator = new cauce::NodeActuator(g_fs, *g_logger, "/state/settings");
  g_actuator->load();
  g_commands = new cauce::app::CommandExecutor(g_fs, *g_logger,
                                               "/state/applied_commands");
  g_commands->loadApplied();
  g_commands->setHandler("set_sampling_interval", cmdSetSamplingInterval);
  g_commands->setHandler("set_sync_interval", cmdSetSyncInterval);
  g_commands->setHandler("request_resync", cmdRequestResync);
  g_commands->setHandler("set_led_mode", cmdSetLedMode);
  g_commands->setHandler("revoke_peer", cmdRevokePeer);
  g_syncManager->setCommandExecutor(g_commands);

  // Peer-to-peer and LoRa, both behind their configuration flags.
  //
  // Both subsystems have existed for a while with tests and no caller - a driver, a frame
  // format, fragmentation, acknowledgement and a forwarding loop that no node ever reached.
  // A component with tests and no caller is not half-done; it is a component that exists only
  // in the test binary, and every test of it proves something about code no board runs.
  {
    CAUCE_SETUP_STEP("lora");
    // Off by default, and reported at boot when it cannot come up. A node configured for LoRa
    // that silently never transmits is the failure this line exists to prevent.
    //
    // The pins are the ones `docs/en/HARDWARE.md` documents for the SX1276 hat. They are here
    // rather than in config because a *wrong* pin set does not fail loudly - it talks to
    // nothing and reads back noise - and putting the only correct set in one place beats
    // offering a configurable one nobody knows the values for.
    if (config.loraEnabled) {
      g_loraSpi = new cauce::hal::Esp32SpiBus(1000000, LORA_NSS_PIN);
      g_loraControl = new cauce::hal::Esp32RadioControl();
      const bool spiUp = g_loraSpi->begin();
      // SCK=18, MISO=19, MOSI=23; NSS=5, RESET=14, DIO0=26. No BUSY (an SX126x signal) and
      // no DIO1: GPIO32/33 are ADC1 inputs the pilot station needs for its analogue probes.
      g_loraRadio = new cauce::hal::Sx1276Radio(*g_loraSpi, *g_loraControl,
                                                 /*resetPin=*/14, /*dio0Pin=*/26,
                                                 cauce::hal::Sx1276Radio::kPinNotWired,
                                                 cauce::hal::Sx1276Radio::kPinNotWired);
      cauce::hal::Sx1276Config loraConfig{};
      const bool regionKnown = cauce::hal::loraDefaultsFor(config.loraRegion, loraConfig);
      const bool radioUp = regionKnown && spiUp && g_loraRadio->begin(loraConfig);
      if (!regionKnown) {
        // Said by name, because "the radio did not come up" and "the region is not one this
        // build knows" have opposite fixes and the same symptom otherwise.
        g_logger->eventf(cauce::LogLevel::Warn, "LORA_REGION_UNKNOWN region=%s",
                         config.loraRegion);
      }
      if (radioUp) {
        g_loraTransport = new cauce::app::LoRaSyncTransport(*g_loraRadio, g_clock);
        // The frame budget comes from the spreading factor the radio was configured with, not
        // from the transport's default, so a slower region setting never builds a frame the
        // air interface cannot carry.
        g_loraTransport->setRadioPayloadBytes(g_loraRadio->maxPayloadBytes());
        // A batch blocks the loop for its airtime plus the acknowledgement wait. If the task
        // watchdog could not be raised it is 5 s (see setup), so the wait stays well inside
        // that; a gateway on the same LAN as the central answers in well under a second.
        g_loraTransport->setAckTimeoutMs(3000);
        const cauce::app::LoRaSigningStatus signing =
            cauce::app::configureLoRaSigning(*g_loraTransport, config);
        if (cauce::app::loraSigningUsable(signing)) {
          // Its own SyncManager: a node with LoRa relays through a gateway rather than reaching
          // the central itself, and that is a different transport with different credentials,
          // not a second endpoint on the HTTP one.
          g_loraSync = new cauce::app::SyncManager(*g_store, *g_loraTransport, g_clock,
                                                    *g_logger, g_fs, "/state/lora_sync");
          g_loraSync->setNodeId(config.nodeId);
          g_loraSync->setDeviceSecret(config.syncDeviceKey);
          g_loraSync->setSyncIntervalS(config.loraSyncIntervalS);
          // The transport ignores the URL; SyncManager only needs to know an endpoint exists.
          g_loraSync->configureEndpoint("lora:gateway", nullptr);
          g_loraSync->loadState();
          // The radio is the link. Whether a gateway is listening is learned per batch from
          // the acknowledgement, the same way an HTTP sync learns whether the central is up.
          g_loraSync->onNetworkConnected();
          g_logger->eventf(cauce::LogLevel::Info, "LORA_ENABLED",
                           "region=%s spi=%d signing=%s payload=%u", config.loraRegion,
                           spiUp ? 1 : 0, cauce::app::loraSigningStatusName(signing),
                           static_cast<unsigned>(g_loraTransport->radioPayloadBytes()));
        } else {
          // Not started: every frame would be refused by the central, and a link that
          // transmits refused frames looks alive while delivering nothing.
          g_logger->eventf(cauce::LogLevel::Warn, "LORA_SIGNING_UNUSABLE",
                           "algorithm=%s status=%s", config.loraFrameAlgorithm,
                           cauce::app::loraSigningStatusName(signing));
        }
      } else {
        g_logger->event(cauce::LogLevel::Warn, "LORA_UNAVAILABLE the radio did not come up");
      }
    }
  }

  {
    CAUCE_SETUP_STEP("peer_exchange");
    g_peerMarks = new cauce::app::PeerWatermarks(g_fs, config.peerStatePath);
    g_peerMarks->load();
    if (g_archive != nullptr) g_archive->setPeerSource(g_peerMarks);
    if (config.peerEnabled) {
      g_peerRadio = new cauce::hal::Esp32PeerRadio();
      g_peerDiscovery = new cauce::hal::Esp32PeerDiscovery(config.peerChannel);
      g_peerDiscovery->setNodeId(config.nodeId);
      const bool radioUp = g_peerRadio->begin(config.peerChannel);
      const bool discoveryUp = g_peerDiscovery->begin();
      g_peerExchange = new cauce::app::Esp32PeerExchange(*g_store, *g_peerMarks,
                                                         g_peerRadio, g_peerDiscovery);
      // Authentication first: frames are signed with this node's Ed25519 seed and merged only
      // from neighbours in peer_keys. A node without a seed cannot take part, and a malformed
      // keyring trusts nobody rather than half of the list.
      uint8_t seed[32];
      const bool haveSeed = cauce::decodeSeedHex(config.syncAuthSeedHex, seed, sizeof(seed));
      const bool keyringOk = g_peerKeyring.parse(config.peerKeys);
      // Revocations outrank peer_keys: a retired node stays out even if its line is still
      // in the config.
      const size_t revokedSize = g_fs.fileSize(kPeerRevokedPath);
      if (revokedSize > 0 && revokedSize < cauce::PeerKeyring::kRevokedTextBytes) {
        char revoked[cauce::PeerKeyring::kRevokedTextBytes] = {};
        if (g_fs.readRange(kPeerRevokedPath, 0, reinterpret_cast<uint8_t*>(revoked),
                           revokedSize)) {
          g_peerKeyring.parseRevoked(revoked);
        }
      }
      g_peerExchange->setAuthentication(&g_peerKeyring, haveSeed ? seed : nullptr);
      volatile uint8_t* wipe = seed;
      for (size_t i = 0; i < sizeof(seed); ++i) wipe[i] = 0;
      if (!haveSeed || !keyringOk) {
        g_logger->eventf(cauce::LogLevel::Warn, "PEER_EXCHANGE_UNAUTHENTICATED",
                         "seed=%d keyring=%d", haveSeed ? 1 : 0, keyringOk ? 1 : 0);
        g_peerExchange->disable();
      } else if (g_peerExchange->enable()) {
        g_peerDriver = new cauce::app::PeerExchangeDriver(*g_peerExchange, *g_peerDiscovery,
                                                         *g_store, g_clock, config.nodeId,
                                                         config.peerIntervalS);
        // CA-vouched neighbours: this node announces its own credential, and trusts any
        // neighbour whose credential the pinned CA signed. Both halves are optional; without
        // them peer_keys is the whole trust list, as before.
        uint8_t raw[120];
        const bool haveCredential =
            config.peerCredentialHex[0] != '\0' && hexDecode(config.peerCredentialHex, raw, 120);
        if (haveCredential) g_peerDiscovery->setCredential(raw);
        uint8_t caKey[32];
        const bool haveCa =
            config.caPublicKeyHex[0] != '\0' && hexDecode(config.caPublicKeyHex, caKey, 32);
        if (haveCa) g_peerDriver->setAuthority(caKey, &g_peerKeyring);
        g_logger->eventf(cauce::LogLevel::Info, "PEER_EXCHANGE_ENABLED",
                         "channel=%u listed=%u ca=%d credential=%d interval_s=%lu",
                         static_cast<unsigned>(config.peerChannel),
                         static_cast<unsigned>(g_peerKeyring.size()), haveCa ? 1 : 0,
                         haveCredential ? 1 : 0,
                         static_cast<unsigned long>(config.peerIntervalS));
      } else {
        // Said at boot because a node configured for peer exchange and not getting it is the
        // exact failure that otherwise presents as "the feature does not work".
        g_logger->eventf(cauce::LogLevel::Warn, "PEER_EXCHANGE_UNAVAILABLE",
                         "radio=%d discovery=%d channel=%u", radioUp ? 1 : 0,
                         discoveryUp ? 1 : 0, static_cast<unsigned>(config.peerChannel));
      }
    }
  }


  {
    CAUCE_SETUP_STEP("wifi_controller");
    g_netController = new cauce::hal::Esp32WifiController();
    g_networkManager = new cauce::app::NetworkManager(
        *g_netController, g_clock, *g_logger, config, config.nodeId);
  }

  {
    CAUCE_SETUP_STEP("ota_manager");
    g_otaCatalog = new cauce::app::Esp32ManifestSource();
    g_otaCatalog->configure(config.otaManifestUrl, config.nodeId);
    g_otaReader = new cauce::app::Esp32FirmwareReader();
    g_otaInstaller = new cauce::app::Esp32FirmwareInstaller();
    g_otaManager = new cauce::app::OtaManager(*g_otaCatalog, *g_otaReader,
                                              *g_otaInstaller, g_clock,
                                              *g_logger);
    g_otaManager->setFirmwareVersion(cauce::Versions::kFirmware);
    g_otaManager->setSafetyHooks(&freeHeapBytes, nullptr);
    g_otaManager->setRebootHook(&espRestartNow);
// A named wrapper rather than the function itself: `esp_task_wdt_reset` returns esp_err_t,
// and a function pointer is not convertible to `void(*)()` regardless of the caller
// ignoring the result. The wrapper says the return value is deliberately discarded.
g_otaManager->setFeedHook(&feedOtaWatchdog);
    if (config.syncDeviceKey[0] != '\0') {
      // `otaManifestKey` when configured, `syncDeviceKey` otherwise.
      //
      // The fallback is what the previous version did unconditionally, and it is the coupling
      // this field exists to remove: the secret that authorises a firmware image was the same
      // secret every measurement arrived under. It is kept, because a node provisioned before
      // this existed has nothing else, and failing closed here would strand every deployed node
      // on its next update - trading a real exposure for a guaranteed outage.
      //
      // Reported once, loudly, because a deployment that has been authorising firmware with
      // its data secret is exactly the one that needs to hear about it.
      const char* manifestSecret =
          config.otaManifestKey[0] != '\0' ? config.otaManifestKey : config.syncDeviceKey;
      if (config.otaManifestKey[0] == '\0') {
        g_logger->event(cauce::LogLevel::Warn,
                        "OTA_KEY_SHARED_WITH_DATA_SECRET set ota_manifest_key to separate "
                        "the update channel");
      }
      uint8_t manifestKey[32];
      cauce::sha256(reinterpret_cast<const uint8_t*>(manifestSecret),
                    std::strlen(manifestSecret), manifestKey);
      g_otaManager->setManifestKey(manifestKey);
    } else {
      // Said once, loudly, at boot. The manager will refuse every update with
      // OTA_NO_MANIFEST_KEY, and an operator who sees that in the field should be able to
      // find out here why, rather than discovering it as a node that never updates.
      g_logger->event(cauce::LogLevel::Warn,
                      "OTA_UNSIGNED_NO_DEVICE_KEY updates will be refused");
    }
    // The offline release key outranks both secrets above. The config parser already refused
    // anything but 64 hex characters, so a set field decodes.
    uint8_t releaseKey[32];
    if (config.otaPublicKey[0] != '\0' && hexDecode(config.otaPublicKey, releaseKey, 32)) {
      g_otaManager->setReleasePublicKey(releaseKey);
      uint8_t nextKey[32];
      const bool rotating = config.otaPublicKeyNext[0] != '\0' &&
                            hexDecode(config.otaPublicKeyNext, nextKey, 32);
      if (rotating) g_otaManager->setNextReleasePublicKey(nextKey);
      g_logger->eventf(cauce::LogLevel::Info, "OTA_RELEASE_KEY",
                       "ed25519 signatures required next_key=%d", rotating ? 1 : 0);
    }
  }

  esp_task_wdt_reset();
  // Marks this boot as having finished, so the *next* boot will not report it as a re-attempt.
  // Written after the log line: if the reset happens between the two, the honest record is
  // "did not complete", and this boot genuinely did not.
  g_bootDiag.complete(currentResetReason());
  g_logger->eventf(cauce::LogLevel::Info, "BOOT_COMPLETE",
                   "firmware=%s node=%s api=80", cauce::Versions::kFirmware,
                   config.nodeId);
}

// A factory check reachable from a serial monitor while the node is already running.
//
// Why this exists at all, given `bench_main.cpp` already has a self-test: the failing case is
// a board that *will not boot*. A separate firmware for the factory means the factory needs a
// second flash step and a second bootloader state, and the checks a line operator wants -
// does flash work, does the config round-trip, does storage survive a reopen - are all
// reachable from a node that booted. What genuinely needs the bench image is the sensor, the
// radio and the signed sync, and those are the ones that stay there.
//
// Deliberately not free-running: waiting for a character costs nothing and printing 2000
// records nobody asked for costs the watchdog's whole margin on a board that is also trying to
// serve HTTP.
void maybeRunSerialFactoryCheck() {
  if (Serial.available() <= 0) return;
  const char c = static_cast<char>(Serial.read());
  if (c != 't') return;

  Serial.println("\n=== CAUCE factory check ===");
  int failures = 0;
  int skipped = 0;
  char detail[96];

  const auto say = [&](const char* what, bool ok, const char* text) {
    Serial.printf("%-30s %s  %s\n", what, ok ? "PASS" : "FAIL", text);
    if (!ok) ++failures;
  };
  const auto skip = [&](const char* what, const char* why) {
    Serial.printf("%-30s %s  %s\n", what, "SKIP", why);
    ++skipped;
  };

  // The sensor is asked for here and not deferred to the bench image, because a unit with a
  // dead BME280 is the single most common field failure and it is one I2C transaction.
  CAUCE_SETUP_STEP("factory_sensor");
  {
    cauce::hal::Esp32WireBus bus(21, 22, 100000);
    bus.begin();
    cauce::drivers::Bme280Driver bme(bus, g_clock, "BME280-FACTORY");
    const bool began = bme.begin();
    cauce::drivers::Reading reading;
    const bool read = bme.read(cauce::Variable::AirTemperature, reading);
    // An absent bus reports a clean read of zero, and "0.00" on a line screen reads like a
    // real number. The plausibility bound is in the assertion rather than left to the operator.
    const bool plausible = reading.value > -40.0f && reading.value < 85.0f;
    std::snprintf(detail, sizeof(detail), "begin=%d status=%d value=%.2f",
                  began ? 1 : 0, static_cast<int>(reading.status),
                  static_cast<double>(reading.value));
    say("sensor read", began && read && plausible, detail);
  }

  CAUCE_SETUP_STEP("factory_config");
  {
    cauce::NodeConfig probe;
    cauce::ConfigManager reader(g_fs, "/config/cauce.conf");
    const auto status = reader.load(probe);
    std::snprintf(detail, sizeof(detail), "status=%d node=%s", static_cast<int>(status),
                  probe.nodeId);
    if (probe.syncDeviceKey[0] == '\0') {
      skip("provisioned", "no sync_device_key");
    } else {
      say("provisioned", status == cauce::ConfigLoadStatus::Loaded, detail);
    }
  }

  CAUCE_SETUP_STEP("factory_storage");
  {
    // Its own directory. Writing into /data would interleave with real measurements and make a
    // failing check ambiguous about what it damaged.
    cauce::LogStorageRepository store(g_fs, "/factory_check", 64u * 1024u);
    const bool opened = store.open();
    cauce::Measurement record{};
    std::snprintf(record.nodeId, sizeof(record.nodeId), "FACTORY-CHECK");
    record.sequence = 1;
    record.timestampUtcMs = 1787356800000ULL;
    record.value = 21.5f;
    record.variable = cauce::Variable::AirTemperature;
    record.quality = cauce::Quality::Valid;
    const bool appended = opened && store.append(record);

    // Reopening is the part that matters: it is what a power cycle does, and it is where the
    // checkpoint and the scan run, which is where the stack overflow lived.
    cauce::LogStorageRepository reopened(g_fs, "/factory_check", 64u * 1024u);
    const bool okReopen = reopened.open();
    cauce::Measurement first{};
    cauce::QueryStats stats{};
    const uint32_t found = reopened.query(0, UINT64_MAX, 0, &first, 1, stats);
    std::snprintf(detail, sizeof(detail), "records=%u value=%.2f",
                  static_cast<unsigned>(reopened.totalRecords()),
                  static_cast<double>(first.value));
    say("storage round trip", appended && okReopen && found == 1 &&
                                first.value == record.value,
        detail);
  }

  Serial.printf("\nFACTORY_RESULT %s failures=%d skipped=%d\n",
                failures == 0 ? "PASS" : "FAIL", failures, skipped);
  Serial.flush();
}

void loop() {
  esp_task_wdt_reset();
  maybeRunSerialFactoryCheck();
  // Downlink actuation, applied at the top of the loop rather than inside the
  // handler. The command usually arrives in the same batch as the sync response,
  // so a change made during ingestion would be racing the code that reads it.
  if (g_actuator != nullptr) {
    // A resync request is honoured by resetting the retry backoff rather than by
    // poking the scheduler: the command usually arrives with a sync response that
    // already failed, and the reason it is still failing is a backoff that has not
    // expired.
    if (g_actuator->consumeResyncRequest()) {
      g_syncManager->requestSyncNow();
      g_logger->event(cauce::LogLevel::Info, "resync_requested_by_command");
    }
    if (g_actuator->isDirty()) {
      // Written once per change rather than once per loop: flash does not care
      // that the setting did not change again ten milliseconds later.
      if (g_actuator->persist()) {
        const auto& s = g_actuator->settings();
        g_scheduler->setSamplingInterval(s.samplingIntervalSeconds);
        g_syncManager->setSyncIntervalS(s.syncIntervalSeconds);
        g_logger->eventf(cauce::LogLevel::Info, "settings_applied",
                         "sampling_s=%u sync_s=%u led=%u",
                         static_cast<unsigned>(s.samplingIntervalSeconds),
                         static_cast<unsigned>(s.syncIntervalSeconds),
                         static_cast<unsigned>(s.ledMode));
      }
    }
  }
  g_networkManager->tick();
  g_health.netState = g_networkManager->state();
  g_health.rssiDbm = g_netController->rssiDbm();
  // The sync manager is configured in setup() and can be triggered by a command from
  // `requestSyncNow()`, but nothing ever drove it: `loop()` talked to it and never asked it
  // to do its work. The whole LoRa/Wi-Fi sync path - batching, signing, transport, acks -
  // was built, tested and never ran, which is the "tests and no caller" shape recorded in
  // STATUS row 12s.
  //
  // It is ticked after the network so `onNetworkConnected()` has already fired this pass,
  // and after the scheduler so a measurement taken now is a candidate for this tick rather
  // than the next one. `tick()` is itself interval-aware: calling it every loop is cheap and
  // it only does work when the interval has elapsed or a sync was requested.
  if (g_syncManager != nullptr) {
    g_syncManager->tick();
  }
  if (g_lightning != nullptr) g_lightning->service();
  if (g_peerDriver != nullptr) {
    // A round signs a frame per neighbour, which takes time on this CPU; the watchdog is fed
    // first so a round on a busy site cannot be mistaken for a hang.
    esp_task_wdt_reset();
    g_peerDriver->tick();
  }
  g_scheduler->tick();
  const auto& counters = g_scheduler->counters();
  g_health.uptimeMs = g_clock.monotonicMs();
  g_health.utcTimeValid = g_clock.utcTimeValid();
  g_health.measurementCount = counters.measurementCount;
  g_health.storedCount = counters.storedCount;
  g_health.invalidCount = counters.invalidCount;
  g_health.suspectCount = counters.suspectCount;
  g_health.readFailures = counters.readFailures;
  g_health.storageFailures = counters.storageFailures;
  g_health.lastSuccessUtcMs = counters.lastSuccessUtcMs;
  g_health.storageRecords = g_store->totalRecords();
  g_health.storageBytes = g_store->totalBytes();
  if (g_archive != nullptr) {
    g_archive->tick();
    g_health.archiveState = cauce::app::archiveStateName(g_archive->state());
    g_health.archivedRecords = g_archive->counters().archived;
    g_health.archiveLag = g_archive->lag();
    g_health.archiveFailures = g_archive->counters().writeFailures;
    g_health.archiveGapRecords = g_archive->counters().gapRecords;
  }
  const bool linkUp =
      (g_health.netState == cauce::app::NetState::Connected ||
       g_health.netState == cauce::app::NetState::Degraded);
  if (g_loraSync != nullptr) {
    // Records Wi-Fi already delivered are not sent again over the air: airtime is the scarce
    // resource on this link, and the central would only deduplicate them.
    g_loraSync->adoptDeliveredThrough(g_syncManager->lastAckedSequence());
    // LoRa carries the data whenever Wi-Fi is not: no link, no central configured, or a sync
    // that is currently failing. A node with both keeps the faster path and the radio as
    // fallback.
    const bool wifiDelivering = linkUp && g_activeConfig.syncServerUrl[0] != '\0' &&
                                g_syncManager->consecutiveFailures() == 0;
    if (!wifiDelivering) {
      esp_task_wdt_reset();
      g_loraSync->tick();
    }
  }
  if (linkUp) {
    if (!g_ntpConfigured) {
      configTime(static_cast<long>(g_activeConfig.timezoneOffsetMin) * 60L, 0,
                 g_activeConfig.ntpServer);
      g_ntpConfigured = true;
    }
    // Once NTP has really synchronised (not merely "the clock looks valid", which is also true
    // after seeding from the RTC), write the time back to the DS3231 so the next offline boot
    // starts from it.
    if (g_rtc != nullptr && !g_rtcWrittenFromNtp &&
        sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED) {
      g_rtcWrittenFromNtp = g_rtc->writeUtcMs(g_clock.utcMs());
      g_logger->eventf(cauce::LogLevel::Info, "RTC_SET_FROM_NTP", "ok=%d",
                       g_rtcWrittenFromNtp ? 1 : 0);
    }
    g_syncManager->onNetworkConnected();
    g_syncManager->tick();
  } else {
    g_syncManager->onNetworkLost();
  }
  g_otaManager->tick();
  confirmBootIfPending(counters.measurementCount);
  g_portal->begin();
  g_portal->processNextRequest();
  g_apiServer->handleClient();
  maybeDeepSleep();
}

// A freshly flashed image stays PENDING_VERIFY until the node proves it can
// work. Without this an image that crashes on the first scheduler tick would
// stay installed forever, because nothing would ever mark it valid or roll it
// back. Evidence is deliberately weak-but-real: storage is writable, nothing
// failed writing, and either a measurement landed or the grace window passed.
void confirmBootIfPending(uint32_t measurementCount) {
  if (g_bootConfirm == nullptr) return;
  if (!g_otaControl->isPendingVerify()) return;
  cauce::app::BootSelfTest selfTest;
  selfTest.storageWritable = true;
  selfTest.measurementsStored = measurementCount;
  selfTest.storageFailures = g_health.storageFailures;
  selfTest.uptimeMs = static_cast<uint32_t>(g_clock.monotonicMs());
  if (!g_bootConfirm->tick(selfTest)) {
    g_health.storageFailures += 1;
  }
}

void maybeDeepSleep() {
  if (!g_activeConfig.deepSleepEnabled) return;
  const cauce::app::OtaState ota = g_otaManager->state();
  if (ota == cauce::app::OtaState::Downloading ||
      ota == cauce::app::OtaState::Checking ||
      ota == cauce::app::OtaState::RebootPending) {
    return;
  }
  const bool linkUp =
      (g_health.netState == cauce::app::NetState::Connected ||
       g_health.netState == cauce::app::NetState::Degraded);
  const size_t stored = g_store->totalRecords();
  // Stamp the last *newly stored* measurement, not "a loop where data was
  // pending". Otherwise msSinceLastMeasurement would reset on every
  // iteration while records await ack and the node would never sleep.
  if (stored != g_lastStoredSeen) {
    g_lastStoredSeen = stored;
    g_lastMeasurementMs = g_clock.monotonicMs();
  }
  cauce::app::DeepSleepInputs in;
  in.enabled = true;
  in.samplingIntervalS = g_activeConfig.samplingIntervalS;
  in.syncIntervalS = g_activeConfig.syncIntervalS;
  in.batteryV = g_health.batteryVoltageV;
  in.networkConnected = linkUp;
  in.portalActive = g_portal->started();
  in.storageHasPendingSync = stored > g_syncManager->lastAckedSequence();
  in.msSinceLastMeasurement = g_clock.monotonicMs() - g_lastMeasurementMs;
  in.msSinceBoot = g_clock.monotonicMs();
  const cauce::app::SleepPlan plan = g_sleepController.evaluate(in);
  if (plan.decision != cauce::app::SleepDecision::Sleep) return;
  g_logger->eventf(cauce::LogLevel::Info, "DEEP_SLEEP_ENTER",
                   "seconds=%u reason=%s", plan.sleepS, plan.reason);
  cauce::app::Esp32Sleeper::enterDeepSleep(plan.sleepS);
}

#else
#error "CAUCE firmware targets ESP32 or host simulation"
#endif

#else

#include "cauce/app/StdoutLogSink.h"
#include "cauce/hal/ManualClock.h"

using namespace cauce;

namespace {

uint64_t g_sharedUtcMs = 1787356800000ULL;

int runHostSimulation() {
  hal::MemoryFileSystem fs;
  LogStorageRepository store(fs, "data", 4096);
  hal::ManualClock clock(g_sharedUtcMs);
  app::StdoutLogSink sink;
  Logger logger(sink);
  ValidationEngine validator(defaultThresholds());

  logger.eventf(LogLevel::Info, "BOOT", "firmware=%s protocol=%u hw=%s",
                Versions::kFirmware, Versions::kProtocol,
                Versions::kHardwareRevision);

  app::MeasurementScheduler scheduler(clock, store, validator, logger);
  scheduler.setNodeId("CAUCE-SIM");
  scheduler.setSamplingInterval(60);

  drivers::SimulationProfile profile;
  drivers::SimulatedSensorDriver sensor("SIM-A", profile, &g_sharedUtcMs);
  scheduler.addSensor(&sensor);

  store.open();
  scheduler.setSequenceStart(store.lastSequence());
  scheduler.beginAllSensors();

  for (int cycle = 1; cycle <= 48; ++cycle) {
    if (cycle == 20) {
      sensor.injectFault(drivers::SimulatedSensorDriver::Fault::Frozen);
      logger.eventf(LogLevel::Warn, "SCENARIO", "event=FROZEN_SENSOR cycle=%d",
                    cycle);
    }
    if (cycle == 32) {
      sensor.injectFault(drivers::SimulatedSensorDriver::Fault::OutOfRange);
      logger.eventf(LogLevel::Warn, "SCENARIO", "event=OUT_OF_RANGE cycle=%d",
                    cycle);
    }
    if (cycle == 34) {
      sensor.injectFault(drivers::SimulatedSensorDriver::Fault::Disconnect);
      logger.eventf(LogLevel::Warn, "SCENARIO", "event=DISCONNECTED cycle=%d",
                    cycle);
    }
    clock.advanceMs(60000);
    g_sharedUtcMs = clock.utcMs();
    sensor.setUtcMs(g_sharedUtcMs);
    scheduler.tick();
  }
  sensor.injectFault(drivers::SimulatedSensorDriver::Fault::None);
  clock.advanceMs(60000);
  g_sharedUtcMs = clock.utcMs();
  sensor.setUtcMs(g_sharedUtcMs);
  scheduler.tick();

  Measurement latest{};
  if (store.latest(latest)) {
    logger.eventf(LogLevel::Info, "LATEST_RECORD",
                  "seq=%lu var=%s value=%.2f q=%s",
                  static_cast<unsigned long>(latest.sequence),
                  variableName(latest.variable),
                  static_cast<double>(latest.value),
                  qualityName(latest.quality));
  }

  Measurement page[16];
  QueryStats stats{};
  const size_t n = store.query(0, UINT64_MAX, 0, page, 16, stats);
  logger.eventf(LogLevel::Info, "QUERY_SAMPLE", "matched=%lu returned=%lu",
                static_cast<unsigned long>(stats.matched),
                static_cast<unsigned long>(n));

  const uint32_t corrupted = store.integrityCheck();
  logger.eventf(LogLevel::Info, "INTEGRITY_CHECK", "corrupted_frames=%lu total_records=%lu bytes=%lu",
                static_cast<unsigned long>(corrupted),
                static_cast<unsigned long>(store.totalRecords()),
                static_cast<unsigned long>(store.totalBytes()));

  {
    Measurement window[64];
    QueryStats wstats{};
    const size_t gotRecords =
        store.query(0, UINT64_MAX, 0, window, 64, wstats);

    float temps[64];
    const uint32_t nTemps =
        extractVariableValues(window, static_cast<uint32_t>(gotRecords),
                              Variable::AirTemperature, temps, 64);
    SampleStats stats;
    float scratch[64];
    if (computeSampleStats(temps, nTemps, stats, scratch, 64)) {
      logger.eventf(LogLevel::Info, "STATS_AIR_TEMPERATURE",
                    "n=%lu mean=%.2f min=%.2f max=%.2f std=%.2f p95=%.2f",
                    static_cast<unsigned long>(stats.count),
                    static_cast<double>(stats.mean),
                    static_cast<double>(stats.minValue),
                    static_cast<double>(stats.maxValue),
                    static_cast<double>(stats.stdDev),
                    static_cast<double>(stats.p95));
    }

    AggregateBucket buckets[8];
    const uint32_t nBuckets = aggregateBuckets(
        window, static_cast<uint32_t>(gotRecords),
        Variable::AirTemperature, 300, buckets, 8);
    logger.eventf(LogLevel::Info, "AGGREGATION_5MIN", "buckets=%lu",
                  static_cast<unsigned long>(nBuckets));

    const double exposureH =
        exposureHoursAbove(window, static_cast<uint32_t>(gotRecords), 30.0f);
    logger.eventf(LogLevel::Info, "EXPOSURE_HOURS_ABOVE_30C", "hours=%.3f",
                  exposureH);
  }

  {
    ChunkedExporter exporter(store, ChunkedExporter::Format::Csv, 0,
                             UINT64_MAX);
    char csvChunk[384];
    size_t printed = 0;
    while (!exporter.done() && printed < 2) {
      const size_t n = exporter.next(csvChunk, sizeof(csvChunk));
      if (n == 0) break;
      char firstLine[192] = {0};
      size_t lineLen = 0;
      while (lineLen + 1 < n && csvChunk[lineLen] != '\n') ++lineLen;
      std::memcpy(firstLine, csvChunk, lineLen < sizeof(firstLine) - 1
                                           ? lineLen
                                           : sizeof(firstLine) - 1);
      logger.eventf(LogLevel::Info, "CSV_PREVIEW", "%s", firstLine);
      ++printed;
    }
  }

  store.applyRetentionPolicy(2048);
  logger.eventf(LogLevel::Info, "RETENTION_APPLIED",
                "bytes_after=%lu segments=%lu",
                static_cast<unsigned long>(store.totalBytes()),
                static_cast<unsigned long>(store.segments().size()));

  const auto& c = scheduler.counters();
  logger.eventf(LogLevel::Info, "SUMMARY",
                "measured=%lu stored=%lu invalid=%lu suspect=%lu read_failures=%lu",
                static_cast<unsigned long>(c.measurementCount),
                static_cast<unsigned long>(c.storedCount),
                static_cast<unsigned long>(c.invalidCount),
                static_cast<unsigned long>(c.suspectCount),
                static_cast<unsigned long>(c.readFailures));
  return 0;
}

}  // namespace

int main() { return runHostSimulation(); }

#endif
