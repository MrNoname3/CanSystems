#pragma once
// Host stand-in for the ESP32 DPORT registers. Of what they hold only the reset of the CAN
// peripheral has an effect, on the model of it.

#include <stdint.h>

constexpr uint32_t DPORT_PERIP_CLK_EN_REG = 0U;
constexpr uint32_t DPORT_PERIP_RST_EN_REG = 1U;
constexpr uint32_t DPORT_CAN_CLK_EN = 0U;
constexpr uint32_t DPORT_CAN_RST = 1U;

/// @brief Tells the CAN model which bits of a DPORT register have been set.
void esp32DportSet(uint32_t reg, uint32_t mask);

#define DPORT_SET_PERI_REG_MASK(reg, mask) esp32DportSet((reg), (mask))
#define DPORT_CLEAR_PERI_REG_MASK(reg, mask) ((void)(reg), (void)(mask))
