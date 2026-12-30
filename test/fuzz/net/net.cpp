// libFuzzer harness of the ESP8266's TCP/IP stack; scripts/fuzz_net.py builds and runs it.
//
// lwIP 2 is behind the core's own glue (lwip-git.c), interface 0 the station and 1 the soft AP with the
// core's DHCP server on it. An input is a setting and a list of steps: a frame, raw or well formed around
// the input's bytes, a call of the application, time, or an allocation that will fail. The next input
// starts from the same state: the memory between first.o and last.o is put back, and what is left on the
// heap is freed.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <new>
#include <vector>

extern "C" {
#include "lwip/init.h"
#include "lwip/pbuf.h"
#include "lwip/udp.h"
#include "lwip/priv/tcp_priv.h"
#include "lwip/dhcp.h"
#include "lwip/prot/dhcp.h"
#include "lwip/dns.h"
#include "lwip/igmp.h"
#include "lwip/etharp.h"
#include "lwip/netif.h"
#include "lwip/timeouts.h"
#include "lwip/inet_chksum.h"
#include "lwip/apps/sntp.h"
#include "lwip/napt.h"
#include "lwip-git.h"
#undef netif_sta
#undef netif_ap
}
#include "LwipDhcpServer.h"

extern "C" char netDataFirst, netDataLast, netBssFirst, netBssLast;

namespace {

  [[noreturn]] void die(const char* what) {
    (void)fprintf(stderr, "INVARIANT %s\n", what);
    abort();
  }

  constexpr uint32_t heapSize = 40'000U;
  constexpr uint16_t mss = 1460U, mtu = 1500U;

  // ---- the machine ----

  struct Allocation {
    void* block;
    uint32_t size;
  };

  uint32_t now, seed;
  uint32_t failAfter;                               // the allocation that fails, counted from here; 0 when none does
  uint32_t used;
  std::vector<Allocation>* heap;                    // not an object of its own: lwIP allocates before main()

  uint32_t anyNumber() {
    seed = seed * 1'664'525U + 1'013'904'223U;
    return seed ^ (seed >> 15U);
  }

  // Each is one of the PC's, of the size asked for, so that ASan sees one byte too many.
  void* take(size_t size) {
    if((failAfter > 0U) && (--failAfter == 0U)) { return nullptr; }
    if(used + size > heapSize) { return nullptr; }
    void* block = malloc(size != 0U ? size : 1U);
    if(block == nullptr) { abort(); }
    memset(block, 0xA5, size);
    if(heap == nullptr) { heap = new std::vector<Allocation>(); }
    heap->push_back({ block, static_cast<uint32_t>(size) });
    used += size;
    return block;
  }

  void* takeCleared(size_t size) {
    void* block = take(size);
    if(block != nullptr) { memset(block, 0, size); }
    return block;
  }

  void giveBack(void* block) {
    if(block == nullptr) { return; }
    for(size_t i = heap->size(); i-- > 0U;) {
      if((*heap)[i].block != block) { continue; }
      used -= (*heap)[i].size;
      (*heap)[i] = heap->back();
      heap->pop_back();
      free(block);
      return;
    }
    static volatile uint8_t touched;                // ASan tells what it was
    touched = *static_cast<volatile uint8_t*>(block);
    die("a pointer that no allocation gave is freed");
  }

  // ---- the input ----

  const uint8_t* in;
  size_t left;

  uint32_t next8() {
    if(left == 0U) { return 0U; }
    left--;
    return *in++;
  }

  uint32_t next16() {
    const uint32_t high = next8();
    return (high << 8U) | next8();
  }

  int32_t nextSigned() { return static_cast<int8_t>(next8()); }

  // A length and that many bytes; what a long one lacks repeats those there are.
  size_t bytes(uint8_t* to, size_t room) {
    size_t n = next8();
    if((n & 0x80U) != 0U) { n = (n & 0x7FU) * 12U; }
    if(n > room) { n = room; }
    const size_t have = (n < left) ? n : left;
    if(have != 0U) { memcpy(to, in, have); }
    for(size_t i = have; i < n; i++) { to[i] = (have != 0U) ? to[i % have] : static_cast<uint8_t>(i); }
    in += have;
    left -= have;
    return n;
  }

  // ---- frames ----

  constexpr uint8_t ownMac[2][6] = { { 2U, 0U, 0U, 0U, 0U, 1U }, { 2U, 0U, 0U, 0U, 0U, 2U } };
  constexpr uint8_t peerMac[6] = { 2U, 0U, 0U, 0U, 0U, 9U };
  constexpr uint32_t own[2] = { PP_HTONL(0x0A000005U), PP_HTONL(0xC0A80401U) };     // a station's, and the soft AP's
  constexpr uint32_t peer[2] = { PP_HTONL(0x0A000001U), PP_HTONL(0xC0A80403U) };
  constexpr uint32_t remote = PP_HTONL(0x08080808U);    // the DNS and the time server, behind the gateway
  constexpr uint32_t dnsServerPort = 53U;
  constexpr uint32_t everyone = 0xFFFFFFFFU, netmask = PP_HTONL(0xFFFFFF00U);

  uint8_t packet[3000];                             // what an IP packet carries
  uint16_t ipId;

  void put16(uint8_t* to, uint32_t value) {
    to[0] = static_cast<uint8_t>(value >> 8U);
    to[1] = static_cast<uint8_t>(value);
  }

  void put32(uint8_t* to, uint32_t value) {
    put16(to, value >> 16U);
    put16(to + 2, value);
  }

  void putAddress(uint8_t* to, uint32_t address) { memcpy(to, &address, sizeof(address)); }

  void putSum(uint8_t* to, uint16_t sum) { memcpy(to, &sum, sizeof(sum)); }

  void receive(uint32_t net, const uint8_t* frame, size_t size) {
    void* buffer = nullptr;
    void* data = nullptr;
    esp2glue_alloc_for_recv(size, &buffer, &data);
    if(buffer == nullptr) { return; }
    memcpy(data, frame, size);
    esp2glue_ethernet_input(static_cast<int32_t>(net), buffer);
  }

  struct IpShape {
    uint32_t piece = 0U;                            // the size of a fragment; 0 for one packet
    uint32_t optionWords = 0U;
    bool lastFirst = false;
  };

  void sendIp(uint32_t net, uint32_t from, uint32_t to, uint8_t protocol, size_t size, const IpShape& shape = {}) {
    const size_t header = 20U + shape.optionWords * 4U;
    size_t piece = (mtu - header) & ~static_cast<size_t>(7U);
    if((shape.piece != 0U) && (shape.piece < piece)) { piece = (shape.piece < 8U) ? 8U : (shape.piece & ~7U); }
    const size_t count = (size != 0U) ? (size + piece - 1U) / piece : 1U;
    ipId++;
    for(size_t k = 0U; k < count; k++) {
      static uint8_t frame[14U + mtu];
      const size_t at = (shape.lastFirst ? count - 1U - k : k) * piece;
      const size_t part = (piece < size - at) ? piece : size - at;
      memcpy(frame, ownMac[net], 6U);
      if(to == everyone) { memset(frame, 0xFF, 6U); }
      memcpy(frame + 6, peerMac, 6U);
      put16(frame + 12, 0x0800U);
      uint8_t* ip = frame + 14;
      memset(ip, 1, header);                        // options: no operation
      ip[0] = static_cast<uint8_t>(0x40U | (header / 4U));
      ip[1] = 0U;
      put16(ip + 2, header + part);
      put16(ip + 4, ipId);
      put16(ip + 6, (at / 8U) | ((at + part < size) ? 0x2000U : 0U));
      ip[8] = 64U;
      ip[9] = protocol;
      put16(ip + 10, 0U);
      putAddress(ip + 12, from);
      putAddress(ip + 16, to);
      putSum(ip + 10, inet_chksum(ip, static_cast<uint16_t>(header)));
      memcpy(ip + header, packet + at, part);
      receive(net, frame, 14U + header + part);
    }
  }

  uint16_t transportSum(uint32_t from, uint32_t to, uint8_t protocol, size_t size) {
    pbuf p = {};
    p.payload = packet;
    p.len = p.tot_len = static_cast<uint16_t>(size);
    const ip4_addr_t source = { from }, destination = { to };
    return inet_chksum_pseudo(&p, protocol, p.tot_len, &source, &destination);
  }

  struct Udp {
    uint32_t net, from, to, sourcePort, port;
  };

  // The data is at packet + 8. `how` can cut it in fragments, the last first.
  void sendUdp(const Udp& u, size_t size, uint32_t how) {
    put16(packet, u.sourcePort);
    put16(packet + 2, u.port);
    put16(packet + 4, size + 8U);
    put16(packet + 6, 0U);
    putSum(packet + 6, transportSum(u.from, u.to, IP_PROTO_UDP, size + 8U));
    sendIp(u.net, u.from, u.to, IP_PROTO_UDP, size + 8U, { ((how & 1U) != 0U) ? 8U + (how >> 1U) * 8U : 0U, 0U, (how & 0x40U) != 0U });
  }

  void sendTcp(uint32_t net, uint32_t from, uint32_t to, size_t size) {
    put16(packet + 16, 0U);
    putSum(packet + 16, transportSum(from, to, IP_PROTO_TCP, size));
    sendIp(net, from, to, IP_PROTO_TCP, size);
  }

  // An ARP answer: the station and the soft AP have a neighbour each.
  void sendArp(uint32_t net) {
    uint8_t frame[42] = {};
    memcpy(frame, ownMac[net], 6U);
    memcpy(frame + 6, peerMac, 6U);
    put16(frame + 12, 0x0806U);
    put16(frame + 14, 1U);
    put16(frame + 16, 0x0800U);
    frame[18] = 6U;
    frame[19] = 4U;
    put16(frame + 20, 2U);
    memcpy(frame + 22, peerMac, 6U);
    putAddress(frame + 28, peer[net]);
    memcpy(frame + 32, ownMac[net], 6U);
    putAddress(frame + 38, own[net]);
    receive(net, frame, sizeof(frame));
  }

  // ---- what goes out ----

  void* held[8];                                    // the driver keeps a frame until it is sent
  uint32_t heldCount;
  uint32_t dnsId, dnsPort, sntpPort;                // of the last request
  uint8_t asked[8];                                 // the transmit timestamp of the last request for the time
  bool answered;                                    // an answer with that has been sent, or lwIP is starting

  void sent() {
    for(uint32_t i = 0U; i < heldCount; i++) { esp2glue_pbuf_freed(held[i]); }
    heldCount = 0U;
  }

  void lookAtSent(const uint8_t* frame, size_t size) {
    constexpr size_t udpData = 14U + 20U + 8U, transmitTime = 40U;
    if((size < udpData + 4U) || (frame[12] != 8U) || (frame[13] != 0U) || (frame[23] != IP_PROTO_UDP)) { return; }
    const uint32_t from = static_cast<uint32_t>(frame[34] << 8U) | frame[35], to = static_cast<uint32_t>(frame[36] << 8U) | frame[37];
    if(to == dnsServerPort) {
      dnsId = static_cast<uint32_t>(frame[udpData] << 8U) | frame[udpData + 1U];
      dnsPort = from;
    }
    if((to == LWIP_IANA_PORT_SNTP) && (size >= udpData + transmitTime + sizeof(asked))) {
      sntpPort = from;
      memcpy(asked, frame + udpData + transmitTime, sizeof(asked));
      answered = false;
    }
  }

  // ---- the application's TCP: a byte the peer sends is a function of its place in the stream ----

  struct Connection {
    tcp_pcb* pcb;                                   // nullptr once lwIP or the application is done with it
    uint32_t start;                                 // the sequence number of the peer's first byte, when it is known
    uint32_t got;
    uint16_t mss;
    bool known;
  };

  enum class Manner : uint8_t { TAKE,
                                REFUSE,
                                ABORT,
                                HOLD };             // what the application does with data; HOLD does not open the window again

  Connection connections[3];
  Manner manner;
  bool accepts;

  uint8_t streamAt(uint32_t place) { return static_cast<uint8_t>(place * 7U + (place >> 8U) * 31U + 3U); }

  void forget(tcp_pcb* pcb) {
    tcp_arg(pcb, nullptr);
    tcp_recv(pcb, nullptr);
    tcp_err(pcb, nullptr);
  }

  void checkWindow(const tcp_pcb* pcb) {
    if(pcb->rcv_wnd > TCP_WND) { die("a receive window grew past TCP_WND"); }
  }

  err_t onReceived(void* argument, tcp_pcb* pcb, pbuf* data, err_t) {
    Connection* c = static_cast<Connection*>(argument);
    checkWindow(pcb);                               // here too: closing on a FIN may end the pcb before look() sees it
    if(data == nullptr) {                           // the peer has closed
      if(c != nullptr) { c->pcb = nullptr; }
      forget(pcb);
      if(tcp_close(pcb) == ERR_OK) { return ERR_OK; }
      tcp_abort(pcb);
      return ERR_ABRT;
    }
    // Not on a connection this side has closed: when one with refused data goes, lwIP tells nobody.
    if((manner == Manner::REFUSE) && ((pcb->state == ESTABLISHED) || (pcb->state == CLOSE_WAIT))) { return ERR_MEM; }
    if(manner == Manner::ABORT) {
      (void)pbuf_free(data);
      if(c != nullptr) { c->pcb = nullptr; }
      forget(pcb);
      tcp_abort(pcb);
      return ERR_ABRT;
    }
    uint32_t total = 0U;
    for(const pbuf* p = data; p != nullptr; p = p->next) {
      const uint8_t* payload = static_cast<const uint8_t*>(p->payload);
      for(uint32_t i = 0U; i < p->len; i++) {
        if((c != nullptr) && (payload[i] != streamAt(c->got + total + i))) { die("TCP hands over other data than the peer has sent"); }
      }
      total += p->len;
    }
    if(total != data->tot_len) { die("the lengths of a pbuf chain do not add up"); }
    if(c != nullptr) { c->got += total; }
    if(manner != Manner::HOLD) { tcp_recved(pcb, data->tot_len); }
    (void)pbuf_free(data);
    return ERR_OK;
  }

  void onError(void* argument, err_t) {             // the pcb is gone
    if(argument != nullptr) { static_cast<Connection*>(argument)->pcb = nullptr; }
  }

  err_t onConnected(void*, tcp_pcb*, err_t) { return ERR_OK; }

  void hold(Connection& c, tcp_pcb* pcb) {
    c = {};
    c.pcb = pcb;
    tcp_arg(pcb, &c);
    tcp_recv(pcb, onReceived);
    tcp_err(pcb, onError);
  }

  err_t onAccepted(void*, tcp_pcb* pcb, err_t error) {
    if((pcb == nullptr) || (error != ERR_OK)) { return ERR_VAL; }
    for(Connection& c : connections) {
      if(c.pcb != nullptr) { continue; }
      hold(c, pcb);
      return ERR_OK;
    }
    tcp_abort(pcb);
    return ERR_ABRT;
  }

  void listen() {
    tcp_pcb* pcb = tcp_new();
    if(pcb == nullptr) { return; }
    (void)tcp_bind(pcb, IP_ADDR_ANY, 80U);
    tcp_pcb* listening = tcp_listen(pcb);
    if(listening != nullptr) { tcp_accept(listening, onAccepted); }
  }

  void putTcpHeader(uint32_t sourcePort, uint32_t port, uint32_t sequence, uint32_t acknowledged, uint32_t headerSize, uint32_t flags, uint32_t window) {
    memset(packet, 0, 20U);
    put16(packet, sourcePort);
    put16(packet + 2, port);
    put32(packet + 4, sequence);
    put32(packet + 8, acknowledged);
    packet[12] = static_cast<uint8_t>((headerSize / 4U) << 4U);
    packet[13] = static_cast<uint8_t>(flags);
    put16(packet + 14, window);
  }

  // What the peer of `c` sends, more or less in turn; without a connection, a stranger's segment to the listening port.
  void anySegment(Connection& c) {
    static const uint8_t kinds[8] = { TCP_ACK, TCP_ACK | TCP_PSH, TCP_SYN | TCP_ACK, TCP_FIN | TCP_ACK, TCP_RST | TCP_ACK, TCP_SYN, TCP_ACK, TCP_ACK };
    const uint32_t kind = next8();
    uint32_t flags = ((kind & 0x80U) != 0U) ? (next8() & 0x3FU) : kinds[kind & 7U];
    int32_t shift = nextSigned();
    // cppcheck-suppress knownConditionTrueFalse ; it reads the int8_t as not negative
    if((shift > 64) || (shift < -64)) { shift *= 60; }
    const uint32_t window = next16();
    uint32_t size = next8();
    if((size & 0x80U) != 0U) { size = (size & 0x7FU) * 12U; }
    const uint32_t headerSize = 20U + ((kind >> 3U) & 3U) * 4U;
    uint32_t sequence = 0U, acknowledged = 0U, sourcePort = 0U, port = 80U, from = peer[0];
    if(c.pcb != nullptr) {
      const tcp_pcb* pcb = c.pcb;
      if(pcb->state == SYN_SENT) {
        const uint32_t initial = 0xFFFFFF00U;       // wraps soon
        c.start = initial + 1U;
        c.known = true;
        sequence = ((flags & TCP_SYN) != 0U) ? initial : c.start;
      } else {
        if(!c.known) { c.start = pcb->rcv_nxt; }
        c.known = true;
        sequence = pcb->rcv_nxt + static_cast<uint32_t>(shift);
      }
      acknowledged = ((kind & 0x20U) != 0U) ? pcb->lastack : pcb->snd_nxt;
      if((kind & 0x40U) != 0U) { acknowledged += static_cast<uint32_t>(nextSigned()); }
      sourcePort = pcb->remote_port;
      port = pcb->local_port;
      from = pcb->remote_ip.addr;
    } else {
      static uint32_t next = 0U;
      sourcePort = 5000U + (next++ & 7U);
      if((kind & 0x40U) == 0U) { flags = TCP_SYN; }
      sequence = next8() << 24U;
    }
    putTcpHeader(sourcePort, port, sequence, acknowledged, headerSize, flags, window);
    for(uint32_t i = 20U; i < headerSize; i++) { packet[i] = static_cast<uint8_t>(next8()); }
    if((headerSize > 20U) && ((packet[20] & 0x80U) != 0U)) { put16(packet + 20, 0x0204U); }   // an MSS option
    const uint32_t syn = ((flags & TCP_SYN) != 0U) ? 1U : 0U;
    if((syn != 0U) && ((kind & 0x10U) == 0U)) { size = 0U; }
    if(size > mtu - 20U - headerSize) { size = mtu - 20U - headerSize; }
    for(uint32_t i = 0U; i < size; i++) { packet[headerSize + i] = streamAt(sequence + syn + i - (c.known ? c.start : sequence)); }
    sendTcp(0U, from, own[0], headerSize + size);
  }

  void dataSegment(const Connection& c, uint32_t sequence, uint32_t size, uint32_t flags) {
    const tcp_pcb* pcb = c.pcb;
    if(pcb == nullptr) { return; }
    putTcpHeader(pcb->remote_port, pcb->local_port, sequence, pcb->snd_nxt, 20U, flags, 0x2000U);
    if(size > mss) { size = mss; }
    for(uint32_t i = 0U; i < size; i++) { packet[20U + i] = streamAt(sequence + i - c.start); }
    sendTcp(0U, pcb->remote_ip.addr, own[0], 20U + size);
  }

  void look() {
    for(const tcp_pcb* pcb = tcp_active_pcbs; pcb != nullptr; pcb = pcb->next) {
      checkWindow(pcb);
      if(pcb->snd_queuelen > 200U) { die("snd_queuelen underflowed"); }
      if((pcb->state == SYN_SENT) || (pcb->state == SYN_RCVD)) { continue; }
      uint32_t queued = 0U;
      for(const tcp_seg* segment = pcb->ooseq; segment != nullptr; segment = segment->next) { queued += segment->len; }
      if(queued > TCP_WND) { die("the out-of-order queue holds more than the window"); }
      for(Connection& c : connections) {
        if(c.pcb != pcb) { continue; }
        if((c.mss != 0U) && (c.mss != pcb->mss)) { die("the MSS changed after the handshake"); }
        c.mss = pcb->mss;
      }
    }
    for(const netif* n = netif_list; n != nullptr; n = n->next) {
      if(n->mtu != mtu) { die("the MTU of an interface changed"); }
    }
  }

  // The peer uses the window to its edge: segments near its end first, then all that is before them.
  void fillWindow(Connection& c) {
    if((c.pcb == nullptr) || (c.pcb->state != ESTABLISHED) || (c.pcb->refused_data != nullptr)) { return; }
    if(!c.known) { c.start = c.pcb->rcv_nxt; }
    c.known = true;
    const uint32_t how = next8(), first = c.pcb->rcv_nxt, window = c.pcb->rcv_wnd;
    const Manner before = manner;
    if((how & 1U) != 0U) { manner = Manner::HOLD; }
    for(uint32_t i = 0U; i < (how >> 6U); i++) {
      const uint32_t back = 1U + next8() * 4U, size = next8() * 6U;
      if(back < window) { dataSegment(c, first + window - back, size, TCP_ACK | (((how & 2U) != 0U) ? TCP_FIN : 0U)); }
      look();
    }
    const uint32_t step = ((how & 4U) != 0U) ? mss : 1U + next8() * 6U;
    for(uint32_t n = 0U; (n < 12U) && (c.pcb != nullptr) && (c.pcb->rcv_nxt - first < window); n++) {
      dataSegment(c, c.pcb->rcv_nxt, step, TCP_ACK | (((how & 8U) != 0U) ? TCP_FIN : 0U));
      look();
    }
    manner = before;
  }

  // ---- the steps ----

  DhcpServer* server;
  alignas(DhcpServer) uint8_t serverRoom[sizeof(DhcpServer)];

  constexpr size_t dhcpOptions = 240U;              // where they begin in a message

  // The fixed part of a message, the magic cookie and its type.
  size_t putDhcp(uint8_t* message, uint8_t operation, uint8_t type) {
    memset(message, 0, dhcpOptions);
    message[0] = operation;
    message[1] = 1U;
    message[2] = 6U;
    put32(message + 236, 0x63825363U);
    message[dhcpOptions] = DHCP_OPTION_MESSAGE_TYPE;
    message[dhcpOptions + 1U] = 1U;
    message[dhcpOptions + 2U] = type;
    return dhcpOptions + 3U;
  }

  void dhcpAnswer() {
    const uint32_t how = next8(), what = next8();
    uint8_t* message = packet + 8;
    size_t size = putDhcp(message, 2U, what & 7U);
    const dhcp* client = netif_dhcp_data(&netif_git[0]);
    put32(message + 4, (client != nullptr) ? client->xid : 0U);
    putAddress(message + 16, own[0]);
    memcpy(message + 28, ownMac[0], 6U);
    if((what & 8U) != 0U) {                         // what a lease needs: netmask, router, time, server
      static const uint8_t good[] = { 1U, 4U, 255U, 255U, 255U, 0U, 3U, 4U, 10U, 0U, 0U, 1U, 51U, 4U, 0U, 0U, 1U, 0U, 54U, 4U, 10U, 0U, 0U, 1U };
      memcpy(message + size, good, sizeof(good));
      size += sizeof(good);
    }
    if((what & 0x10U) != 0U) {                      // options in the server's name and the file's
      (void)bytes(message + 44, 64U);
      (void)bytes(message + 108, 128U);
    }
    size += bytes(message + size, 1200U);
    if((what & 0x20U) != 0U) { message[size++] = DHCP_OPTION_END; }
    sendUdp({ 0U, peer[0], ((what & 0x40U) != 0U) ? own[0] : everyone, 67U, 68U }, size, how);
  }

  void dhcpRequest() {
    const uint32_t how = next8(), what = next8();
    uint8_t* message = packet + 8;
    size_t size = putDhcp(message, 1U, what & 7U);
    memcpy(message + 28, peerMac, 6U);
    message[33] = (what >> 3U) & 7U;                // one of eight clients
    if((what & 0x40U) != 0U) { put32(message + 12, 0xC0A80400U | next8()); }
    size += bytes(message + size, 1400U);
    if((what & 0x80U) != 0U) { message[size++] = DHCP_OPTION_END; }
    sendUdp({ 1U, 0U, everyone, 68U, 67U }, size, how);
  }

  void dnsAnswer(bool repeatsQuestion) {
    const uint32_t how = next8();
    uint8_t* message = packet + 8;
    memset(message, 0, 12U);
    put16(message, dnsId);
    message[2] = 0x81U;
    message[3] = ((next8() & 0x0FU) != 0U) ? 0x83U : 0x80U;
    message[5] = 1U;
    message[7] = static_cast<uint8_t>(next8());        // answers
    size_t size = 12U;
    if(repeatsQuestion) {
      static const uint8_t question[] = "\4time\7example\3org\0\0\1\0";
      memcpy(message + size, question, sizeof(question));
      message[size + sizeof(question) - 1U] = 1U;
      size += sizeof(question);
    }
    size += bytes(message + size, 1000U);
    sendUdp({ 0U, remote, own[0], dnsServerPort, dnsPort }, size, how);
  }

  void timeAnswer(bool whole, uint32_t from) {
    const uint32_t how = next8();
    uint8_t* message = packet + 8;
    memset(message, 0, 48U);
    message[0] = 0x24U;                             // version 4, a server
    message[1] = 1U;
    size_t size = whole ? 40U : 0U;
    size += bytes(message + size, 100U);
    if((how & 0x80U) != 0U) { memcpy(message + 24, asked, sizeof(asked)); }
    if((size >= 48U) && (memcmp(message + 24, asked, sizeof(asked)) == 0)) { answered = true; }
    sendUdp({ 0U, from, own[0], LWIP_IANA_PORT_SNTP, sntpPort }, size, how);
  }

  // cppcheck-suppress constParameterCallback ; lwIP's type of callback
  void onResolved(const char*, const ip_addr_t*, void* argument) {
    if(argument != &dnsId) { die("a DNS callback has another argument"); }
  }

  void resolve(bool anyName) {
    static char name[140] = {};
    memcpy(name, "time.example.org", 17U);
    if(anyName) {
      const size_t size = bytes(reinterpret_cast<uint8_t*>(name), sizeof(name) - 1U);
      name[size] = '\0';
      for(size_t i = 0U; i < size; i++) {
        if(name[i] == '\0') { name[i] = '.'; }
      }
    }
    ip_addr_t address;
    if(name[0] != '\0') { (void)dns_gethostbyname(name, &address, onResolved, &dnsId); }
  }

  void icmp(uint32_t net) {
    const uint32_t how = next8();
    const size_t size = 4U + bytes(packet + 4, 1600U);
    put16(packet, next8() << 8U);
    put16(packet + 2, 0U);
    putSum(packet + 2, inet_chksum(packet, static_cast<uint16_t>(size)));
    sendIp(net, peer[net], own[net], IP_PROTO_ICMP, size,
           { ((how & 1U) != 0U) ? 8U + (how >> 1U) * 8U : 0U, (how >> 5U) & 3U, (how & 0x10U) != 0U });
  }

  void igmp(uint32_t net, bool all) {
    const size_t size = 4U + bytes(packet + 4, 40U);
    put16(packet, next16());
    put16(packet + 2, 0U);
    putSum(packet + 2, inet_chksum(packet, static_cast<uint16_t>(size)));
    sendIp(net, peer[net], all ? PP_HTONL(0xE0000001U) : PP_HTONL(0xE00000FBU), IP_PROTO_IGMP, size, { 0U, 1U, false });
  }

  void wait(uint32_t milliseconds) {
    now += milliseconds;
    sent();
    sys_check_timeouts();
  }

  void connect(Connection& c, uint32_t to) {
    if(c.pcb != nullptr) { return; }
    tcp_pcb* pcb = tcp_new();
    if(pcb == nullptr) { return; }
    hold(c, pcb);
    ip_addr_t address;
    ip_addr_set_ip4_u32(&address, to);
    if(tcp_connect(pcb, &address, 8883U, onConnected) != ERR_OK) {
      tcp_abort(pcb);
      c.pcb = nullptr;
    }
  }

  void write(const Connection& c) {
    static const uint8_t data[256U * 12U] = {};
    const uint16_t size = static_cast<uint16_t>(next8() * 12U);
    const uint32_t how = next8();
    if(c.pcb == nullptr) { return; }
    (void)tcp_write(c.pcb, data, size, static_cast<uint8_t>(how & (TCP_WRITE_FLAG_COPY | TCP_WRITE_FLAG_MORE)));
    if((how & 4U) != 0U) { (void)tcp_output(c.pcb); }
  }

  void close(Connection& c) {
    tcp_pcb* pcb = c.pcb;
    if(pcb == nullptr) { return; }
    c.pcb = nullptr;
    forget(pcb);
    if(((next8() & 1U) != 0U) || (tcp_close(pcb) != ERR_OK)) { tcp_abort(pcb); }
  }

  void takeHeldData(const Connection& c) {
    if((c.pcb == nullptr) || ((c.pcb->state != ESTABLISHED) && (c.pcb->state != CLOSE_WAIT))) { return; }
    const uint32_t closed = TCP_WND - c.pcb->rcv_wnd, some = next8() * 12U;
    tcp_recved(c.pcb, static_cast<uint16_t>((some < closed) ? some : closed));
  }

  void address(uint32_t net) {
    (void)esp2glue_netif_update(static_cast<int32_t>(net), own[net], netmask, peer[net], 6U, ownMac[net], mtu);
    sendArp(net);
  }

  void linkDownAndUp(uint32_t net, bool fixedAddress) {
    esp2glue_netif_set_up1down0(static_cast<int32_t>(net), 0);
    if(fixedAddress) {
      address(net);
    } else if(net == 0U) {
      (void)esp2glue_dhcp_start(0);
    }
  }

  // Through NAPT from a client of the soft AP, or to the port that is mapped to one.
  void forwardedTcp(uint32_t net) {
    const uint32_t sourcePort = next16(), flags = next8() & 0x3FU;
    putTcpHeader(sourcePort, (net != 0U) ? 80U : 8080U, 0U, 0U, 20U, flags, 0U);
    const size_t size = 20U + bytes(packet + 20, 1200U);
    sendTcp(net, (net != 0U) ? peer[1] : peer[0], (net != 0U) ? remote : own[0], size);
  }

  void step() {
    static uint8_t frame[14U + mtu];
    const uint32_t operation = next8(), net = operation >> 7U;
    const bool a = (operation & 0x20U) != 0U, b = (operation & 0x40U) != 0U;
    Connection& c = connections[(operation >> 5U) % 3U];
    switch(operation & 0x1FU) {
      case 0U: receive(net, frame, bytes(frame, sizeof(frame))); break;
      case 1U: {                                    // any IP packet or ARP message
        memcpy(frame, ownMac[net], 6U);
        if(a) { memset(frame, 0xFF, 6U); }
        memcpy(frame + 6, peerMac, 6U);
        put16(frame + 12, b ? 0x0806U : 0x0800U);
        receive(net, frame, 14U + bytes(frame + 14, mtu));
      } break;
      case 2U: {
        const uint32_t sourcePort = next16(), port = next16(), how = next8();
        const size_t size = bytes(packet + 8, 1600U);
        sendUdp({ net, a ? remote : peer[net], own[net], sourcePort, port }, size, how);
      } break;
      case 3U: dhcpAnswer(); break;
      case 4U: dhcpRequest(); break;
      case 5U: dnsAnswer(b); break;
      case 6U: timeAnswer(b, a ? peer[0] : remote); break;
      case 7U: resolve(b); break;
      case 8U: icmp(net); break;
      case 9U: igmp(net, a); break;
      case 10U: {
        const ip4_addr_t group = { PP_HTONL(0xE00000FBU + (next8() & 3U)) };
        (void)(a ? igmp_joingroup(IP4_ADDR_ANY4, &group) : igmp_leavegroup(IP4_ADDR_ANY4, &group));
      } break;
      case 11U: {
        const uint32_t time = next8();
        wait(((time & 0x80U) != 0U) ? (time & 0x7FU) * 500U : time * 4U);
      } break;
      case 12U:
        for(uint32_t i = next8(); i > 0U; i--) { wait(250U); }
        break;
      case 13U: connect(c, b ? remote : peer[0]); break;
      case 14U:
      case 15U:
      case 16U: anySegment(c); break;
      case 17U: write(c); break;
      case 18U: close(c); break;
      case 19U: manner = static_cast<Manner>(next8() & 3U); break;
      case 20U: failAfter = next8(); break;
      case 21U: linkDownAndUp(net, a); break;
      case 22U:
        if(c.pcb != nullptr) { (void)tcp_shutdown(c.pcb, 0, 1); }
        break;
      case 23U: takeHeldData(c); break;
      case 24U: sendArp(net); break;
      case 25U: {                                   // through NAPT
        const uint32_t how = next8(), sourcePort = next16();
        const size_t size = bytes(packet + 8, 1400U);
        sendUdp({ 1U, peer[1], remote, sourcePort, dnsServerPort }, size, how);
      } break;
      case 26U: forwardedTcp(net); break;
      case 27U:
        if((server != nullptr) && server->isRunning()) {
          server->end();
          (void)server->begin();
        }
        break;
      case 28U:
      case 29U: fillWindow(c); break;
      default: sent(); break;
    }
  }

  // ---- one input ----

  void start(uint32_t setting) {
    now = 1000U;
    failAfter = heldCount = dnsId = dnsPort = sntpPort = 0U;
    ipId = 0U;
    manner = Manner::TAKE;
    server = nullptr;
    memset(connections, 0, sizeof(connections));
    answered = true;                                // lwIP sets the clock itself as it starts
    esp2glue_lwip_init();
    answered = false;
    (void)esp2glue_netif_update(0, 0U, 0U, 0U, 6U, ownMac[0], mtu);
    (void)esp2glue_netif_update(1, own[1], netmask, own[1], 6U, ownMac[1], mtu);
    if((setting & 1U) != 0U) {
      (void)esp2glue_dhcp_start(0);
    } else {
      address(0U);
      esp2glue_netif_set_default(0);
    }
    if((setting & 2U) != 0U) {
      server = new(serverRoom) DhcpServer(&netif_git[1]);
      (void)server->begin();
      sendArp(1U);
    }
    if((setting & 4U) != 0U) {
      ip_addr_t name;
      ip_addr_set_ip4_u32(&name, remote);
      dns_setserver(0U, &name);
    }
    if((setting & 0x18U) == 0x18U) {
      (void)ip_napt_init(8U, 2U);
      (void)ip_napt_enable_no(1U, 1);
      if((setting & 0x20U) != 0U) { (void)ip_portmap_add(IP_PROTO_TCP, own[0], 8080U, peer[1], 80U); }
    }
    if((setting & 0x40U) != 0U) {
      static char name[] = "time.example.org";
      sntp_setservername(0U, name);
      sntp_init();
    }
    if((setting & 0x80U) != 0U) { listen(); }
  }

  // Past the redzones ASan keeps between the globals, which a memcpy() would trip on.
  // cppcheck-suppress constParameterPointer ; the assembly writes through it
  __attribute__((no_sanitize("address", "undefined"), optnone)) void copyWords(void* to, const void* from, size_t size) {
    size_t words = size / sizeof(uint32_t);
    asm volatile("rep movsl" : "+D"(to), "+S"(from), "+c"(words) : : "memory");
  }

  struct Region {
    char* first;
    size_t size;
    std::vector<uint32_t> saved;
    Region(char* from, const char* to) :
      first(from),
      size(static_cast<size_t>(to - from)),
      saved(size / sizeof(uint32_t)) {
      copyWords(saved.data(), first, size);
    }
    void putBack() { copyWords(first, saved.data(), size); }
  };

}  // namespace

// ---- what lwIP and the glue call ----

extern "C" {

unsigned long millis() { return now; }
unsigned long os_random() { return anyNumber(); }

int net_settimeofday() {
  if(!answered) { die("the clock is set by something else than the answer to a request"); }
  return 0;
}

void* pvPortMalloc(size_t size, const char*, int) { return take(size); }
void* pvPortZalloc(size_t size, const char*, int) { return takeCleared(size); }
void* pvPortCalloc(size_t count, size_t size, const char*, int) { return takeCleared(count * size); }
void vPortFree(void* block, const char*, int) { giveBack(block); }
void* net_calloc(size_t count, size_t size) { return takeCleared(count * size); }
void net_free(void* block) { giveBack(block); }

// cppcheck-suppress constParameterPointer ; the glue's signature
err_glue_t glue2esp_linkoutput(int, void* reference, void* data, size_t size) {
  if((size < 14U) || (size > 14U + mtu)) { die("a frame of an impossible size goes out"); }
  // cppcheck-suppress variableScope ; written so that the loop stays
  static volatile uint8_t read;                     // every byte of it is there
  const uint8_t* frame = static_cast<const uint8_t*>(data);
  for(size_t i = 0U; i < size; i++) { read = frame[i]; }
  lookAtSent(frame, size);
  if(heldCount == sizeof(held) / sizeof(held[0])) { return GLUE_ERR_MEM; }
  held[heldCount++] = reference;
  return GLUE_ERR_OK;
}

const char* wifi_station_get_hostname() { return "a-device-name"; }
uint8 wifi_get_opmode() { return 3U; }
void wifi_softap_set_station_info(uint8_t*, struct ipv4_addr*) {}
bool wifi_get_ip_info(uint8, struct ip_info*) { return true; }
void dhcps_start(struct ip_info*) {}
void glue2esp_ifupdown(int, uint32_t, uint32_t, uint32_t) {}
void espconn_init() {}
int ppp_init() { return 0; }
void ets_bzero(void* to, size_t size) { memset(to, 0, size); }
int ets_memcmp(const void* a, const void* b, size_t size) { return memcmp(a, b, size); }
void* ets_memset(void* to, int value, size_t size) { return memset(to, value, size); }
void* ets_memcpy(void* to, const void* from, size_t size) { return memcpy(to, from, size); }
void ets_intr_lock() {}
void ets_intr_unlock() {}
void (*phy_capture)(int, const char*, size_t, int, int);

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  static Region initialised(&netDataFirst, &netDataLast), zeroed(&netBssFirst, &netBssLast);
  static const bool verbose = getenv("VERBOSE") != nullptr;
  in = data;
  left = size;
  const uint32_t setting = next8();
  seed = next8() * 77'773U + 5U;
  start(setting);
  for(uint32_t steps = 0U; (left > 0U) && (steps < 60U); steps++) {
    if(verbose) { (void)fprintf(stderr, "step %u: %u, %zu bytes left, %u of the heap in use\n", steps, *in & 0x1FU, left, used); }
    step();
    look();
  }
  for(const Allocation& block : *heap) { free(block.block); }
  heap->clear();
  used = 0U;
  initialised.putBack();
  zeroed.putBack();
  return 0;
}
}
