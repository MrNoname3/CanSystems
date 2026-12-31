#include "deviceHostname.hpp"
#include "BDDTest.h"
#include <string>

static constexpr uint8_t address[6] = { 0x02U, 0x11U, 0x22U, 0xAAU, 0xBBU, 0x0CU };

template<size_t size>
static std::string buildIn(const char* envName) {
  char hostname[size];
  DeviceHostname::build(hostname, sizeof(hostname), envName, address);
  return hostname;
}

bool test_the_name_is_whole() {
  IT("has the environment's name without its prefix, and the end of the MAC address, in a buffer just large enough");
  static constexpr char prefixed[] = "project_esp32_can";
  static constexpr char plain[] = "bench";
  static constexpr char nearly[] = "projects_can";
  IS_TRUE(buildIn<DeviceHostname::getBufSize(prefixed)>(prefixed) == "esp32_can_aabb0c");
  IS_TRUE(buildIn<DeviceHostname::getBufSize(plain)>(plain) == "bench_aabb0c");
  IS_TRUE(buildIn<DeviceHostname::getBufSize(nearly)>(nearly) == "projects_can_aabb0c");
  IS_EQUAL(DeviceHostname::getBufSize(prefixed), sizeof("esp32_can_aabb0c"));
  IS_EQUAL(DeviceHostname::getBufSize("project_"), sizeof("_aabb0c"));
  END_IT
}

int main() {
  SUITE("DeviceHostname");
  test_the_name_is_whole();
  FINISH
}
