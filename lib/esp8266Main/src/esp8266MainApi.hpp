#pragma once

// What esp8266Main's files offer each other and the rest of the WiFi stack: each file's shared
// variables and functions, under the SDK's names.

#include <stddef.h>
#include <stdint.h>

extern "C" {
#include <ets_sys.h>

// esp8266MainApp.cpp
extern ETSTimer check_timeouts_timer;
extern uint16_t lwip_timer_interval;
extern uint32_t rf_cal_sec;
extern uint8_t user_init_flag;
void Cache_Read_Enable_New();
void user_uart_wait_tx_fifo_empty(uint32_t ch, uint32_t arg2);  // the UART, and the microseconds to wait at most

// esp8266MainFlash.cpp
void user_spi_flash_dio_to_qio_pre_init();

// esp8266MainLib.cpp
uint8_t bit_popcount(uint32_t value);

// esp8266MainLwipIf.cpp
extern char* wifi_station_hostname;
extern uint8_t wifi_station_default_hostname;
void* eagle_lwip_if_alloc(uint8_t* vif, const uint8_t* mac, const uint32_t* info);
void eagle_lwip_if_free(uint8_t* vif);
void* eagle_lwip_getif(uint32_t index);

// esp8266MainSystem.cpp
extern uint8_t protect_flag;
extern uint8_t deep_sleep_flag;
extern uint8_t timer2_ms_flag;
void system_restart_local();
bool spi_flash_erase_sector_check(uint16_t sector);
bool system_overclock();
bool system_restoreclock();
void system_station_got_ip_set(const uint32_t* address, const uint32_t* mask, const uint32_t* gateway);
bool system_get_string_from_flash(const char* source, char* destination, uint16_t size);
uint8_t system_get_checksum(const uint8_t* data, uint16_t length);
void wifi_param_save_protect_with_check(uint16_t sector, uint32_t sectorSize, const void* data, uint16_t length);
void system_save_sys_param();

// esp8266MainTimer.cpp
extern ETSTimer* timer_list;
void ets_timer_init();

// esp8266MainWifi.cpp
extern uint8_t dhcps_flag;
extern uint8_t dhcpc_flag;
extern uint8_t status_led_output_level;
void wifi_station_dhcpc_event();
void wifi_station_save_bssid();
void wifi_station_set_default_hostname(const uint8_t* mac);
bool wifi_softap_cacl_mac(uint8_t* destination, const uint8_t* source);
bool wifi_softap_set_default_ssid();
bool wifi_softap_deauth(const uint8_t* mac);
}
