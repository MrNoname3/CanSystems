#include "connectivity.hpp"
#include "resetHandler.hpp"                                         /// Handles MCU reset from the program.
#include "bootProgress.hpp"                                         /// Records how far startup got.
#include "rtcStore.hpp"                                             /// Storage that survives a reset.
#include <time.h>

#ifdef ESP32
#include <esp_sntp.h>
#endif

uint8_t MqttBase::unregisteredHandlers = 0U;

Connectivity::Connectivity(NetworkHandler& networkHandler, void (*debugLedFunc)(bool state), void (*armWdtFunc)(uint32_t timeMs)) :
  networkHandler(networkHandler),
  mqttClient(tcpClient),

  debugLed(debugLedFunc),
  armWdt(armWdtFunc),

  haDiscovery([](void* ctx, const char* topic, const char* payload, bool retained) -> bool {
    return static_cast<Connectivity*>(ctx)->publishRaw(topic, payload, retained);
  },
              this, mqttCredentials.clientName, mqttCredentials.senderTopic, mqttCredentials.receiverTopic, mqttCredentials.availabilityTopic) {
}

bool Connectivity::init() {
  const bool initialised = initOnce();
  // Every failure exit of initOnce() funnels through here: a failed start restarts the MCU, so the
  // rung must be stepped and stored before that, or the boot loop would retry at full speed. A
  // start that succeeded deliberately does not clear the ladder - run() does that once the link has
  // held - so a device that connects and dies again keeps climbing rather than dropping back to the
  // shortest wait on every boot.
  if(!initialised) { backoff.onFailure(); }
  RtcStore::write(RtcStore::Slot::BackoffStep, backoff.getStepIndex());
  // The link came up inside initOnce(), and run() sees no online transition to stamp because the
  // device starts out marked online, so everything measured from the link's start begins here; from
  // millis() zero the settle window and the first wait would be over almost at once.
  if(initialised) {
    const uint32_t nowMs = millis();
    onlineSinceTimer = nowMs;
    deviceResetTimer = nowMs;
    backoff.startWait(nowMs);
  }
  return initialised;
}

bool Connectivity::initOnce() {
  // cppcheck-suppress knownConditionTrueFalse ; only ESP32 has a semaphore that can fail to exist
  if(!mqttMutex.valid()) {
    Logger::get()->printf_P(PSTR("[MQTT] Mutex is not initialized properly!\r\n"));
    return false;
  }
  if(!initFileSystem()) { return false; }
  waitOutBackoff();
  if(!startNetworkAndClock()) { return false; }
  if(!loadCredentials()) { return false; }
  if(!buildMqttTopics()) { return false; }
  if(!loadServerCertificate()) { return false; }
  // cppcheck-suppress knownConditionTrueFalse ; only the ESP8266 list is copied, so only it can fail
  if(!restrictTlsOffer()) { return false; }
  setupMqttClient();
  applyHaDiscoveryToggle();
  if(!connectToMqttServer()) { return false; }
  if(!publishStartupInfo()) { return false; }
  return true;
}

bool Connectivity::initFileSystem() {
  BootProgress::set(BootStage::FileSystem);
  delay(10U);
  size_t totalBytes = 0U;
  size_t usedBytes = 0U;
  size_t freeBytes = 0U;
  const bool initFS = ConfigHandler::initialiseFileSystem(totalBytes, usedBytes, freeBytes);
  Logger::get()->printf_P(PSTR("[FS] File system initialisation: %s\r\n"), Str::getStateStr(initFS));
  if(!initFS) { return false; }
  Logger::get()->printf_P(PSTR("  Total bytes: %u\r\n  Used bytes: %u\r\n  Free bytes: %u\r\n"), totalBytes, usedBytes, freeBytes);
  return true;
}

void Connectivity::waitOutBackoff() {
  // Backoff: a restart must not turn into a reconnect storm. The rung is read back from RTC
  // memory, so a device that keeps failing keeps waiting longer; a power cycle starts over.
  // A watchdog reset is a failure in its own right, so it costs a rung before the wait is measured.
  BootProgress::set(BootStage::BackoffWait);
  uint8_t storedStep = 0U;
  const bool hadRecord = RtcStore::read(RtcStore::Slot::BackoffStep, storedStep);
  if(hadRecord) { backoff.restore(storedStep); }
  if(ResetHandler::isWdtReset()) { backoff.onFailure(); }
  // Stored before the attempt rather than after it: a connect that hangs takes the watchdog with
  // it, so nothing below this line is guaranteed to run. Recording the rung first is what keeps
  // a device that dies mid-attempt from starting over at the shortest wait on every boot.
  RtcStore::write(RtcStore::Slot::BackoffStep, backoff.getStepIndex());
  if(hadRecord) {
    Logger::get()->printf_P(PSTR("[MQTT] Restarted while offline — waiting %" PRIu32 "s before reconnect\r\n"), backoff.getDelayMs() / 1000U);
    const uint32_t startMs = millis();
    while(!Time::hasElapsed(millis(), startMs, backoff.getDelayMs())) {
      delay(1000U);
      armWatchdog(ConnectionLimits::runWatchdogMs);                 // The longest wait is minutes long.
      Logger::get()->printf_P(PSTR("."));
    }
    Logger::get()->printf_P(PSTR("\r\n[MQTT] Backoff elapsed, reconnecting\r\n"));
  }
}

bool Connectivity::startNetworkAndClock() {
  const ConnectWatchdog longer(*this);
  return startNetwork() && syncClock();
}

bool Connectivity::startNetwork() {
  const uint16_t connResult = networkHandler.connect();
  const bool connResultOk = (connResult == 0U);
  Logger::get()->printf_P(PSTR("[NETWORK] Connection: %s\r\n"), Str::getStateStr(connResultOk));
  if(!connResultOk) { Logger::get()->printf_P(Str::getErrCodeFmt(), connResult); }
  return connResultOk;
}

bool Connectivity::syncClock() {
  // Set time via NTP, as required for x.509 validation.
  BootProgress::set(BootStage::ClockSync);
  const bool ntpSynced = syncNtpTime();
  Logger::get()->printf_P(PSTR("[NTP] Synchronisation: %s\r\n"), Str::getStateStr(ntpSynced));
  if(!ntpSynced) { return false; }
  char dateTimeStr[dateTimeStrBufSize] = { '\0' };
  const bool dateTimeValid = Time::getIsoUtcString(dateTimeStr, sizeof(dateTimeStr));
  if(dateTimeValid) {
    Logger::get()->printf_P(PSTR("[NTP] UTC ISO time: %s\r\n"), dateTimeStr);
  } else {
    Logger::get()->printf_P(PSTR("[NTP] Retrieving local time failed!\r\n"));
    return false;
  }
  return true;
}

bool Connectivity::loadCredentials() {
  BootProgress::set(BootStage::Credentials);
  const uint16_t credResult = ConfigHandler::getServerCredentials(mqttCredentials.userName, mqttCredentials.password, mqttCredentials.serverName, mqttCredentials.serverPort);
  const bool credResultOk = (credResult == 0U);
  Logger::get()->printf_P(PSTR("[MQTT] Server credentials: %s\r\n"), Str::getStateStr(credResultOk));
  if(!credResultOk) { Logger::get()->printf_P(Str::getErrCodeFmt(), credResult); }
  return credResultOk;
}

bool Connectivity::buildMqttTopics() {
  uint8_t mac[6] = { 0U };
  if(!networkHandler.getMacAddress(mac)) { return false; }
  const char* pioEnv = Build::getPioEnv();
  const char* underscore = strchr(pioEnv, '_');
  if(underscore == nullptr || *(underscore + 1) == '\0') {
    Logger::get()->printf_P(PSTR("[MQTT] Device ID is invalid!\r\n"));
    return false;
  }
  const char* deviceId = underscore + 1;
  char macHex[MqttTopics::getMacHexLen() + 1U] = { '\0' };
  const int32_t macHexSize = snprintf_P(macHex, sizeof(macHex), PSTR("%02x%02x%02x%02x%02x%02x"), mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  const bool macHexValid = (macHexSize == static_cast<int32_t>(MqttTopics::getMacHexLen()));
  Logger::get()->printf_P(PSTR("[MQTT] MAC hex: %s\r\n"), Str::getStateStr(macHexValid));
  if(!macHexValid) { return false; }
  haDiscovery.buildDeviceName(mac, deviceId);
  const int32_t clientNameSize = snprintf_P(mqttCredentials.clientName, sizeof(mqttCredentials.clientName), MqttTopics::getMqttClientName(), deviceId, macHex);
  const int32_t senderTopicSize = snprintf_P(mqttCredentials.senderTopic, sizeof(mqttCredentials.senderTopic), MqttTopics::getMqttOutTopic(), macHex);
  const int32_t receiverTopicSize = snprintf_P(mqttCredentials.receiverTopic, sizeof(mqttCredentials.receiverTopic), MqttTopics::getMqttInTopic(), macHex);
  const bool clientNameValid = (clientNameSize >= 0 && clientNameSize < static_cast<int32_t>(sizeof(mqttCredentials.clientName)));
  const bool senderTopicValid = (senderTopicSize >= 0 && senderTopicSize < static_cast<int32_t>(sizeof(mqttCredentials.senderTopic)));
  const bool receiverTopicValid = (receiverTopicSize >= 0 && receiverTopicSize < static_cast<int32_t>(sizeof(mqttCredentials.receiverTopic)));
  const int32_t availTopicSize = snprintf_P(mqttCredentials.availabilityTopic, sizeof(mqttCredentials.availabilityTopic), MqttTopics::getMqttAvailTopic(), mqttCredentials.senderTopic);
  const bool availTopicValid = (availTopicSize >= 0 && availTopicSize < static_cast<int32_t>(sizeof(mqttCredentials.availabilityTopic)));
  Logger::get()->printf_P(PSTR("[MQTT] Client name: %s\r\n"), clientNameValid ? mqttCredentials.clientName : Str::getErrStr());
  Logger::get()->printf_P(PSTR("[MQTT] Sender topic: %s\r\n"), senderTopicValid ? mqttCredentials.senderTopic : Str::getErrStr());
  Logger::get()->printf_P(PSTR("[MQTT] Receiver topic: %s\r\n"), receiverTopicValid ? mqttCredentials.receiverTopic : Str::getErrStr());
  Logger::get()->printf_P(PSTR("[MQTT] Availability topic: %s\r\n"), availTopicValid ? mqttCredentials.availabilityTopic : Str::getErrStr());
  return clientNameValid && senderTopicValid && receiverTopicValid && availTopicValid;
}

bool Connectivity::loadServerCertificate() {
  BootProgress::set(BootStage::Certificate);
  tcpClient.setHandshakeTimeout(ConnectionLimits::tlsHandshakeMs / 1000U);
  const uint8_t certResult = ConfigHandler::getServerCert([this](File& certFile, size_t certFileSize) -> bool {
#ifdef ESP8266
    serverCert.emplace(certFile, certFileSize);
    if(serverCert.has_value()) {
      tcpClient.setTrustAnchors(&serverCert.value());
      Logger::get()->printf_P(PSTR("[TCP] Trust anchor count: %u\r\n"), serverCert.value().getCount());
    }
    return serverCert.has_value();
#elif defined ESP32
    tcpClient.setConnectionTimeout(ConnectionLimits::tcpConnectMs);  // setTimeout() would set only what Stream's readers wait.
    const bool loaded = tcpClient.loadCACert(certFile, certFileSize);
    if(loaded) {
      Logger::get()->printf_P(PSTR("[TCP] CA cert loaded: %u bytes\r\n"), certFileSize);
    }
    return loaded;
#endif
  });
  const bool certResultOk = (certResult == 0U);
  Logger::get()->printf_P(PSTR("[TCP] Server certificate setup: %s\r\n"), Str::getStateStr(certResultOk));
  if(!certResultOk) { Logger::get()->printf_P(Str::getErrCodeFmt(), certResult); }
  return certResultOk;
}

bool Connectivity::restrictTlsOffer() {
  // Forward-secret AEAD suites over TLS 1.2 or newer, so no server can settle on a weaker default of
  // the stack. ECDSA only in TLS 1.2: the broker's certificate carries an ECDSA key.
#ifdef ESP8266
  // ChaCha20 leads each version: on a core with no AES instructions it is the cheapest of the three.
  static const uint16_t suites[] PROGMEM = {
    BR_TLS13_CHACHA20_POLY1305_SHA256,
    BR_TLS13_AES_128_GCM_SHA256,
    BR_TLS13_AES_256_GCM_SHA384,
    BR_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256,
    BR_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
    BR_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384,
  };
  // setCiphers() copies the list to the heap, which is the one way it can fail.
  const bool restricted = tcpClient.setCiphers(suites, static_cast<int32_t>(sizeof(suites) / sizeof(suites[0]))) &&
                          tcpClient.setSSLVersion(BR_TLS12, BR_TLS12);
  // The range above is what an older server gets; one that speaks TLS 1.3 gets that.
  tcpClient.setTLS13OrOlder();
#elif defined ESP32
  // Kept, not copied, by the client, hence static. The prebuilt mbedTLS has no ChaCha20 and no
  // TLS 1.3, so AES-GCM is all there is to pick and the version needs no limit.
  static const int suites[] = {
    MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
    MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384,
    0,
  };
  tcpClient.setCiphers(suites);
  const bool restricted = true;
#endif
  Logger::get()->printf_P(PSTR("[TCP] TLS AEAD-only offer: %s\r\n"), Str::getStateStr(restricted));
  return restricted;
}

void Connectivity::setupMqttClient() {
  mqttClient.setServer(mqttCredentials.serverName, mqttCredentials.serverPort);
  mqttClient.setPingInterval(mqttPingInterval);
  // What arrives here is a command. A retained one would be carried out again on every reconnect:
  // a retained reboot would never let the device go.
  mqttClient.setDeliverRetained(false);
  mqttClient.setCallback([this](const char* topic, const uint8_t* payload, uint32_t length) -> void {
    if((topic == nullptr) || (payload == nullptr) || (length == 0U)) { return; }
    const char* subtopic = MqttTopics::getSubtopicOf(topic);
    if(!MqttBase::isSubtopicValid(subtopic)) { return; }
    JsonDocument payloadJson;
    DeserializationError parsingError = deserializeJson(payloadJson, payload, length);
    if(parsingError != DeserializationError::Code::Ok) {
      Logger::get()->printf_P(PSTR("[MQTT] Parsing failed for: \"%s\" -> %s\r\n"), subtopic, reinterpret_cast<const char*>(parsingError.f_str()));
      return;
    }
    deliverMessage(subtopic, payloadJson);
  });
  // List message handlers.
  Logger::get()->printf_P(PSTR("[MQTT] Message handlers:\r\n"));
  uint8_t handlerIndex = 0U;
  for(const MqttBase* h = handlerList.first(); h != nullptr; h = h->getNext()) {
    Logger::get()->printf_P(PSTR("  %hhu. %s\r\n"), handlerIndex++, h->getSubtopic());
  }
  const uint8_t unregistered = MqttBase::getUnregisteredCount();
  if(unregistered > 0U) {
    Logger::get()->printf_P(PSTR("  %hhu handler(s) never registered; nothing is routed to them!\r\n"), unregistered);
  }
}

void Connectivity::applyHaDiscoveryToggle() {
  // HA discovery toggle (server.json "haDiscovery"). Default false: when the key is absent the
  // publish* calls retract any previously-created entities (empty retained payload) instead of
  // creating them. Set "haDiscovery": true to publish the discovery config.
  bool haEnabled = false;
  (void)ConfigHandler::getJsonValue<bool>(FileName::getMqttServerCredentialsLocation(), PSTR("haDiscovery"), haEnabled);
  haDiscovery.setDiscoveryEnabled(haEnabled);
  // State, not a result: print enabled/disabled rather than [OK]/[ERR] (disabled is not an error).
  Logger::get()->printf_P(PSTR("[HA] Discovery: %s\r\n"), haEnabled ? PSTR("enabled") : PSTR("disabled"));
}

bool Connectivity::publishStartupInfo() {
  LockGuard guard(mqttMutex);                                     // Exclusive PubSubClient access.
  char infoTopic[MqttTopics::getInfoTopicBufSize()] = { '\0' };
  const int32_t infoTopicSize = snprintf_P(infoTopic, sizeof(infoTopic), MqttTopics::getMqttInfoTopic(), mqttCredentials.senderTopic);
  char infoPayload[MqttTopics::getInfoPayloadBufSize()] = { '\0' };
  const int32_t infoPayloadSize = snprintf_P(infoPayload, sizeof(infoPayload), MqttTopics::getMqttInfoPayload(), Build::getFwVersion(), Build::getGitHash(), Build::getGitDirty(), ResetHandler::getResetReason(),
                                             static_cast<uint8_t>(BootProgress::getPrevious()));
  const bool infoTopicValid = (infoTopicSize >= 0 && infoTopicSize < static_cast<int32_t>(sizeof(infoTopic)));
  const bool infoPayloadValid = (infoPayloadSize >= 0 && infoPayloadSize < static_cast<int32_t>(sizeof(infoPayload)));
  if(!infoTopicValid || !infoPayloadValid) { return false; }
  const bool infoResult = mqttClient.publish(infoTopic, infoPayload, true);
  Logger::get()->printf_P(PSTR("[MQTT] Device info: %s\r\n"), Str::getStateStr(infoResult));
  return true;
}

bool Connectivity::connectToMqttServer() {
  const ConnectWatchdog longer(*this);
  return openMqttSession();
}

bool Connectivity::openMqttSession() {
  LockGuard guard(mqttMutex);                                       // Exclusive PubSubClient access.
  BootProgress::set(BootStage::BrokerConnect);
  // NTP is not authenticated and goes on setting the clock after startup, while the certificate's
  // validity is judged by that clock.
  if(!isClockPlausible()) {
    Logger::get()->printf_P(PSTR("[NTP] The clock is earlier than the firmware, not connecting\r\n"));
    return false;
  }
  // Printed before connect(), which can take over a minute with a broker that does not answer.
  Logger::get()->printf_P(PSTR("[MQTT] Connecting to: %s:%hu\r\n"), mqttCredentials.serverName, mqttCredentials.serverPort);
  const bool mqttConResult = mqttClient.connect(
      mqttCredentials.clientName, mqttCredentials.userName, mqttCredentials.password,
      mqttCredentials.availabilityTopic, 1U, true, MqttTopics::getAvailOfflinePayload());
  Logger::get()->printf_P(PSTR("  Connection: %s\r\n  State: %s\r\n"), Str::getStateStr(mqttConResult), getMqttStatusStr(mqttClient.state()));
  if(!mqttConResult) {
#ifdef ESP8266
    Logger::get()->printf_P(PSTR("  SSL error: %s (code: %" PRId32 ")\r\n"), tcpClient.getConnectErrorText(), tcpClient.getConnectError());
#elif defined ESP32
    char sslErr[64] = { '\0' };
    tcpClient.lastError(sslErr, sizeof(sslErr));
    Logger::get()->printf_P(PSTR("  SSL error: %s\r\n"), sslErr);
#endif
    return false;
  }
#ifdef ESP8266
  // 0x0301 + x for TLS 1.x, 0 when the link has already dropped.
  const uint16_t tlsVersion = static_cast<uint16_t>(tcpClient.getTLSVersion());
  if(tlsVersion != 0U) {
    Logger::get()->printf_P(PSTR("  TLS: 1.%hu, suite: 0x%04hx, receive buffer: %s\r\n"), static_cast<uint16_t>(tlsVersion - BR_TLS10),
                            tcpClient.getCipherSuite(), tcpClient.usesFullBuffer() ? PSTR("full") : PSTR("small"));
  }
#endif
  BootProgress::set(BootStage::Subscribe);
  const bool subResult = mqttClient.subscribe(mqttCredentials.receiverTopic, 1U);
  Logger::get()->printf_P(PSTR("[MQTT] Subscription: %s\r\n"), Str::getStateStr(subResult));
  if(!subResult) {
    mqttClient.disconnect();
    return false;
  }
  BootProgress::set(BootStage::Announce);
  const bool availResult = mqttClient.publish(mqttCredentials.availabilityTopic, MqttTopics::getAvailOnlinePayload(), true);
  Logger::get()->printf_P(PSTR("[MQTT] Availability: %s\r\n"), Str::getStateStr(availResult));
  if(!availResult) {
    mqttClient.disconnect();
    return false;
  }
  announcement = Announcement::Running;
  (void)haDiscovery.publishConnectivity();
  for(MqttBase* h = handlerList.first(); h != nullptr; h = h->getNext()) {
    if(!h->publishDiscovery()) {
      Logger::get()->printf_P(PSTR("[MQTT] Discovery failed: %s\r\n"), h->getSubtopic());
    }
  }
  announcement = Announcement::None;
  return true;
}

bool Connectivity::run() {
  LockGuard guard(mqttMutex);                                       // Serializes loop()/reconnect against publishes from other tasks.
  const uint32_t actualTime = millis();
  const bool actualNetworkState = networkHandler.isNetworkAvailable();
  if(actualNetworkState != networkState) {
    networkState = actualNetworkState;
    // A network that came back is connected over below, so that it owes the same wait as any attempt.
    if(!networkState) { shutdownMqtt(); }
  }
  const PubSubClient::State actualMqttState = mqttClient.state();
  if(mqttState != actualMqttState) {
    Logger::get()->printf_P(PSTR("[MQTT] Status changed: %s -> %s\r\n"), getMqttStatusStr(mqttState), getMqttStatusStr(actualMqttState));
    mqttState = actualMqttState;
  }

  if(mqttClient.loop()) {
    backoff.startWait(actualTime);
  } else {
    updateOnlineState(false);                                       // Before the attempt, which may bring the link back in this same pass.
    if(networkState && backoff.isDue(actualTime)) {
      if(!connectToMqttServer()) {
        backoff.onFailure();
        RtcStore::write(RtcStore::Slot::BackoffStep, backoff.getStepIndex());
      }
      // Read again: a handshake the server lets hang lasts longer than the lower rungs.
      backoff.startWait(millis());
    }
  }

  updateOnlineState(networkState && mqttClient.connected());
  if(onlineState) {
    deviceResetTimer = actualTime;
    // The ladder only resets once the link has proven itself: a connection that comes up and dies
    // again keeps climbing instead of dropping back to the shortest wait every time.
    if((backoff.getStepIndex() != 0U) && Time::hasElapsed(millis(), onlineSinceTimer, onlineSettleTime)) {
      backoff.onSuccess();
      RtcStore::write(RtcStore::Slot::BackoffStep, backoff.getStepIndex());
    }
  }

  if(Time::hasElapsed(actualTime, deviceResetTimer, deviceResetTime)) {
    Logger::get()->printf_P(PSTR("[RUN] Device is offline since: %" PRIu32 "ms\r\n"), (actualTime - deviceResetTimer));
    ResetHandler::restartMCU();
  }
  return true;
}

void Connectivity::updateOnlineState(bool actualOnlineState) {
  if(actualOnlineState == onlineState) { return; }
  onlineState = actualOnlineState;
  if(debugLed != nullptr) { debugLed(onlineState); }
  Logger::get()->printf_P(PSTR("[RUN] Device is: %s\r\n"), Str::getOnlineStateStr(onlineState));
  const uint32_t nowMs = millis();                                  // The attempt is no part of the time the link has held.
  if(onlineState) {
    onlineSinceTimer = nowMs;
    publishDisconnectDiag();
  } else {
    recordDisconnect(nowMs);
  }
}

void Connectivity::recordDisconnect(uint32_t actualTime) {
  char dropTimeStr[dateTimeStrBufSize] = { '\0' };
  if(!Time::getIsoUtcString(dropTimeStr, sizeof(dropTimeStr))) {
    dropTimeStr[0] = '\0';
  }
  disconnectDiag.recordDisconnect(networkState, getMqttStatusStr(mqttClient.state()), dropTimeStr, actualTime);
  Logger::get()->printf_P(PSTR("[DIAG] Disconnect recorded at %s\r\n"), dropTimeStr);
}

void Connectivity::publishDisconnectDiag() {
  const uint32_t nowMs = millis();
  DisconnectDiag::Report report;
  if(!disconnectDiag.takeReport(nowMs, report)) { return; }         // Nothing recorded (first connect after boot).
  char diagPayload[MqttTopics::getDiagPayloadBufSize()] = { '\0' };
  // The counters beside it are all "since boot", and only the uptime says how much time that is.
  // It follows millis(), so it wraps with it, after 49.7 days.
  const int32_t diagPayloadSize = snprintf_P(diagPayload, sizeof(diagPayload), MqttTopics::getMqttDiagPayload(),
                                             report.cause, report.dropTime, report.offlineSeconds, nowMs / 1000U,
                                             report.reconnectCount,
                                             mqttClient.getRefusedPingCount(), mqttClient.getLatePingCount(),
                                             mqttClient.getMaxPingRoundTripMs());
  const bool diagPayloadValid = (diagPayloadSize >= 0 && diagPayloadSize < static_cast<int32_t>(sizeof(diagPayload)));
  if(diagPayloadValid) {
    const bool diagResult = publishRetained(MqttTopics::getDiagSubtopic(), diagPayload);
    Logger::get()->printf_P(PSTR("[DIAG] Disconnect diagnostics: %s\r\n"), Str::getStateStr(diagResult));
  }
}

void Connectivity::shutdownMqtt() {
  LockGuard guard(mqttMutex);                                       // Exclusive PubSubClient access.
  (void)mqttClient.publish(mqttCredentials.availabilityTopic, MqttTopics::getAvailOfflinePayload(), true);
  mqttClient.disconnect();
}

bool Connectivity::sendMqttMessage(const char* subTopic, const char* payload) {
  if(subTopic == nullptr || payload == nullptr) { return false; }
  LockGuard guard(mqttMutex);                                       // Exclusive PubSubClient access (callable from any task).
  char actualTopic[MqttTopics::getPublishTopicBufSize()] = { '\0' };
  strlcpy(actualTopic, mqttCredentials.senderTopic, sizeof(actualTopic));
  const size_t actualTopicLen = strlcat(actualTopic, subTopic, sizeof(actualTopic));
  if(actualTopicLen >= sizeof(actualTopic)) { return false; }
  return mqttClient.publish(actualTopic, payload);
}

bool Connectivity::isClockPlausible() {
  return time(nullptr) >= static_cast<time_t>(Build::getEarliestTime());
}

bool Connectivity::syncNtpTime() {
  Logger::get()->printf_P(PSTR("[NTP] Synchronising...\r\n"));
  // System time tracks UTC; the TZ rule only feeds localtime() (Time::getLocalTm/getLocalString). DST is automatic.
  configTzTime(tzEuropeBudapest, ntpServers[0], ntpServers[1], ntpServers[2]);

  const uint32_t startMs = millis();
#ifdef ESP32
  while((sntp_get_sync_status() == SNTP_SYNC_STATUS_RESET) || !isClockPlausible()) {
#else
  while(!isClockPlausible()) {
#endif
    if(Time::hasElapsed(millis(), startMs, ConnectionLimits::clockSyncMs)) { return false; }
    delay(10U);
  }
  return true;
}

bool Connectivity::publishEntityDiscovery(const char* subtopic, const HADiscovery::EntityConfig& config) {
  LockGuard guard(mqttMutex);                                       // HADiscovery builds into one shared buffer.
  return haDiscovery.publishEntity(subtopic, config);
}

bool Connectivity::publishRaw(const char* topic, const char* payload, bool retained) {
  if(topic == nullptr || payload == nullptr) { return false; }
  LockGuard guard(mqttMutex);                                       // Sole PubSubClient owner serializes every publish.
  if(announcement == Announcement::Stalled) { return false; }
  const uint32_t startMs = millis();
  const bool published = mqttClient.publish(topic, payload, retained);
  // A send that waited for a link that takes nothing: each of the entities left would wait as long.
  // The session stays, for the keep-alive to judge.
  if(!published && (announcement == Announcement::Running) && ((millis() - startMs) >= (ConnectionLimits::sendMs / 2U))) {
    announcement = Announcement::Stalled;
  }
  return published;
}

bool Connectivity::publishRetained(const char* subSubTopic, const char* payload) {
  if(subSubTopic == nullptr || payload == nullptr) { return false; }
  LockGuard guard(mqttMutex);                                       // Exclusive PubSubClient access (callable from any task).
  char actualTopic[MqttTopics::getPublishTopicBufSize()] = { '\0' };
  strlcpy(actualTopic, mqttCredentials.senderTopic, sizeof(actualTopic));
  const size_t len = strlcat(actualTopic, subSubTopic, sizeof(actualTopic));
  if(len >= sizeof(actualTopic)) { return false; }
  return mqttClient.publish(actualTopic, payload, true);
}

bool Connectivity::publishSubDeviceEntityDiscovery(const char* subtopic, const HADiscovery::EntityConfig& config, const HADiscovery::SubDeviceConfig& subDevConfig) {
  LockGuard guard(mqttMutex);                                       // HADiscovery builds into one shared buffer.
  return haDiscovery.publishSubDeviceEntity(subtopic, config, subDevConfig);
}

void Connectivity::deliverMessage(const char* arrivedOn, JsonVariant message) {
  const MessageRoute::Route route = MessageRoute::resolve(arrivedOn, message);
  if(route.target == nullptr) {
    Logger::get()->printf_P(PSTR("[MQTT] Bad envelope on \"%s\"\r\n"), arrivedOn);
    sendRoutingNack(arrivedOn);
    return;
  }

  MqttBase* messageHandler = handlerList.findIf(
      [&route](const MqttBase* h) -> bool { return strcmp(h->getSubtopic(), route.target) == 0; });
  if(messageHandler == nullptr) {
    Logger::get()->printf_P(PSTR("[MQTT] No handler -> \"%s\"\r\n"), route.target);
    // Only an envelope has a sender waiting: nobody asked for an answer on a subtopic that was
    // merely published to.
    if(route.rerouted) { sendRoutingNack(arrivedOn); }
    return;
  }

  // A plain member is enough: deliveries all come out of mqttClient.loop(), under the same lock
  // as every publish, so they never overlap.
  replySubtopic = arrivedOn;
  messageHandler->messageArrivedCallback(route.body);
  replySubtopic = nullptr;
}

void Connectivity::sendRoutingNack(const char* subTopic) {
  char responseBuffer[MqttBase::getResponseBufferSize()] = { '\0' };
  if(!MqttBase::formatResponse(responseBuffer, MqttBase::Response::NACK, 0U, 0U)) { return; }
  (void)sendMqttMessage(subTopic, responseBuffer);
}

bool Connectivity::registerCallback(MqttBase* mqttBasePtr) {
  return handlerList.append(mqttBasePtr);
}

const char* Connectivity::getMqttStatusStr(PubSubClient::State status) {
  switch(status) {
    case PubSubClient::State::PROTOCOL_ERROR: {
      return mqttProtocolErrorStr;
    }
    case PubSubClient::State::PACKET_TOO_LARGE: {
      return mqttPacketTooLargeStr;
    }
    case PubSubClient::State::CONNECTION_TIMEOUT: {
      return mqttConnectionTimeoutStr;
    }
    case PubSubClient::State::CONNECTION_LOST: {
      return mqttConnectionLostStr;
    }
    case PubSubClient::State::CONNECT_FAILED: {
      return mqttConnectFailedStr;
    }
    case PubSubClient::State::DISCONNECTED: {
      return mqttDisconnectedStr;
    }
    case PubSubClient::State::CONNECTED: {
      return mqttConnectedStr;
    }
    case PubSubClient::State::CONNECT_BAD_PROTOCOL: {
      return mqttConnectBadProtocolStr;
    }
    case PubSubClient::State::CONNECT_BAD_CLIENT_ID: {
      return mqttConnectBadClientIdStr;
    }
    case PubSubClient::State::CONNECT_UNAVAILABLE: {
      return mqttConnectUnavailableStr;
    }
    case PubSubClient::State::CONNECT_BAD_CREDENTIALS: {
      return mqttConnectBadCredentialsStr;
    }
    case PubSubClient::State::CONNECT_UNAUTHORIZED: {
      return mqttConnectUnauthorizedStr;
    }
    case PubSubClient::State::CONNECT_REFUSED: {
      return mqttConnectRefusedStr;
    }
    default: {
      return mqttUnknownStatusStr;
    }
  }
}
