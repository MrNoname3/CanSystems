#pragma once

// What esp8266Pp's files offer each other and the rest of the WiFi stack: each file's shared
// variables and functions, under the SDK's names.

#include <stddef.h>
#include <stdint.h>

struct Ac;
struct DmaDescriptor;
struct EsfBuf;
struct LmacConfMib;
struct Trc;
struct TxControl;

namespace Esp8266Pp {

  // Who is told that a frame has left, for ppRegisterTxCallback(). There is room for ten.
  enum TxCallback : uint8_t {
    txCallbackProbe,
    txCallbackAccessPointCipher,
    txCallbackManagement,
    txCallbackEapol,
    txCallbackBeacon,
    txCallbackSleepNull,
    txCallbackWakeNull,
    txCallbackEspnow,
    txCallbackFreedom,
    txCallbackSimplePair,
  };

}  // namespace Esp8266Pp

extern "C" {
#include <ets_sys.h>

// esp8266PpEsfBuf.cpp
void* esf_buf_alloc(void* pbuf, uint32_t type, uint32_t length);
void esf_buf_recycle(void* buffer, uint32_t type);
void esf_buf_setup();
void* esf_rx_buf_alloc(uint32_t type);

// esp8266PpFpm.cpp
uint32_t fpm_rf_is_closed();
uint32_t fpm_is_open();
uint8_t fpm_allow_tx();
void fpm_close();
void fpm_open();
void fpm_attach();
void fpm_do_wakeup();
int8_t fpm_do_sleep(uint32_t microseconds);
uint8_t get_fpm_auto_sleep_flag();

// esp8266PpIfHwctrl.cpp
uint8_t* ic_get_addr(uint32_t interface);
uint8_t ic_is_pure_sta(uint32_t interface);
void ic_set_vif(uint32_t interface, uint32_t action, const uint8_t* mac, uint32_t opmode, uint32_t p2p);
void ic_set_sta(uint32_t interface, uint32_t set, const uint8_t* node, uint32_t index, uint32_t aid, uint32_t phyMode, uint32_t signal, uint32_t b);
int32_t ic_set_key(uint32_t interface, uint32_t algorithm, uint32_t keyIndex, const uint8_t* address, uint32_t entry, const uint8_t* key, uint8_t keyLength);
void ic_bss_info_update(uint32_t interface, const uint8_t* bssid, uint32_t state, uint32_t aid);
void ic_remove_key(uint32_t entry);
int8_t ic_get_rssi(uint32_t interface, const uint8_t* node);

// esp8266PpLmac.cpp
extern LmacConfMib lmacConfMib;
extern EsfBuf* our_tx_eb;
void lmacInit();
uint32_t lmacIsIdle(uint32_t index);
Ac* GetAccess(uint32_t index);
void lmacProcessTXStartData(uint32_t queue);
void lmacProcessTxSuccess(uint32_t index, uint32_t rssi);
void lmacDiscardAgedMSDU(Ac* ac, EsfBuf* buffer, uint32_t post);
void lmacProcessTxTimeout();
void lmacProcessAllTxTimeout();
void lmacProcessCollisions();
uint32_t lmacMSDUAged(const EsfBuf* buffer);
void lmacProcessCtsTimeout(uint32_t index);
void lmacProcessAckTimeout();
void lmacProcessRtsStart(uint32_t index);
void lmacProcessTxRtsError(uint32_t error, uint32_t index);
void lmacProcessTxError(uint32_t error);
void lmacTxFrame(EsfBuf* buffer, uint32_t index);
void lmacRxDone(void* buffer);

// esp8266PpPm.cpp
void pm_set_gpio_wakeup_pin(uint32_t pin, uint32_t type);
void pm_clear_gpio_wakeup_pin();
uint32_t pm_rtc_clock_cali_proc();
uint32_t pm_get_ck170_period();
uint32_t pm_rf_is_closed();
void pm_set_sleep_type_from_upper(uint8_t type);
uint8_t pm_get_sleep_type();
void pm_shutdown();
void pm_open(int32_t interface);
void pm_onBcnRx(EsfBuf* buffer, const uint8_t* body, const uint8_t* end);
void pm_incr_active_cnt();
void pm_keep_active_disable();
void pm_keep_active_enable();
void pm_enable_gpio_wakeup();
void pm_attach();
int32_t pm_is_waked();
int32_t pm_is_open();
void pm_scan_lock();
void pm_force_scan_unlock();
uint32_t pm_scan_unlocked();
uint8_t pm_allow_tx(uint32_t interface);
int32_t pm_assoc_parse(const uint8_t* response);
void pm_set_addr(uint32_t interface, const uint8_t* node);
uint8_t pm_sleep_for(const uint8_t* node);
void pm_post(int32_t event);

// esp8266PpPp.cpp
extern uint16_t NoiseTimerInterval;
extern uint16_t sleep_start_wait_time;
extern uint8_t test_freq_val_first;
extern uint8_t pend_flag_noise_check;
extern uint8_t pend_flag_periodic_cal;
extern uint8_t idle_timer_reopen_flag;
extern uint8_t total_buffed_eb_num;
extern uint8_t test_freq_val_force_flag;
extern int16_t TestStaFreqCalValFilter;
extern int16_t PktsNumInOneChk;
extern int32_t AllFreqOffsetInOneChk;
extern int16_t AvgFreqOffsetInOneChk;
void PPWdtReset();
void pp_soft_wdt_init();
void pp_soft_wdt_feed();
void pp_soft_wdt_stop();
void pp_soft_wdt_restart();
// Around a light sleep; a watchdog that is stopped stays so.
void pp_soft_wdt_sleep();
void pp_soft_wdt_wake();
// system_hw_wdt_set_timeout() for a caller that holds the interrupts.
void pp_hw_wdt_set_timeout(uint32_t ms);
bool pp_hw_wdt_extend();
void pp_disable_noise_timer();
void reset_noise_timer(uint16_t interval);
void pp_disable_idle_timer();
void pp_enable_idle_timer();
void pp_try_enable_idle_timer();
void HdlAllBuffedEb(int32_t discard);
int32_t ppSendPkt(void* packet);
void ppProcessWaitQ();
int32_t ppRegisterTxCallback(void (*callback)(void* packet), int32_t id);
int32_t ppUnregisterTxCallback(int32_t id);
void ppRecycleRxPkt(void* packet);
int32_t ppCheckTxIdle(int32_t interface);
uint8_t freq_change_sta_scan_force_enable();
void freq_changle_sta_scan_do_cb(int32_t status);
void freq_change_check_scan_start(void (*callback)(void* argument, int32_t status), void* argument);
void freq_change_check_scan_done(int32_t status, uint32_t type);
EsfBuf* ppGetTxQFirstAvail_Locked(uint32_t tid);
void pp_attach();
EsfBuf* ppFetchTxQFirstAvail(uint32_t tid);
EsfBuf* ppDequeueTxQ(uint32_t tid);
void ppRollBackTxQ(EsfBuf* buffer);
void ppRecordBarRRC(uint32_t tid, uint32_t tries);
void ppTxqUpdateBitmap(uint32_t tid, uint32_t sequence, uint32_t low, uint32_t high, uint32_t tries);
void ppEnqueueTxDone(EsfBuf* buffer);
void ppEnqueueRxq(EsfBuf* buffer);
int32_t pp_post(uint32_t signal);
int32_t pp_post2(uint32_t priority, uint32_t signal, uint32_t parameter);
uint32_t ppCalTxop(uint32_t tid, uint32_t nav, uint32_t limit);
void ppCalFrameTimes(EsfBuf* buffer);

// esp8266PpRateControl.cpp
uint32_t RC_SetBasicRate(uint32_t basicRates, uint32_t mode);
uint16_t RC_GetAckTime(uint32_t rate);
uint16_t RC_GetCtsTime(uint32_t rate, uint32_t length, uint32_t extra);
uint16_t RC_GetBlockAckTime(uint32_t rate);

// esp8266PpTrc.cpp
int32_t rc_set_rate_limit_id(uint32_t mode, uint32_t interface, uint32_t fastest, uint32_t slowest);
void rcUpdatePhyMode(Trc* trc, uint32_t margin, uint32_t ht);
void rcAttach();
Trc* rc_enable_trc(uint32_t interface, const uint8_t* node, uint32_t index, uint32_t aid);
uint8_t rc_get_mask();
void rc_disable_trc(uint32_t interface, const uint8_t* node, uint32_t index);
void rc_disable_trc_by_interface(uint32_t interface);
Trc* rc_get_sta_trc(uint32_t interface);
Trc* rc_get_trc(uint32_t interface, const uint8_t* node);
Trc* rc_get_trc_by_index(uint32_t index);
int32_t rc_only_sta_trc();
void rcUpdateTxDone(Trc* trc, TxControl* control);
void rcUpdateRxDone(Trc* trc, const uint8_t* rssi);
void rcUpdateDataRxDone();
void rcGetSched(Trc* trc, TxControl* control);
void rcGetRate(Trc* trc, TxControl* control);
uint32_t rcReachRetryLimit(const TxControl* control);

// esp8266PpWdev.cpp
extern uint32_t WdevTimOffSet;
void wDev_Set_Beacon_Int(uint32_t interval);
void wDev_Reset_TBTT();
uint32_t wDev_Get_Next_TBTT();
void wDev_Initialize();
void wDev_SetMacAddress(uint32_t interface, const uint8_t* mac);
void wDev_SetRxPolicy(uint32_t policy, uint32_t interface, const uint8_t* bssid);
void wDev_EnableUcRx(uint32_t interface);
void wDev_DisableUcRx(uint32_t interface);
int32_t wDev_Is_Mac_Key_Exist(const uint8_t* mac, uint32_t keyIndex);
uint32_t wDevKeyVersion(uint32_t entry);
uint32_t wDevKeyStale(const EsfBuf* buffer);
uint32_t wDevKeyInterface(uint32_t entry);
void lmacAwaitStale();
void wDev_remove_KeyEntry(uint32_t entry);
void wDev_remove_KeyEntry_all_cnx(uint32_t interface);
void wDev_Crypto_Conf(uint32_t interface, uint32_t algorithm);
void wDev_Crypto_Disable(uint32_t interface);
void wDevEnableRx();
bool wdev_prepare_sniffer();
void wdev_go_sniffer();
void wdev_exit_sniffer();
void wDev_MacTim1SetFunc(void (*callback)());
void wDev_MacTim1Arm(uint32_t microseconds);
void wDev_ProcessFiq(void* argument, void* frame);
void wDev_EnableTransmit(uint32_t index, uint32_t aifs, uint32_t backoff);
void Tx_Copy2Queue(uint32_t index);
void wDev_ProcessCollision(uint32_t index);
uint32_t wDev_GetTxqCollisions();
void wDev_ClearTxqCollisions();
void wDev_SetWaitingQueue(uint32_t queue);
void wDev_ClearWaitingQueue(uint32_t queue);
uint8_t wDev_SetFrameAckType(uint32_t frame, uint32_t type);
void wDev_AppendRxBlocks(DmaDescriptor* first, DmaDescriptor* last, uint32_t count);
void wDev_Insert_KeyEntry(uint32_t algorithm, uint32_t interface, uint32_t keyIndex, const uint8_t* mac, uint32_t entry, const uint8_t* key, uint32_t keyLength);
int32_t wDev_Get_KeyEntry(uint32_t* algorithm, uint8_t* interface, uint32_t* keyIndex, uint8_t* mac, uint32_t entry, uint8_t* key, uint32_t keyLength);
void wDev_GetBAInfo(uint8_t* tid, uint16_t* sequence, uint32_t* low, uint32_t* high);
void wDevDisableRx();
}
