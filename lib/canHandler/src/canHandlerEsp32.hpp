#pragma once
#if defined(ESP32) || defined(NATIVE_TEST)
#include "canHandlerBase.hpp"                                       /// Base class for CAN handling.
#include "ESP32SJA1000.h"                                           /// The CAN controller this handler drives.
#include "canFramePump.hpp"                                         /// Bounded frame drain shared by both directions.
#include "intrusiveList.hpp"                                        /// Intrusive list of the registered CAN devices.
#include "deltaCounter.hpp"                                         /// Growth of a free-running interrupt counter.
#include <stdint.h>                                                 /// Standard fixed-width integer types.
#include "taskHandler.hpp"                                          /// Class for task scheduling.
#include "common.hpp"                                               /// Common definitions and functions.
#include "freertos/queue.h"                                         /// FreeRTOS API for queue management.
#include "freertos/portmacro.h"                                     /// FreeRTOS API for port-specific macros.
#include <freertos/semphr.h>                                        /// FreeRTOS API for semaphore handling.
#include <freertos/projdefs.h>                                      /// FreeRTOS project-wide definitions and configurations.

class CanBase;                                                      // Forward declaration of the `CanBase` class.

/// @brief Handles CAN communication specifically for the ESP32 platform.
class CanHandlerEsp32 final : public CanHandlerBase {
private:
  static constexpr uint32_t defaultCanBaudRate = 500000U;                 // Default CAN bus speed (500 Kb/s).
  static constexpr uint8_t canRxQueueSize = 100U;                         // Size of the RX queue for incoming CAN frames.
  static constexpr uint8_t canTxQueueSize = 100U;                         // Size of the TX queue for outgoing CAN frames.
  static constexpr TickType_t canTxQueueTimeout = pdMS_TO_TICKS(50U);     // Timeout for TX queue operations (50 ms).
  static constexpr TickType_t semaphoreTimeout = pdMS_TO_TICKS(5U);       // Timeout for semaphore operations (5 ms).
  static constexpr uint8_t maxFramesPerRun = 8U;                          // Frame budget per run() and direction.

public:
  /// @brief Constructor for CanHandlerEsp32.
  /// @param controller CAN controller this handler drives. Also handed to the receive ISR,
  /// which is static and so cannot reach it through an instance.
  explicit CanHandlerEsp32(ESP32SJA1000& controller);

  /// @brief Default destructor.
  ~CanHandlerEsp32() override = default;

  /// @brief Initializes the CAN handler with the default baud rate.
  /// @return `true` if operations are successful, `false` otherwise.
  bool init() override {
    return init(defaultCanBaudRate);
  }

  /// @brief Handles ongoing CAN communication in a non-blocking loop.
  /// @return `true` if operations are successful, `false` otherwise.
  bool run() override;

  /// @brief Sends a CAN frame.
  /// @param frameOut The CAN frame to send.
  /// @return `true` if the frame was successfully sent, `false` otherwise.
  [[nodiscard]] bool send(const CanFrame& frameOut) const;

  /// @brief Sends a CAN frame with a specified command and data payload.
  /// @param command 9-bit command value.
  /// @param data Array of 8 bytes containing the payload.
  /// @return `true` if the frame was sent successfully, `false` otherwise.
  [[nodiscard]] bool send(uint16_t command, const uint8_t (&data)[8]) const override;

  /// @brief Registers the receiver for frames from a sender no registered device answers to.
  /// @details A node with no address of its own is exactly that: it announces from an address it
  /// derived, which no device is built for. Without a receiver such a frame is dropped.
  /// @param callback Called with `context` and the frame; nullptr clears it.
  /// @param context Handed back to `callback` unchanged.
  void setUnclaimedFrameCallback(void (*callback)(void* context, const CanFrame& frameIn), void* context);

  /// @brief Whether a registered device already answers on this client id.
  /// @param clientCanId The id to look for.
  /// @return `true` when one of this handler's devices holds it.
  [[nodiscard]] bool isClientIdRegistered(uint16_t clientCanId) const;

  /// @brief Registers a callback for a CAN device.
  /// @param canBasePtr Pointer to the CAN device.
  /// @return `true` if the callback was successfully registered, `false` otherwise.
  bool registerCallback(CanBase* canBasePtr);

  CanHandlerEsp32(const CanHandlerEsp32&) = delete;                       // Define copy constructor.
  CanHandlerEsp32& operator=(const CanHandlerEsp32&) = delete;            // Define copy assignment operator.
  CanHandlerEsp32(CanHandlerEsp32&&) = delete;                            // Define move constructor.
  CanHandlerEsp32& operator=(CanHandlerEsp32&&) = delete;                 // Define move assignment operator.

private:
  /// @brief Initializes the CAN bus with the specified baud rate.
  /// @param canBaud Baud rate for CAN communication.
  /// @return `true` if initialization was successful, `false` otherwise.
  bool init(uint32_t canBaud);

  /// @brief Interrupt service routine for CAN RX events.
  /// @details Runs with the flash cache enabled, so it does not belong in IRAM: the driver
  /// allocates the interrupt without `ESP_INTR_FLAG_IRAM`, and the controller accessors this
  /// reads the frame through live in flash themselves.
  /// @param payloadBytes Payload length of the frame the controller has just parsed, as
  /// the driver's onReceive() callback receives it. A frame with none is dropped here; see the
  /// definition for why.
  static void rxInterrupt(uint8_t payloadBytes);

  /// @brief Hands one received frame to the device registered for its sender id.
  /// @param frameIn Frame taken from the receive queue.
  /// @note The caller must hold `canDevicesListMutex`.
  void dispatchRxFrame(const CanFrame& frameIn) const;

  /// @brief Puts one frame on the bus.
  /// @param frameOut Frame taken from the transmit queue.
  /// @return `true` when the controller accepted and sent it.
  [[nodiscard]] bool transmitFrame(const CanFrame& frameOut) const;

  /// @brief Logs the frames lost in either direction since the previous pass.
  void reportDroppedFrames();

  static ESP32SJA1000* isrController;                                     // Controller the receive ISR reads frames from.
  static QueueHandle_t canRxQueue;                                        // Queue for received CAN frames.
  // Written only by rxInterrupt(), read only by reportDroppedFrames(). Free-running: the
  // reader keeps its own mark, so the interrupt never competes with a reset.
  static volatile uint32_t rxQueueFullFrames;                             // Receive queue had no room for the frame.

  ESP32SJA1000& controller;                                               // CAN controller this handler drives.
  QueueHandle_t canTxQueue;                                               // Queue for transmitting CAN frames.
  IntrusiveList<CanBase> deviceList;                                      // Registered CAN devices, keyed by client CAN id.
  void (*unclaimedFrameCallback)(void*, const CanFrame&) = nullptr;       // Receiver for frames no device answers to.
  void* unclaimedFrameContext = nullptr;                                  // Handed back to that receiver.
  DeltaCounter rxQueueFullReporter;                                       // Mark for the queue-full counter.
  DeltaCounter rxOverrunReporter;                                         // Mark for the driver's overrun counter.
  DeltaCounter txAbandonedReporter;                                       // Mark for the driver's abandoned-frame counter.
  // Recursive: dispatchRxFrame() calls a device's callback while holding this, and that callback
  // may ask the handler what else is registered - a plain mutex would answer its own timeout.
  SemaphoreHandle_t canDevicesListMutex;                                  // Mutex for accessing the CAN devices list.
};
using CanHandler = CanHandlerEsp32;                                       // Alias `CanHandler` to `CanHandlerEsp32`.

/// @brief Base class for CAN devices that interact with the CAN handler.
class CanBase : public virtual Task {
public:
  /// @brief Pure virtual function to initialize the CAN device.
  /// @return `true` if operations are successful, `false` otherwise.
  [[nodiscard]] bool init() override = 0;

  /// @brief Pure virtual function to handle ongoing operations for the CAN device.
  /// @return `true` if operations are successful, `false` otherwise.
  [[nodiscard]] bool run() override = 0;

  /// @brief Checks if a client CAN ID is valid.
  /// @param canId The client CAN ID to validate.
  /// @return `true` if the CAN ID is valid, `false` otherwise.
  [[nodiscard]] bool isClientCanIdValid(uint16_t canId) {
    const bool isLocalCanId = (canId == canHandler.getLocalCanId());
    const bool isMasterCanId = (canId == canHandler.getMasterCanId());
    return (!isLocalCanId && !isMasterCanId);
  }

  /// @brief Gets the client CAN ID.
  /// @return The client CAN ID.
  [[nodiscard]] uint16_t getClientCanId() const { return clientCanId; }

  /// @brief Whether an id could be given to a device without colliding with something known.
  /// @details Beyond the reserved pair, this rules out the ids the handler's own devices already
  /// answer on - two of them on one address would talk over each other on the bus.
  /// @param candidateCanId The id to test.
  /// @return `true` when nothing known holds it.
  [[nodiscard]] bool isClientCanIdFree(uint16_t candidateCanId) {
    return isClientCanIdValid(candidateCanId) && !canHandler.isClientIdRegistered(candidateCanId);
  }

  /// @brief Callback function for received CAN frames.
  /// @param canFrame The received CAN frame.
  virtual void canFrameArrivedCallback(const CanHandler::CanFrame& canFrame) = 0;

  /// @brief Sends a CAN frame with a specified command and data payload.
  /// @param command 9-bit command value representing the specific action or request.
  /// @param data Array of 8 bytes containing the payload.
  /// @return `true` if the frame was sent successfully, `false` otherwise.
  [[nodiscard]] bool sendCanFrame(uint16_t command, const uint8_t (&data)[8]) const {
    return canHandler.send(CanHandler::CanFrame{ getClientCanId(), command, canHandler.getLocalCanId(), data });
  }

  /// @brief Sends a CAN frame with a command and data payload, using a `CanCmd` enum for the command.
  /// @param command A `CanCmd` value representing the specific action or request.
  /// @param data Array of 8 bytes containing the payload.
  /// @return `true` if the frame was sent successfully, `false` otherwise.
  template<typename Cmd>
  [[nodiscard]] bool sendCanFrame(Cmd command, const uint8_t (&data)[8]) const {
    static_assert(IsCanCommand<Cmd>::value, "sendCanFrame() takes a CAN command enum, not a raw value");
    return sendCanFrame(static_cast<uint16_t>(command), data);
  }

  /// @brief Sends a CAN frame with a specified command and an empty data payload.
  /// @param command 9-bit command value representing the specific action or request.
  /// @return `true` if the frame was sent successfully, `false` otherwise.
  [[nodiscard]] bool sendCanFrame(uint16_t command) const {
    uint8_t data[8] = { 0U };
    return sendCanFrame(command, data);
  }

  /// @brief Sends a CAN frame with a command and an empty data payload, using a `CanCmd` enum for the command.
  /// @param command A `CanCmd` value representing the specific action or request.
  /// @return `true` if the frame was sent successfully, `false` otherwise.
  template<typename Cmd>
  [[nodiscard]] bool sendCanFrame(Cmd command) const {
    static_assert(IsCanCommand<Cmd>::value, "sendCanFrame() takes a CAN command enum, not a raw value");
    return sendCanFrame(static_cast<uint16_t>(command));
  }

  /// @brief Sends a CAN response frame with a specified command and a single boolean response value.
  /// @param command 9-bit command value representing the specific action or request.
  /// @param response Boolean value indicating the response to the command (`true` or `false`).
  /// @return `true` if the frame was sent successfully, `false` otherwise.
  [[nodiscard]] bool sendCanResponse(uint16_t command, bool response) const {
    const uint8_t data[8] = { static_cast<uint8_t>(response), 0U, 0U, 0U, 0U, 0U, 0U, 0U };
    return sendCanFrame(command, data);
  }

  /// @brief Sends a CAN response frame with a command and a single boolean response value,
  /// using a `CanCmd` enum for the command.
  /// @param command A `CanCmd` value representing the specific action or request.
  /// @param response Boolean value indicating the response to the command (`true` or `false`).
  /// @return `true` if the frame was sent successfully, `false` otherwise.
  template<typename Cmd>
  [[nodiscard]] bool sendCanResponse(Cmd command, bool response) const {
    static_assert(IsCanCommand<Cmd>::value, "sendCanResponse() takes a CAN command enum, not a raw value");
    return sendCanResponse(static_cast<uint16_t>(command), response);
  }

  /// @brief How many devices were built with a client id the handler would not take.
  /// @details Such a device receives nothing: no frame is ever dispatched to it.
  [[nodiscard]] static uint8_t getUnregisteredCount() { return unregisteredDevices; }

  /// @brief Returns the next device in the intrusive linked list managed by CanHandlerEsp32.
  [[nodiscard]] CanBase* getNext() const { return nextDevice; }

  /// @brief Sets the next device pointer. Used internally by CanHandlerEsp32 to build the device list.
  void setNext(CanBase* next) { nextDevice = next; }

  CanBase(const CanBase&) = delete;                       // Define copy constructor.
  CanBase& operator=(const CanBase&) = delete;            // Define copy assignment operator.
  CanBase(CanBase&&) = delete;                            // Define move constructor.
  CanBase& operator=(CanBase&&) = delete;                 // Define move assignment operator

protected:
  /// @brief Constructor for the CanBase class.
  /// @param canHandler Reference to the CAN handler.
  /// @param clientCanId Client CAN ID for the device.
  CanBase(CanHandler& canHandler, uint16_t clientCanId) :
    canHandler(canHandler),
    clientCanId(clientCanId) {
    // Counted rather than logged: devices are globals, built before the serial port is open.
    // The handler prints the count with the device list once there is somewhere to print to.
    if(!isClientCanIdValid(this->clientCanId) || !this->canHandler.registerCallback(this)) {
      unregisteredDevices++;
    }
  }

  /// @brief Virtual destructor of the object.
  ~CanBase() override = default;

private:
  static uint8_t unregisteredDevices;                     // Devices whose construction did not reach the list.

  CanHandler& canHandler;                                 // Reference to the CAN handler instance.
  const uint16_t clientCanId;                             // Client CAN ID for this device.
  CanBase* nextDevice = nullptr;                          // Intrusive linked list pointer, managed by CanHandlerEsp32.
};
#endif // ESP32 || NATIVE_TEST
