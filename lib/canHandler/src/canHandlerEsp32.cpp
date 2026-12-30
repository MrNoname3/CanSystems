#if defined(ESP32) || defined(NATIVE_TEST)
#include "canHandlerEsp32.hpp"
#include "common.hpp"                                               /// Common definitions and functions.
#include <inttypes.h>                                               /// PRIu32: uint32_t is not unsigned int on every core.

QueueHandle_t CanHandlerEsp32::canRxQueue = xQueueCreate(canRxQueueSize, sizeof(CanFrame));
volatile uint32_t CanHandlerEsp32::rxQueueFullFrames = 0U;

ESP32SJA1000* CanHandlerEsp32::isrController = nullptr;

uint8_t CanBase::unregisteredDevices = 0U;

CanHandlerEsp32::CanHandlerEsp32(ESP32SJA1000& controller) :
  controller(controller),
  canTxQueue(xQueueCreate(canTxQueueSize, sizeof(CanFrame))),
  canDevicesListMutex(xSemaphoreCreateRecursiveMutex()) {
  isrController = &controller;
}

bool CanHandlerEsp32::init(uint32_t canBaud) {
  { // Setup mutex and message queues.
    if(canDevicesListMutex == nullptr) {
      Logger::get()->printf_P(PSTR("[CAN] Mutex is not initialized properly!\r\n"));
      return false;
    }
    // configASSERT(canRxQueue != nullptr);                          // Assert if the queue creation fails.
    // configASSERT(canTxQueue != nullptr);
    const bool rxQueueResult = (canRxQueue != nullptr);           // Check queue creation.
    const bool txQueueResult = (canTxQueue != nullptr);
    Logger::get()->printf_P(PSTR("[CAN] Creating queues:\r\n  RX -> %s\r\n  TX -> %s\r\n"),
                            Str::getStateStr(rxQueueResult), Str::getStateStr(txQueueResult));
    if(!rxQueueResult || !txQueueResult) { return false; }
  }
#if defined(NEW_CAN_ADDRESS) && defined(MASTER_CAN_ADDRESS)
  // Save new CAN IDs.
  static constexpr uint16_t newMasterCanId = static_cast<uint16_t>(MASTER_CAN_ADDRESS);
  static constexpr uint16_t newLocalCanId = static_cast<uint16_t>(NEW_CAN_ADDRESS);
  const bool canIdsSavingResult = saveCanIds(newMasterCanId, newLocalCanId);
  Logger::get()->printf_P(PSTR("[CAN] Saving new IDs: %s\r\n  Master: %hu\r\n  Local: %hu\r\n"),
                          Str::getStateStr(canIdsSavingResult), newMasterCanId, newLocalCanId);
  if(!canIdsSavingResult) { return false; }
#endif
  { // Load CAN ID's.
    const bool canIdLoadingResult = loadCanIds();
    Logger::get()->printf_P(PSTR("[CAN] Loading IDs: %s\r\n  Master: %hu\r\n  Local: %hu\r\n"),
                            Str::getStateStr(canIdLoadingResult), getMasterCanId(), getLocalCanId());
    if(!canIdLoadingResult) { return false; }
  }
  { // Initialise CAN peripheral.
    const bool canBeginResult = controller.begin(canBaud) == 1U;
    Logger::get()->printf_P(PSTR("[CAN] Init:%s\r\n"), Str::getStateStr(canBeginResult));
    controller.onReceive(rxInterrupt);
    if(!canBeginResult) { return false; }
  }
  { // Set up the CAN filtering.
    const bool setFilterResult = controller.filterExtended(CanHandlerBase::getCanFilteredId(), CanHandlerBase::getCanIdFilterMask()) == 1U;
    Logger::get()->printf_P(PSTR("[CAN] Set up filter:%s\r\n"), Str::getStateStr(setFilterResult));
    if(!setFilterResult) { return false; }
  }
  // List CAN devices, and check the ids they claim. This is the first moment that can be done:
  // a device registers from its own constructor, which runs before anything has been read out of
  // the EEPROM, so the check it makes there has nothing to compare against yet.
  Logger::get()->printf_P(PSTR("[CAN] Drivers for devices:\r\n"));
  // A list that cannot be read is a check that did not happen, and this one decides whether the
  // node comes up at all. Reported as a failed start rather than a clean one, the way
  // isClientIdRegistered() answers "taken" when it cannot look.
  if(xSemaphoreTakeRecursive(canDevicesListMutex, semaphoreTimeout) != pdTRUE) {
    Logger::get()->printf_P(PSTR("  device list unreadable; ids not checked\r\n"));
    return false;
  }
  bool deviceIdsFree = true;
  uint8_t deviceIndex = 0U;
  for(const CanBase* d = deviceList.first(); d != nullptr; d = d->getNext()) {
    const uint16_t clientCanId = d->getClientCanId();
    const bool reserved = (clientCanId == getLocalCanId()) || (clientCanId == getMasterCanId());
    Logger::get()->printf_P(PSTR("  %hhu. %hu%s\r\n"), deviceIndex++, clientCanId,
                            reserved ? PSTR(" <- reserved id!") : PSTR(""));
    if(reserved) { deviceIdsFree = false; }
  }
  const uint8_t unregistered = CanBase::getUnregisteredCount();
  if(unregistered > 0U) {
    Logger::get()->printf_P(PSTR("  %hhu device(s) never registered; nothing is dispatched to them!\r\n"), unregistered);
  }
  xSemaphoreGiveRecursive(canDevicesListMutex);
  return deviceIdsFree;
}

bool CanHandlerEsp32::send(uint16_t command, const uint8_t (&data)[8]) const {
  if(isDeviceMaster()) { return false; }
  return send(CanFrame{ getMasterCanId(), command, getLocalCanId(), data });
}

bool CanHandlerEsp32::send(const CanFrame& frameOut) const {
  return (xQueueSend(canTxQueue, &frameOut, canTxQueueTimeout) == pdTRUE);
}

void CanHandlerEsp32::rxInterrupt(uint8_t payloadBytes) {
  // Every frame this protocol puts on the bus carries all eight data bytes (transmitFrame()
  // sends sizeof(CanFrame::data)), so one with an empty payload - a remote-transmission request,
  // or a zero-length data frame - came from something else on the bus. Dropped rather than
  // queued, because a device callback reads its meaning out of data[] and would be handed the
  // frame's absent payload as zeros.
  if((payloadBytes == 0U) || (isrController == nullptr)) { return; }
  CanFrame rxCanData;
  rxCanData.extId = isrController->packetId();
  if(!isrController->packetRtr()) {
    const uint8_t canDataDlc = isrController->packetDlc();
    // parsePacket() leaves the whole payload unread, so readBytes() answers with the full DLC
    // and this cannot come up short. Kept as a bound on what reached rxCanData.data: a driver
    // that ever did return less would otherwise hand the device the missing bytes as zeros.
    const uint8_t bytesReaded = static_cast<uint8_t>(isrController->readBytes(rxCanData.data, canDataDlc));
    if(canDataDlc != bytesReaded) { return; }
  }
  BaseType_t xHigherPriorityTaskWoken = pdFALSE;
  if(xQueueSendFromISR(canRxQueue, &rxCanData, &xHigherPriorityTaskWoken) != pdTRUE) {
    ++rxQueueFullFrames;
    return;                                                         // No yield: nothing was queued, so no task became ready.
  }
  portYIELD_FROM_ISR(xHigherPriorityTaskWoken);
}

bool CanHandlerEsp32::run() {
  if(controller.isBusOff()) {
    Logger::get()->printf_P(PSTR("[CAN] Bus-off detected, recovering\r\n"));
    controller.recoverFromBusOff();
  }
  if(controller.isOverrun()) { controller.recoverFromOverrun(); }
  reportDroppedFrames();
  { // Handle received CAN frames.
    // The mutex is taken around the whole pass rather than per frame: it guards the device list,
    // which only changes at registration time. Taking it first also means a timeout leaves the
    // frames queued instead of dequeueing one and dropping it.
    if(xSemaphoreTakeRecursive(canDevicesListMutex, semaphoreTimeout) == pdTRUE) {
      CanFrame frameIn;
      (void)CanFramePump::drain(
          [&frameIn]() -> bool { return xQueueReceive(canRxQueue, &frameIn, static_cast<TickType_t>(0U)) == pdTRUE; },
          [this, &frameIn]() -> bool { dispatchRxFrame(frameIn); return true; },
          maxFramesPerRun);
      xSemaphoreGiveRecursive(canDevicesListMutex);
    }
  }
  { // Handle CAN frame sending.
    CanFrame frameOut;
    // The controller holds one frame at a time, so a busy transmit buffer ends the pass with the
    // queue intact rather than waiting for the bus inside the loop task.
    const CanFramePump::Result txResult = CanFramePump::drain(
        [this, &frameOut]() -> bool {
          if(!controller.txReady()) { return false; }
          return xQueueReceive(canTxQueue, &frameOut, static_cast<TickType_t>(0U)) == pdTRUE;
        },
        [this, &frameOut]() -> bool { return transmitFrame(frameOut); },
        maxFramesPerRun);
    if(txResult.failed) { return false; }
  }
  return true;
}

void CanHandlerEsp32::reportDroppedFrames() {
  const uint32_t queueFull = rxQueueFullReporter.takeGrowth(rxQueueFullFrames);
  if(queueFull != 0U) {
    Logger::get()->printf_P(PSTR("[CAN] RX dropped: %" PRIu32 " frames the queue had no room for\r\n"), queueFull);
  }
  const uint32_t overrun = rxOverrunReporter.takeGrowth(controller.getOverrunRxFrames());
  if(overrun != 0U) {
    Logger::get()->printf_P(PSTR("[CAN] RX overrun: %" PRIu32 " frames the controller had no room for\r\n"), overrun);
  }
  // endPacket() hands the frame over without waiting for it, so this is where a frame the bus
  // never took is reported.
  const uint32_t abandoned = txAbandonedReporter.takeGrowth(controller.getAbandonedTxFrames());
  if(abandoned != 0U) {
    Logger::get()->printf_P(PSTR("[CAN] TX abandoned: %" PRIu32 " frames the bus did not take\r\n"), abandoned);
  }
}

void CanHandlerEsp32::dispatchRxFrame(const CanFrame& frameIn) const {
  // Logger::get()->printf_P(PSTR("[CAN] Receiving: %hu | %hu | %hu\r\n"), frameIn.to, frameIn.cmd, frameIn.from);
  const uint16_t nodeCanId = static_cast<uint16_t>(frameIn.from);
  CanBase* device = deviceList.findIf([nodeCanId](const CanBase* d) -> bool { return d->getClientCanId() == nodeCanId; });
  if(device != nullptr) {
    device->canFrameArrivedCallback(frameIn);
  } else if(unclaimedFrameCallback != nullptr) {
    unclaimedFrameCallback(unclaimedFrameContext, frameIn);
  }
}

void CanHandlerEsp32::setUnclaimedFrameCallback(void (*callback)(void*, const CanFrame&), void* context) {
  unclaimedFrameCallback = callback;
  unclaimedFrameContext = context;
}

bool CanHandlerEsp32::transmitFrame(const CanFrame& frameOut) const {
  const bool beginPacketResult = controller.beginExtendedPacket(frameOut.extId, sizeof(frameOut.data)) != 0U;
  const bool packetWriteResult = beginPacketResult && (controller.write(frameOut.data, sizeof(frameOut.data)) == sizeof(frameOut.data));
  const bool endPacketResult = packetWriteResult && (controller.endPacket() != 0U);
  if(!endPacketResult) {
    // The frame is already consumed from the queue, so a TX failure would otherwise vanish
    // silently (the mains discard the runTasks() failure mask).
    Logger::get()->printf_P(PSTR("[CAN] TX failed: to=%" PRIu32 " cmd=%" PRIu32 " from=%" PRIu32 "\r\n"), static_cast<uint32_t>(frameOut.to), static_cast<uint32_t>(frameOut.cmd), static_cast<uint32_t>(frameOut.from));
    return false;
  }
  // Logger::get()->printf_P(PSTR("[CAN] Sending: %hu | %hu | %hu\r\n"), frameOut.to, frameOut.cmd, frameOut.from);
  return true;
}

bool CanHandlerEsp32::isClientIdRegistered(uint16_t clientCanId) const {
  if(xSemaphoreTakeRecursive(canDevicesListMutex, semaphoreTimeout) != pdTRUE) { return true; }  // Unknown: answer "taken".
  const CanBase* device = deviceList.findIf([clientCanId](const CanBase* d) -> bool { return d->getClientCanId() == clientCanId; });
  xSemaphoreGiveRecursive(canDevicesListMutex);
  return device != nullptr;
}

bool CanHandlerEsp32::registerCallback(CanBase* canBasePtr) {
  if(xSemaphoreTakeRecursive(canDevicesListMutex, semaphoreTimeout) != pdTRUE) { return false; }
  const bool appendResult = deviceList.append(canBasePtr);
  xSemaphoreGiveRecursive(canDevicesListMutex);
  return appendResult;
}
#endif // ESP32 || NATIVE_TEST
