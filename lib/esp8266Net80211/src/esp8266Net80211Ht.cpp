#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libnet80211 ieee80211_ht.o, in source: every global it defines is defined here, so the
// linker never pulls that member in, and one left out fails the link as a duplicate. This is the
// 802.11n side of a connection: the HT capabilities and operation elements a frame carries, what
// the peer's elements leave of them (the channel width, short guard interval, the MCS set), and
// the answer to a block ack request. Offsets and signatures are those of NONOSDK22x_190703
// (esp8266Net80211Output.cpp lists the layouts).
#ifndef NONOSDK22x_190703
#error "esp8266Net80211Ht replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include <pgmspace.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace {

  // Layouts used below, besides those esp8266Net80211Output.cpp lists:
  //  - g_ic + 0x540 the radio's capability flags (bit 19 HT 20 MHz, 20-21 and 22-23 two more
  //    HT modes, 21 A-MPDU receive, 24 40 MHz, 26 / 27 short GI at 20 / 40 MHz, 29 RIFS),
  //    + 0x544 the HT capability info, + 0x546 the A-MPDU parameters, + 0x548 the extended
  //    capabilities, + 0x54a / + 0x54b two stream counts, copied to + 0x1d9 / + 0x1d8;
  //    + 0x1d4 the HT flags in use (bit 21 unequal modulation, 22 MCS 32, 23 the Tx MCS set
  //    differs, 24 MCS 32 receive);
  //  - a vif + 0x50 its HT flags (0x40 HT, 0x80 HT from a vendor element, 0x400 QoS, 0x800
  //    A-MPDU, 0x1000 / 0x2000 SM power save static / dynamic, 0x4000 RIFS, 0x8000 / 0x10000
  //    short GI at 20 / 40 MHz), + 0xd8 the peer's capability info, + 0xda its A-MPDU
  //    parameters, + 0xdb ... + 0xde its operation element (primary channel, secondary offset,
  //    protection, the 7-bit fourth byte), + 0xdf the channel width in MHz, + 0xe0 the MCS set
  //    in use (a count, then one byte each, bit 7 basic), + 0x160 + 80 * TID the block ack state.
  constexpr uint8_t elementHtCap = 45;
  constexpr uint8_t elementHtInfo = 61;
  constexpr uint8_t elementVendor = 0xdd;
  constexpr uint32_t htCapLength = 26U;
  constexpr uint32_t htInfoLength = 22U;
  constexpr uint32_t mcsSetLength = 23U;
  constexpr uint32_t mcsCount = 127U;
  constexpr uint32_t mcsTableSize = 128U;
  constexpr uint32_t ht40Above = 0x20000U;
  constexpr uint32_t ht40Below = 0x40000U;
  constexpr uint32_t ht40 = ht40Above | ht40Below;
  constexpr uint32_t htChannelMask = 0xfff8ffffU;
  constexpr uint32_t capHt40 = 2U;
  constexpr uint32_t capShortGi20 = 0x20U;
  constexpr uint32_t capShortGi40 = 0x40U;
  constexpr uint32_t capLdpc = 1U;
  constexpr uint32_t pairwiseTkip = 1U;
  constexpr int categoryBlockAck = 3;
  constexpr int actionAddbaRequest = 0;
  constexpr int actionAddbaResponse = 1;
  constexpr uint8_t subtypeAction = 0xd0;
  constexpr uint32_t headerLength = 24U;
  volatile uint32_t* const macClock = reinterpret_cast<volatile uint32_t*>(0x3ff20c00U);
  uint8_t* const anyChannel = reinterpret_cast<uint8_t*>(0xffffU);
  alignas(4) const char noBuffer[] PROGMEM = "no buf for action frame\n";

  // The fields of an ADDBA frame, in the order ht_send_action_ba_addba() writes them.
  struct Addba {
    uint16_t token;
    uint16_t status;
    uint16_t parameters;
    uint16_t timeout;
    uint16_t sequence;
  };

  template<typename T>
  T& field(void* base, size_t offset) { return *reinterpret_cast<T*>(static_cast<uint8_t*>(base) + offset); }

  uint32_t& control(void* m, uint32_t word) { return field<uint32_t*>(static_cast<uint8_t*>(m), 0x24)[word]; }

  void setBit(uint8_t* set, uint32_t bit) { set[bit / 8U] |= static_cast<uint8_t>(1U << (bit % 8U)); }

  bool bitOf(const uint8_t* set, uint32_t bit) { return ((static_cast<uint32_t>(set[bit / 8U]) >> (bit % 8U)) & 1U) != 0U; }

  // A vendor HT element carries the standard one's body behind its 4-byte vendor header.
  const uint8_t* standardElement(const uint8_t* ie) { return (ie[0] == elementVendor) ? ie + 4 : ie; }

} // namespace

extern "C" {
#include <ets_sys.h>

extern uint8_t g_ic[];

using SendAction = int (*)(uint8_t* vif, int category, int action, const void* argument);
using RecvAction = int (*)(uint8_t* vif, const uint8_t* wh, const uint8_t* frm, const uint8_t* efrm);

int sdkPrintf(const char* format, ...) asm("os_printf_plus");
uint8_t* ieee80211_find_channel(uint8_t* ic, uint32_t frequency, uint32_t flags);
uint8_t ieee80211_chan2ieee(const uint8_t* channel);
int ieee80211_recv_action_register(int category, uint32_t action, RecvAction handler);
int ieee80211_send_action_register(int category, uint32_t action, SendAction handler);
int ieee80211_send_action(uint8_t* vif, int category, uint32_t action, const void* argument);
void* ieee80211_getmgtframe(uint8_t** body, int headroom, int length);
uint32_t rc_get_trc_by_index(int index);
int ieee80211_mgmt_output(uint8_t* vif, void* m, uint8_t type);
void ieee80211_ht_node_cleanup(uint8_t* vif);
void ieee80211_parse_htcap(uint8_t* vif, const uint8_t* ie);

} // extern "C"

namespace {

  uint8_t* findHtChannel(uint8_t* ic, const uint8_t* channel, uint32_t flags) {
    return ieee80211_find_channel(ic, field<uint16_t>(const_cast<uint8_t*>(channel), 4), (field<uint32_t>(const_cast<uint8_t*>(channel), 0) & htChannelMask) | flags);
  }

  void parseHtInfo(uint8_t* vif, const uint8_t* ie) {
    vif[0xdb] = ie[2];
    vif[0xdc] = ie[3] & 3U;
    vif[0xdd] = ie[4] & 3U;
    vif[0xde] = ie[6] & 0x7fU;
  }

  // Moves the vif to the record of its channel with the given width, if the channel has one, and
  // notes the width the record it is left on has.
  void updateChannelWidth(uint8_t* vif, uint32_t width) {
    uint8_t* channel = field<uint8_t*>(vif, 0xd4);
    uint32_t flags = field<uint32_t>(channel, 0);
    const uint32_t wanted = (flags & htChannelMask) | width;
    if(wanted != flags) {
      uint8_t* found = ieee80211_find_channel(g_ic, field<uint16_t>(channel, 4), wanted);
      if(found == nullptr && (width & ht40) != 0U) { found = findHtChannel(g_ic, field<uint8_t*>(vif, 0xd4), 0x10000U); }
      channel = field<uint8_t*>(vif, 0xd4);
      if(found != nullptr && found != channel) {
        channel = found;
        field<uint8_t*>(vif, 0xd4) = found;
      }
      flags = field<uint32_t>(channel, 0);
    }
    vif[0xdf] = ((flags & ht40) != 0U) ? 40U : 20U;
  }

  // The MCS set field of the HT capabilities: every MCS the stream counts allow, MCS 32 and the
  // unequal-modulation ones when enabled, and the Tx MCS set byte.
  void setMcsSet(uint8_t* ic, uint8_t* set) {
    ic[0x1d8] = ic[0x54b];
    ic[0x1d9] = ic[0x54a];
    for(uint32_t i = 0U; i < 8U * ic[0x1d8]; ++i) { setBit(set, i); }
    if((field<uint32_t>(ic, 0x540) & 0x1000000U) != 0U && (field<uint32_t>(ic, 0x1d4) & 0x400000U) != 0U) { set[4] |= 1U; }
    if((field<uint32_t>(ic, 0x1d4) & 0x200000U) != 0U) {
      if(ic[0x1d8] >= 2U) {
        for(uint32_t i = 33U; i < 39U; ++i) { setBit(set, i); }
      }
      if(ic[0x1d8] >= 3U) {
        for(uint32_t i = 39U; i < 53U; ++i) { setBit(set, i); }
      }
      if(ic[0x1d9] >= 4U) {
        for(uint32_t i = 53U; i < 77U; ++i) { setBit(set, i); }
      }
    }
    if(ic[0x1d9] == ic[0x1d8]) {
      set[12] = 1U;
    } else {
      uint8_t txSet = static_cast<uint8_t>(((ic[0x1d9] - 1U) << 2) | 3U);
      if((field<uint32_t>(ic, 0x1d4) & 0x800000U) != 0U) { txSet |= 0x10U; }
      set[12] = txSet;
    }
  }

  // The body of the HT capabilities element: a station offers 40 MHz if the radio and one of its
  // channel's HT40 records allow it and takes the smaller A-MPDU length of its own and the access
  // point's; an access point offers 40 MHz on an HT40 channel.
  uint8_t* addHtCapBody(uint8_t* frm, uint8_t* vif) {
    const uint32_t radio = field<uint32_t>(g_ic, 0x540);
    uint32_t cap = field<uint16_t>(g_ic, 0x544) & ~capLdpc & 0xffffU;
    if((radio & 0x80000U) != 0U) { field<uint32_t>(g_ic, 0x1d4) |= 0x40000U; }
    if(((radio >> 20) & 3U) != 0U) { field<uint32_t>(g_ic, 0x1d4) |= 0x10000U; }
    if(((radio >> 22) & 3U) != 0U) { field<uint32_t>(g_ic, 0x1d4) |= 0x20000U; }
    uint32_t lengthExponent = 0U;
    uint32_t spacing = 0U;
    uint8_t* const channel = field<uint8_t*>(vif, 0xd4);
    if(field<int32_t>(vif, 0xc8) != 0) {
      cap = (((field<uint32_t>(channel, 0) >> 17) & 3U) != 0U) ? (cap | capHt40) : (cap & ~capHt40);
    } else {
      cap = ((radio & 0x1000000U) != 0U) ? (cap | capHt40) : (cap & ~capHt40);
      const uint32_t own = field<uint16_t>(g_ic, 0x546);
      uint32_t theirs = vif[0xda];
      lengthExponent = ((own & 3U) < (theirs & 3U)) ? (own & 3U) : (theirs & 3U);
      // The spacings compare as the SDK has them, masked after the shift.
      if(((own >> 2) & 0x1cU) >= ((theirs >> 2) & 0x1cU)) { theirs = own; }
      spacing = (theirs >> 2) & 7U;
      if(channel != anyChannel && findHtChannel(g_ic, channel, ht40Above) == nullptr && findHtChannel(g_ic, field<uint8_t*>(vif, 0xd4), ht40Below) == nullptr) {
        cap &= ~capHt40;
      }
    }
    cap = ((radio & 0x4000000U) != 0U) ? (cap | capShortGi20) : (cap & ~capShortGi20);
    cap = ((radio & 0x8000000U) != 0U && (cap & capHt40) != 0U) ? (cap | capShortGi40) : (cap & ~capShortGi40);
    frm[0] = static_cast<uint8_t>(cap);
    frm[1] = static_cast<uint8_t>(cap >> 8);
    frm[2] = static_cast<uint8_t>((lengthExponent & 3U) | ((spacing << 2) & 0x1cU));
    memset(frm + 3, 0, mcsSetLength);
    setMcsSet(g_ic, frm + 3);
    const uint16_t extended = field<uint16_t>(g_ic, 0x548);
    frm[19] = static_cast<uint8_t>(extended);
    frm[20] = static_cast<uint8_t>(extended >> 8);
    return frm + htCapLength;
  }

  // The basic MCS set field: the MCS of `rates` (a count, then one byte each) marked basic.
  void setBasicHtRates(uint8_t* set, const uint8_t* rates) {
    for(uint32_t i = 0U; i < rates[0]; ++i) {
      const uint8_t rate = rates[1U + i];
      const uint32_t mcs = rate & 0x7fU;
      if((rate & 0x80U) != 0U && mcs < mcsCount) { setBit(set, mcs); }
    }
  }

  uint8_t* addHtInfoBody(uint8_t* frm, uint8_t* vif) {
    memset(frm, 0, htInfoLength);
    uint8_t* const channel = field<uint8_t*>(vif, 0xd4);
    frm[0] = ieee80211_chan2ieee(channel);
    uint8_t second = ((field<uint32_t>(g_ic, 0x540) & 0x20000000U) != 0U) ? 8U : 0U;
    frm[1] = second;
    const uint32_t flags = field<uint32_t>(channel, 0);
    if((flags & ht40Above) != 0U) {
      second |= 1U;
    } else if((flags & ht40Below) != 0U) {
      second |= 3U;
    }
    frm[1] = second;
    if(((field<uint32_t>(channel, 0) >> 17) & 3U) != 0U) { frm[1] = second | 4U; }
    frm[2] = vif[0xdd];
    setBasicHtRates(frm + 6, vif + 0xe0);
    return frm + htInfoLength;
  }

  // Accepts a block ack agreement for the TID asked, with an immediate policy and no A-MSDU,
  // when the node has QoS and the radio A-MPDU receive; declines it otherwise.
  int recvAddbaRequest(uint8_t* vif, const uint8_t* /*wh*/, const uint8_t* frm, const uint8_t* /*efrm*/) {
    if(vif == nullptr || field<uint8_t*>(vif, 0x90) == nullptr) { return 1; }
    const uint32_t parameters = frm[3] | (static_cast<uint32_t>(frm[4]) << 8);
    Addba answer = {};
    answer.token = frm[2];
    const bool accepted = (field<uint32_t>(vif, 0x50) & 0x400U) != 0U && (field<uint32_t>(g_ic, 0x540) & 0x200000U) != 0U;
    answer.status = accepted ? 0U : 1U;
    answer.parameters = static_cast<uint16_t>((((parameters >> 6) & 0x3ffU) << 6) | (((parameters >> 2) & 0xfU) << 2) | 2U);
    (void)ieee80211_send_action(vif, categoryBlockAck, actionAddbaResponse, &answer);
    return 0;
  }

  int sendAddba(uint8_t* vif, int category, int action, const void* argument) {
    if(vif == nullptr || field<uint8_t*>(vif, 0x90) == nullptr) { return 1; }
    const Addba* const addba = static_cast<const Addba*>(argument);
    uint8_t* frm = nullptr;
    void* const m = ieee80211_getmgtframe(&frm, static_cast<int>(headerLength), 9);
    if(m == nullptr) {
      (void)sdkPrintf(noBuffer);
      return 1;
    }
    frm[0] = static_cast<uint8_t>(category);
    frm[1] = static_cast<uint8_t>(action);
    frm[2] = static_cast<uint8_t>(addba->token);
    frm += 3;
    if(action == actionAddbaResponse) {
      frm[0] = static_cast<uint8_t>(addba->status);
      frm[1] = static_cast<uint8_t>(addba->status >> 8);
      frm += 2;
    }
    frm[0] = static_cast<uint8_t>(addba->parameters);
    frm[1] = static_cast<uint8_t>(addba->parameters >> 8);
    frm[2] = static_cast<uint8_t>(addba->timeout);
    frm[3] = static_cast<uint8_t>(addba->timeout >> 8);
    frm += 4;
    if(action == actionAddbaRequest) {
      frm[0] = static_cast<uint8_t>(addba->sequence);
      frm[1] = static_cast<uint8_t>(addba->sequence >> 8);
      frm += 2;
    }
    uint8_t* const packet = static_cast<uint8_t*>(m);
    const uint8_t* const buffer = reinterpret_cast<uint8_t*>(field<uint32_t*>(packet, 4)[1]);
    field<uint16_t>(packet, 0x14) = headerLength;
    field<uint16_t>(packet, 0x16) = static_cast<uint16_t>(frm - buffer - headerLength);
    control(m, 0) |= 0x400U;
    control(m, 1) &= 0xff8fffffU;
    control(m, 1) = (control(m, 1) & 0xfffffff0U) | 7U;
    const bool notStation = field<uint8_t*>(g_ic, 0x10) != vif;
    control(m, 0) &= ~1U;
    control(m, 6) = *macClock;
    control(m, 0) = (control(m, 0) & ~2U) | (notStation ? 2U : 0U);
    uint8_t* const node = field<uint8_t*>(vif, 0x90);
    const bool rated = field<uint16_t>(node, 0x1a) != 0U && (control(m, 0) & 0x80U) == 0U;
    field<uint32_t>(packet, 0x1c) = rated ? rc_get_trc_by_index(notStation ? 1 : 0) : 0U;
    field<uint8_t>(field<uint8_t*>(packet, 0x24), 8) = g_ic[0x7d];
    return ieee80211_mgmt_output(vif, m, subtypeAction);
  }

} // namespace

extern "C" {

void ieee80211_ht_attach(uint8_t* ic) {
  field<uint32_t>(ic, 0x540) = 0x04080000U;
  field<uint16_t>(ic, 0x546) = 28U;
  field<uint16_t>(ic, 0x544) = 0x110cU;
  field<uint16_t>(ic, 0x548) = 0U;
  ic[0x54a] = 1U;
  ic[0x54b] = 1U;
  (void)ieee80211_recv_action_register(categoryBlockAck, actionAddbaRequest, recvAddbaRequest);
  (void)ieee80211_send_action_register(categoryBlockAck, actionAddbaResponse, sendAddba);
}

void ieee80211_ht_node_init(uint8_t* vif) {
  if((field<uint32_t>(vif, 0x50) & 0x40U) != 0U) { ieee80211_ht_node_cleanup(vif); }
  const uint32_t flags = field<uint32_t>(vif, 0x50);
  for(uint32_t tid = 0U; tid < 4U; ++tid) {
    field<uint8_t*>(vif, 0x160U + 80U * tid) = vif;
    vif[0x166U + 80U * tid] = static_cast<uint8_t>(tid);
  }
  field<uint32_t>(vif, 0x50) = flags | 0xc40U;
}

void ieee80211_ht_node_cleanup(uint8_t* vif) {
  field<uint16_t>(vif, 0xd8) = 0U;
  field<uint32_t>(vif, 0x50) &= ~0x40U;
}

// Takes the peer's capability info and A-MPDU parameters; HT is not used with a TKIP pairwise
// cipher, unless the element is the vendor one.
void ieee80211_parse_htcap(uint8_t* vif, const uint8_t* ie) {
  if(ie[0] == elementVendor) {
    ie += 4;
    field<uint32_t>(vif, 0x50) |= 0x80U;
  } else if(g_ic[0x23e] != pairwiseTkip) {
    field<uint32_t>(vif, 0x50) |= 0x40U;
  }
  field<uint16_t>(vif, 0xd8) = static_cast<uint16_t>(ie[2] | (static_cast<uint32_t>(ie[3]) << 8U));
  vif[0xda] = ie[4];
}

// What the peer's HT elements leave of the radio's: SM power save, short GI, the channel width
// (written into the channel record, then followed), RIFS.
void ieee80211_ht_updateparams(uint8_t* vif, const uint8_t* htcap, const uint8_t* htinfo) {
  ieee80211_parse_htcap(vif, htcap);
  uint32_t flags = field<uint32_t>(vif, 0x50);
  const uint32_t cap = field<uint16_t>(vif, 0xd8);
  if((field<uint16_t>(g_ic, 0x544) & 0x0cU) != 0U) {
    const uint32_t powerSave = cap & 0x0cU;
    if(powerSave == 0U) {
      flags = (flags | 0x1000U) & ~0x2000U;
    } else if(powerSave == 4U) {
      flags |= 0x3000U;
    } else {
      flags &= ~0x3000U;
    }
    field<uint32_t>(vif, 0x50) = flags;
  }
  flags &= 0xfffe7fffU;
  field<uint32_t>(vif, 0x50) = flags;
  const uint32_t radio = field<uint32_t>(g_ic, 0x540);
  if((cap & capShortGi20) != 0U && (radio & 0x4000000U) != 0U) {
    flags |= 0x8000U;
    field<uint32_t>(vif, 0x50) = flags;
  }
  if((cap & capShortGi40) != 0U && (radio & 0x8000000U) != 0U) { field<uint32_t>(vif, 0x50) = flags | 0x10000U; }
  const uint8_t* const info = standardElement(htinfo);
  parseHtInfo(vif, info);
  const uint32_t capabilities = field<uint32_t>(g_ic, 0x540);
  uint32_t width = ((capabilities & 0x80000U) != 0U) ? 0x10000U : 0U;
  if((info[3] & 4U) != 0U && (capabilities & 0x1000000U) != 0U) {
    if(vif[0xdc] == 1U) {
      width = ht40Above;
    } else if(vif[0xdc] == 3U) {
      width = ht40Below;
    }
  }
  uint8_t* const channel = field<uint8_t*>(vif, 0xd4);
  field<uint32_t>(channel, 0) = (field<uint32_t>(channel, 0) & htChannelMask) | width;
  updateChannelWidth(vif, width);
  if((info[3] & 8U) != 0U && (field<uint32_t>(g_ic, 0x540) & 0x20000000U) != 0U) {
    field<uint32_t>(vif, 0x50) |= 0x4000U;
  } else {
    field<uint32_t>(vif, 0x50) &= ~0x4000U;
  }
}

// The MCS set in use: those of the peer's capabilities that the stream counts and enabled
// features allow, at most 127.
int ieee80211_setup_htrates(uint8_t* vif, const uint8_t* htcap, int /*flags*/) {
  const uint32_t streams = g_ic[0x1d9];
  const int32_t highestEqual = static_cast<int32_t>(8U * streams) - 1;
  int32_t highestUnequal = 0;
  if((field<uint32_t>(g_ic, 0x1d4) & 0x800000U) != 0U) {
    if(streams < 3U) {
      highestUnequal = 38;
    } else if(streams < 4U) {
      highestUnequal = 52;
    } else {
      highestUnequal = 76;
    }
  }
  memset(vif + 0xe0, 0, mcsTableSize);
  if(htcap == nullptr) { return 0; }
  const uint8_t* const ie = standardElement(htcap);
  for(int32_t i = 0; i < static_cast<int32_t>(mcsCount); ++i) {
    if(!bitOf(ie + 5, static_cast<uint32_t>(i))) { continue; }
    const uint8_t count = vif[0xe0];
    if(count == mcsCount) { return 0; }
    if(i < 32 && highestEqual < i) { continue; }
    if(i == 32 && (field<uint32_t>(g_ic, 0x1d4) & 0x1000000U) == 0U) { continue; }
    if(i > 32 && highestUnequal < i) { continue; }
    vif[0xe0] = static_cast<uint8_t>(count + 1U);
    vif[0xe1U + count] = static_cast<uint8_t>(i);
  }
  return 0;
}

// Marks basic the MCS in use that the peer's operation element lists as basic.
void ieee80211_setup_basic_htrates(uint8_t* vif, const uint8_t* htinfo) {
  const uint8_t* const ie = standardElement(htinfo);
  if(vif[0xe0] == 0U) { return; }
  for(uint32_t mcs = 0U; mcs < mcsCount; ++mcs) {
    if(!bitOf(ie + 8, mcs)) { continue; }
    for(uint32_t j = 0U; j < vif[0xe0]; ++j) {
      uint8_t& rate = vif[0xe1U + j];
      if((rate & 0x7fU) == mcs) { rate |= 0x80U; }
    }
  }
}

uint8_t* ieee80211_add_htcap(uint8_t* frm, uint8_t* vif) {
  frm[0] = elementHtCap;
  frm[1] = htCapLength;
  return addHtCapBody(frm + 2, vif);
}

// The pre-standard vendor form, OUI 00:90:4c type 51.
uint8_t* ieee80211_add_htcap_vendor(uint8_t* frm, uint8_t* vif) {
  frm[0] = elementVendor;
  frm[1] = htCapLength + 4U;
  frm[2] = 0x00;
  frm[3] = 0x90;
  frm[4] = 0x4c;
  frm[5] = 51;
  return addHtCapBody(frm + 6, vif);
}

uint8_t* ieee80211_add_htinfo(uint8_t* frm, uint8_t* vif) {
  frm[0] = elementHtInfo;
  frm[1] = htInfoLength;
  return addHtInfoBody(frm + 2, vif);
}

// The pre-standard vendor form, OUI 00:90:4c type 52.
uint8_t* ieee80211_add_htinfo_vendor(uint8_t* frm, uint8_t* vif) {
  frm[0] = elementVendor;
  frm[1] = htInfoLength + 4U;
  frm[2] = 0x00;
  frm[3] = 0x90;
  frm[4] = 0x4c;
  frm[5] = 52;
  return addHtInfoBody(frm + 6, vif);
}

} // extern "C"

#endif // ARDUINO_ARCH_ESP8266
