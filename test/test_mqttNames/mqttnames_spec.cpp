#include "mqttNames.hpp"
#include "BDDTest.h"
#include <string>

static constexpr uint8_t address[6] = { 0x02U, 0x11U, 0x22U, 0xAAU, 0xBBU, 0x0CU };

bool test_device_id() {
  IT("the device id is what follows the first underscore, and there may be none");
  IS_TRUE(std::string(MqttNames::getDeviceId("project_esp32_can")) == "esp32_can");
  IS_TRUE(std::string(MqttNames::getDeviceId("a_b")) == "b");
  IS_TRUE(MqttNames::getDeviceId("project") == nullptr);
  IS_TRUE(MqttNames::getDeviceId("project_") == nullptr);
  IS_TRUE(MqttNames::getDeviceId("") == nullptr);
  END_IT
}

bool test_names() {
  IT("every name carries the whole MAC address, each byte in two digits");
  MqttNames names;
  IS_TRUE(names.build("esp32_can", address));
  IS_TRUE(std::string(names.client) == "esp32_can_021122aabb0c");
  IS_TRUE(std::string(names.sender) == "iot/dtos/021122aabb0c/");
  IS_TRUE(std::string(names.receiver) == "iot/stod/021122aabb0c/#");
  IS_TRUE(std::string(names.availability) == "iot/dtos/021122aabb0c/availability");
  END_IT
}

bool test_client_name_limit() {
  IT("a client name that would lose the end of the MAC address is refused");
  MqttNames names;
  const std::string longest(sizeof(names.client) - 1U - 1U - MqttTopics::getMacHexLen(), 'x');
  IS_TRUE(names.build(longest.c_str(), address));
  IS_TRUE(std::string(names.client) == (longest + "_021122aabb0c"));
  IS_FALSE(names.build((longest + "x").c_str(), address));
  END_IT
}

int main() {
  SUITE("MqttNames");
  test_device_id();
  test_names();
  test_client_name_limit();
  FINISH
}
