#pragma once

#include <stdint.h>                                                 /// Standard fixed-width integer types.
#include <pgmspace.h>                                               /// PROGMEM storage and the _P string functions.
#include "mqttTopics.hpp"                                           /// Topic formats and the buffer sizes derived from them.

/// @brief Handles Home Assistant MQTT auto-discovery.
/// All HA-specific strings, enums, and publish logic live here; handlers provide only typed data.
/// HADiscovery never touches the PubSubClient directly: it builds topic+payload and hands them to a
/// raw-publish callback supplied by the owner (Connectivity), which is the sole PubSubClient owner and
/// publishes under its mutex. A plain function pointer (not a Connectivity reference) keeps this
/// library free of any dependency back on connectivity.
class HADiscovery {
public:
  /// @brief Raw-publish callback signature: publishes `payload` to an absolute `topic`.
  using PublishFn = bool (*)(void* ctx, const char* topic, const char* payload, bool retained);

  /// @brief Supported Home Assistant MQTT component types.
  enum class EntityType : uint8_t {
    sensor,
    binary_sensor,
    button,
  };
  /// @brief Supported HA `state_class` values.
  enum class StateClass : uint8_t {
    none,
    measurement,
    total_increasing,
  };
  /// @brief Supported HA `device_class` values.
  enum class DeviceClass : uint8_t {
    none,
    connectivity,
    restart,
    temperature,
    humidity,
    illuminance,
  };

  /// @brief Typed discovery configuration for a single entity.
  /// Construct via the factory methods: `EntityConfig::sensor()`, `::button()`, `::binarySensor()`.
  struct EntityConfig {
    // clang-format off
    EntityType   type               = EntityType::sensor;
    const char*  name               = nullptr;  // PROGMEM: human-readable entity name.
    const char*  valueTemplate      = nullptr;  // PROGMEM: Jinja2 template to extract state value.
    const char*  payloadPress       = nullptr;  // PROGMEM: command name for button (e.g. "reboot"); HADiscovery wraps it as {"cmd":"<value>"}.
    const char*  payloadOn          = nullptr;  // PROGMEM: binary_sensor on-payload string.
    const char*  payloadOff         = nullptr;  // PROGMEM: binary_sensor off-payload string.
    const char*  unit               = nullptr;  // PROGMEM: unit of measurement (e.g. "CPM").
    StateClass   stateClass         = StateClass::none;
    DeviceClass  deviceClass        = DeviceClass::none;
    const char*  icon               = nullptr;  // PROGMEM: Material Design icon (e.g. "mdi:remote").
    const char*  attributesTemplate = nullptr;  // PROGMEM: Jinja2 template for JSON attributes.
    bool         isCommandTopic     = false;    // true → command_topic; false → state_topic.
    bool         skipAvailability   = false;    // true → omit availability block and json_attributes_topic (use for the availability entity itself).
    // clang-format on
    /// @brief Creates config for a sensor entity.
    static EntityConfig sensor(const char* name, const char* valueTemplate,
                               const char* unit = nullptr,
                               StateClass stateClass = StateClass::none,
                               DeviceClass deviceClass = DeviceClass::none,
                               const char* icon = nullptr,
                               const char* attributesTemplate = nullptr);

    /// @brief Creates config for a button entity. HADiscovery wraps `cmdValue` as `{"cmd":"<cmdValue>"}`.
    static EntityConfig button(const char* name, const char* cmdValue,
                               DeviceClass deviceClass = DeviceClass::none);

    /// @brief Creates config for a binary_sensor entity.
    static EntityConfig binarySensor(const char* name, const char* valueTemplate,
                                     const char* payloadOn, const char* payloadOff,
                                     DeviceClass deviceClass = DeviceClass::none,
                                     const char* icon = nullptr);
  };

  /// @brief Discovery configuration for a device this one speaks for (all pointers are RAM
  /// strings, not PROGMEM). A CAN node behind a gateway is one; so is a probe a thermometer
  /// presents as a device of its own.
  struct SubDeviceConfig {
    const char* deviceId = nullptr;            // RAM: unique device identifier  (e.g. "esp32_can_aabbccddeeff_alert1").
    const char* deviceName = nullptr;          // RAM: human-readable device name (e.g. "ALERT1 ddeeff").
    const char* swVersion = nullptr;           // RAM: sw version string         (e.g. "1234 (deadbeef)").
    const char* subDeviceAvailTopic = nullptr; // RAM: the sub-device's own availability topic, for the dual-availability block.
    const char* dataSubtopic = nullptr;        // RAM: driver's MQTT subtopic for state_topic (e.g. "alert2").
    const char* hwVersion = nullptr;           // PROGMEM or RAM: hardware version string (e.g. "ATmega328P").
    bool skipSubDeviceAvailability = false; // true → this device's availability alone; for a sub-device with no LWT of its own.
  };

  /// HA MQTT binary sensor protocol strings for the connectivity entity — shared with sub-device drivers.
  static constexpr const char PROGMEM connName[] = "Connection";
  static constexpr const char PROGMEM connValueTpl[] = "{{ value_json.state }}";
  static constexpr const char PROGMEM connPayloadOn[] = "online";
  static constexpr const char PROGMEM connPayloadOff[] = "offline";

  /// @brief Constructs the HADiscovery instance with references to the MQTT client and topic strings.
  /// The topic string pointers must remain valid for the lifetime of this object and will be
  /// read-only after construction; they are populated by Connectivity before first publish.
  /// @param publishFn Raw-publish callback (supplied by Connectivity); publishes under its mutex.
  /// @param publishCtx Opaque context passed back to `publishFn` (the Connectivity instance).
  /// @param clientName Pointer to the MQTT client name buffer.
  /// @param senderTopic Pointer to the MQTT sender topic buffer.
  /// @param receiverTopic Pointer to the MQTT receiver topic buffer.
  /// @param availabilityTopic Pointer to the MQTT availability topic buffer.
  HADiscovery(PublishFn publishFn, void* publishCtx,
              const char* clientName,
              const char* senderTopic,
              const char* receiverTopic,
              const char* availabilityTopic);
  HADiscovery(const HADiscovery&) = delete;
  HADiscovery& operator=(const HADiscovery&) = delete;

  /// @brief Builds the human-readable device name from the deviceId and MAC address.
  void buildDeviceName(const uint8_t mac[6], const char* deviceId);

  /// @brief Publishes the HA MQTT discovery config for any entity type.
  /// Assembles the full JSON payload from the typed config fields; only fields that are set
  /// appear in the payload. `json_attributes_topic` is added automatically for state-topic entities.
  /// @param subtopic Entity subtopic — used to build unique_id and complete the topic URL.
  /// @param config Typed entity discovery configuration.
  /// @return `true` if the discovery message was published successfully; otherwise, `false`.
  [[nodiscard]] bool publishEntity(const char* subtopic, const EntityConfig& config);

  /// @brief Publishes the HA MQTT discovery config for an entity of a sub-device.
  /// Like publishEntity() but uses dual availability (this device and the sub-device) and a
  /// via_device link, so Home Assistant shows the sub-device as its own, reached through this one.
  /// @param subtopic     Entity subtopic — used to build unique_id and complete the topic URL.
  /// @param config       Typed entity discovery configuration.
  /// @param subDevConfig Sub-device identification and availability data (RAM strings).
  /// @return `true` if the discovery message was published successfully; otherwise, `false`.
  [[nodiscard]] bool publishSubDeviceEntity(const char* subtopic,
                                            const EntityConfig& config,
                                            const SubDeviceConfig& subDevConfig);

  /// @brief Publishes the HA MQTT discovery config for the built-in connectivity binary sensor.
  [[nodiscard]] bool publishConnectivity();

  /// @brief Enables or disables discovery publishing.
  /// @details When disabled, the publish* methods send an empty retained payload to each entity's
  /// discovery topic instead of the config JSON, which retracts the entity from Home Assistant.
  /// The owner still calls the same publish* methods, so toggling this off retracts exactly the
  /// entities the device would otherwise create — no separate registry or clear path is needed.
  void setDiscoveryEnabled(bool enabled) { discoveryEnabled = enabled; }

private:
  static constexpr uint8_t discoveryTopicBufSize = 96U;     // "homeassistant/<type>/<uid>/config" topic buffer.
  static constexpr uint16_t discoveryPayloadBufSize = 656U; // HA MQTT discovery JSON payload buffer.
  static constexpr uint16_t subDeviceDiscoveryPayloadBufSize = 752U; // Sub-device entity payload: dual avail + via_device.
  static constexpr uint8_t swVersionBufSize = 24U;    // "65535 (ffffffff)" sw version string buffer.
  static constexpr uint8_t deviceNameBufSize = 32U;   // "CAN a1b2c3" device name buffer.
#ifdef ESP8266
  static constexpr const char PROGMEM hwVersionStr[] = "ESP8266";
#elif defined(ESP32)
  static constexpr const char PROGMEM hwVersionStr[] = "ESP32";
#else
  static constexpr const char PROGMEM hwVersionStr[] = "";
#endif

  // HA component type strings (PROGMEM).
  static constexpr const char PROGMEM typeStrSensor[] = "sensor";
  static constexpr const char PROGMEM typeStrBinarySensor[] = "binary_sensor";
  static constexpr const char PROGMEM typeStrButton[] = "button";
  // HA state_class strings (PROGMEM).
  static constexpr const char PROGMEM stateClassMeasurement[] = "measurement";
  static constexpr const char PROGMEM stateClassTotalIncr[] = "total_increasing";
  // HA device_class strings (PROGMEM).
  static constexpr const char PROGMEM deviceClassConn[] = "connectivity";
  static constexpr const char PROGMEM deviceClassRestart[] = "restart";
  static constexpr const char PROGMEM deviceClassTemperature[] = "temperature";
  static constexpr const char PROGMEM deviceClassHumidity[] = "humidity";
  static constexpr const char PROGMEM deviceClassIlluminance[] = "illuminance";
  // HA topic field name strings (PROGMEM).
  static constexpr const char PROGMEM topicFieldState[] = "state_topic";
  static constexpr const char PROGMEM topicFieldCmd[] = "command_topic";
  // HA discovery topic format string (PROGMEM).
  static constexpr const char PROGMEM mqttDiscoveryTopic[] = "homeassistant/%s/%s_%s/config";

  /// @brief Appends the fields every entity kind carries, in the order Home Assistant expects.
  /// @details Both publish paths build this same run of fields; keeping it in one place is what
  /// stops a newly supported field from reaching only one of them. Only the fields the config
  /// actually sets are emitted.
  /// @tparam Writer Payload writer. A template because the writer is an implementation detail
  ///         of haDiscovery.cpp, where this is defined and where both callers live.
  /// @param pw Writer receiving the fields.
  /// @param config Entity configuration.
  /// @param uniqueIdOwner What the entity's unique_id is built from: the MQTT client for a local
  ///        entity, the sub-device for one this device only speaks for.
  /// @param subtopic Entity subtopic, the second half of its unique_id.
  template<typename Writer>
  static void appendCommonFields(Writer& pw, const EntityConfig& config, const char* uniqueIdOwner, const char* subtopic);

  static constexpr const char* getTypeStr(EntityType t) {
    switch(t) {
      case EntityType::sensor: return typeStrSensor;
      case EntityType::binary_sensor: return typeStrBinarySensor;
      case EntityType::button: return typeStrButton;
      default: return nullptr;
    }
  }
  static constexpr const char* getStateClassStr(StateClass sc) {
    switch(sc) {
      case StateClass::measurement: return stateClassMeasurement;
      case StateClass::total_increasing: return stateClassTotalIncr;
      default: return nullptr;
    }
  }
  static constexpr const char* getDeviceClassStr(DeviceClass dc) {
    switch(dc) {
      case DeviceClass::connectivity: return deviceClassConn;
      case DeviceClass::restart: return deviceClassRestart;
      case DeviceClass::temperature: return deviceClassTemperature;
      case DeviceClass::humidity: return deviceClassHumidity;
      case DeviceClass::illuminance: return deviceClassIlluminance;
      default: return nullptr;
    }
  }

  /// @brief Formats the firmware version string used in HA `device.sw_version`.
  static void getSwVersionStr(char (&buf)[swVersionBufSize]);

  char deviceName[deviceNameBufSize]{};
  PublishFn publishFn;                                      // Owner-supplied raw-publish callback (publishes under Connectivity's mutex).
  void* publishCtx;                                         // Context for publishFn (the Connectivity instance).
  const char* clientName;
  const char* senderTopic;
  const char* receiverTopic;
  const char* availabilityTopic;
  bool discoveryEnabled = true;                             // false → publish* retracts entities (empty retained payload).
  // Sized for the larger of the two payload budgets and shared by both publish paths. A local
  // array would put some 750 bytes - a fifth of the ESP8266's 4 KB cont stack - in the deepest
  // frame the firmware has. Sharing it is what makes the owner's lock a requirement rather than
  // a detail: Connectivity holds it across the whole build and publish, so a second caller
  // cannot start building over a payload still in flight.
  char payloadBuffer[subDeviceDiscoveryPayloadBufSize] = { '\0' };
};
