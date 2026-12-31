#pragma once

#include <stddef.h>                                                 /// size_t.
#include <stdint.h>                                                 /// Standard fixed-width integer types.
#include <stdio.h>                                                  /// snprintf.

/// @brief The name a device asks its router to know it by: the build environment's, without the
/// "project_" every one of them starts with, and the last three bytes of the MAC address.
class DeviceHostname final {
public:
  /// @brief How large a buffer the hostname needs.
  /// @param envName Name of the build environment.
  /// @return The size in bytes, the terminator included.
  [[nodiscard]] static constexpr size_t getBufSize(const char* envName) {
    const char* name = skipPrefix(envName);
    size_t length = 0U;
    while(name[length] != '\0') { length++; }
    return length + 1U + (2U * macSuffixBytes) + 1U;                // An underscore, two digits a byte and the terminator.
  }

  /// @brief Builds the hostname.
  /// @param[out] hostname Receives it, cut short when the buffer is smaller than getBufSize() says.
  /// @param size Size of the buffer.
  /// @param envName Name of the build environment.
  /// @param mac The device's MAC address.
  static void build(char* hostname, size_t size, const char* envName, const uint8_t (&mac)[6]) {
    (void)snprintf(hostname, size, "%s_%02x%02x%02x", skipPrefix(envName), mac[3], mac[4], mac[5]);
  }

  DeviceHostname() = delete;                                        // Delete constructor.

private:
  static constexpr char prefix[] = "project_";
  static constexpr size_t macSuffixBytes = 3U;                      // How many bytes from the end of the MAC address the hostname has.

  [[nodiscard]] static constexpr const char* skipPrefix(const char* envName) {
    size_t i = 0U;
    while((prefix[i] != '\0') && (envName[i] == prefix[i])) { i++; }
    return (prefix[i] == '\0') ? (envName + i) : envName;
  }
};
