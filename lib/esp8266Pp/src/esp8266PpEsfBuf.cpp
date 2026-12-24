#ifdef ARDUINO_ARCH_ESP8266

// The SDK's libpp esf_buf.o, in source: the frame buffers the MAC hands to its DMA. A buffer is a
// 40-byte header with a DMA descriptor and a 32-byte control block; its type says where it comes
// from. Type 1 wraps an outgoing pbuf and goes back to its pool as type 1 or 2; types 5, 7 and 8
// come from fixed pools; types 4 and 6 are allocated whole from the heap, with the payload length
// asked for, and freed on recycle. The control block's type bit lets a later recycle tell the
// heap types apart.
#ifndef NONOSDK22x_190703
#error "esp8266PpEsfBuf replaces an object of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include <pgmspace.h>
#include <stddef.h>
#include <stdint.h>

extern "C" {
#include <ets_sys.h>

// The MAC's DMA descriptor: size and flags, the buffer, the next descriptor.
struct DmaDescriptor {
  uint32_t control;
  uint8_t* buffer;
  DmaDescriptor* next;
};

struct EsfBuf {
  void* pbuf;
  DmaDescriptor* first;
  DmaDescriptor* last;
  uint16_t descriptors;
  uint16_t reserved;
  uint8_t* data;
  uint16_t reserved2;
  uint16_t length;
  uint8_t reserved3[8];
  EsfBuf* next;
  uint32_t* control;
};

extern uint8_t wDevCtrl[];

void* ets_memset(void* destination, int value, size_t length);
void* pvPortMalloc(size_t size, const char* file, int line);
void* pvPortZalloc(size_t size, const char* file, int line);
void vPortFree(void* pointer, const char* file, int line);

void* esf_buf_alloc(void* pbuf, uint32_t type, uint32_t length);
void esf_buf_recycle(void* buffer, uint32_t type);
void esf_buf_setup();
void* esf_rx_buf_alloc(uint32_t type);
}

namespace {

  constexpr size_t txBuffers = 8U;
  constexpr size_t smallBuffers = 8U;
  constexpr size_t bareBuffers = 4U;
  constexpr size_t rxBuffers = 7U;
  constexpr size_t smallLength = 64U;
  constexpr size_t controlWords = 8U;
  constexpr size_t rxControlWords = 3U;
  constexpr uint32_t pbufHeadroom = 36U;
  constexpr uint32_t descriptorSizeMask = 0xfffU;
  constexpr uint32_t wDevTxDescriptors = 40U;

  enum : uint32_t { typeTx = 1U,
                    typeTxAlternate = 2U,
                    typeHeap = 4U,
                    typeSmall = 5U,
                    typeHeapAlternate = 6U,
                    typeBare = 7U,
                    typeRx = 8U };

  // The control block's bit for each type a buffer was allocated as.
  constexpr uint32_t controlTx = 1U << 19U;
  constexpr uint32_t controlHeap = 1U << 20U;
  constexpr uint32_t controlSmall = 1U << 21U;
  constexpr uint32_t controlBare = 1U << 27U;
  constexpr uint32_t controlHeapAlternate = 1U << 30U;

  struct SmallFrame {
    DmaDescriptor descriptor;
    uint8_t data[smallLength];
  };

  alignas(4) const char sourceFile[] PROGMEM = "esf_buf.c";

  EsfBuf* txFree;
  EsfBuf* smallFree;
  EsfBuf* bareFree;
  EsfBuf* rxFree;

  EsfBuf buffers[txBuffers + smallBuffers + bareBuffers + rxBuffers];
  SmallFrame smallFrames[smallBuffers];
  uint32_t controls[txBuffers + smallBuffers + bareBuffers][controlWords];
  uint32_t rxControls[rxBuffers][rxControlWords];

  inline __attribute__((always_inline)) EsfBuf* take(EsfBuf*& list) {
    ets_intr_lock();
    EsfBuf* const buffer = list;
    if(buffer != nullptr) {
      list = buffer->next;
      buffer->next = nullptr;
    }
    ets_intr_unlock();
    return buffer;
  }

  void put(EsfBuf*& list, EsfBuf* buffer, size_t controlLength) {
    ets_memset(buffer->control, 0, controlLength);
    ets_intr_lock();
    buffer->next = list;
    list = buffer;
    ets_intr_unlock();
  }

  // A buffer with its descriptor, control block and payload of length bytes from the heap; the
  // lines name the SDK's own allocation sites for the heap's diagnostics.
  EsfBuf* allocHeap(uint32_t length, uint32_t bit, bool zeroControl, const int (&lines)[4]) {
    EsfBuf* const buffer = static_cast<EsfBuf*>(pvPortMalloc(sizeof(EsfBuf), sourceFile, lines[0]));
    if(buffer == nullptr) { return nullptr; }
    DmaDescriptor* const descriptor = static_cast<DmaDescriptor*>(pvPortMalloc(sizeof(DmaDescriptor), sourceFile, lines[1]));
    buffer->first = descriptor;
    buffer->last = descriptor;
    buffer->descriptors = 1U;
    const size_t controlLength = controlWords * sizeof(uint32_t);
    buffer->control = static_cast<uint32_t*>(zeroControl ? pvPortZalloc(controlLength, sourceFile, lines[2]) : pvPortMalloc(controlLength, sourceFile, lines[2]));
    ets_memset(buffer->control, 0, controlLength);
    buffer->control[0] |= bit;
    buffer->data = static_cast<uint8_t*>(pvPortMalloc(length, sourceFile, lines[3]));
    descriptor->buffer = buffer->data;
    return buffer;
  }

  void freeHeap(EsfBuf* buffer, const int (&lines)[4]) {
    vPortFree(buffer->first, sourceFile, lines[0]);
    vPortFree(buffer->control, sourceFile, lines[1]);
    vPortFree(buffer->data, sourceFile, lines[2]);
    vPortFree(buffer, sourceFile, lines[3]);
  }

  // A pooled buffer for pbuf, pointing its descriptor at the pbuf's payload. A pbuf whose flag at
  // byte 12 is clear takes the buffer as its own.
  EsfBuf* allocTx(uint8_t* pbuf) {
    EsfBuf* const buffer = take(txFree);
    if(buffer == nullptr) { return nullptr; }
    ets_memset(buffer->control, 0, controlWords * sizeof(uint32_t));
    buffer->pbuf = pbuf;
    uint8_t* const payload = *reinterpret_cast<uint8_t**>(pbuf + 4);
    if(pbuf[12] == 0U) { *reinterpret_cast<EsfBuf**>(pbuf + 16) = buffer; }
    buffer->first->buffer = payload;
    buffer->length = *reinterpret_cast<uint16_t*>(pbuf + 10);
    buffer->data = payload - pbufHeadroom;
    buffer->control[0] |= controlTx;
    return buffer;
  }

}  // namespace

extern "C" {

void* esf_buf_alloc(void* pbuf, uint32_t type, uint32_t length) {
  static const int heapLines[4] = { 0x16b, 0x16d, 0x170, 0x173 };
  static const int alternateLines[4] = { 0x193, 0x196, 0x199, 0x19c };
  if(type == typeTx && pbuf != nullptr) { return allocTx(static_cast<uint8_t*>(pbuf)); }
  switch(type) {
    case typeHeap:
      return allocHeap(length, controlHeap, true, heapLines);
    case typeSmall: {
      EsfBuf* const buffer = take(smallFree);
      if(buffer == nullptr) { return nullptr; }
      ets_memset(buffer->control, 0, controlWords * sizeof(uint32_t));
      buffer->first->buffer = buffer->data;
      buffer->control[0] |= controlSmall;
      return buffer;
    }
    case typeHeapAlternate:
      return allocHeap(length, controlHeapAlternate, false, alternateLines);
    case typeBare: {
      EsfBuf* const buffer = take(bareFree);
      if(buffer == nullptr) { return nullptr; }
      buffer->control[0] |= controlBare;
      return buffer;
    }
    default:
      return nullptr;
  }
}

void esf_buf_recycle(void* buffer, uint32_t type) {
  static const int heapLines[4] = { 0x1d1, 0x1d3, 0x1d4, 0x1d5 };
  static const int alternateLines[4] = { 0x1e6, 0x1e8, 0x1e9, 0x1ea };
  EsfBuf* const frame = static_cast<EsfBuf*>(buffer);
  switch(type) {
    case typeTx:
    case typeTxAlternate:
      put(txFree, frame, controlWords * sizeof(uint32_t));
      break;
    case typeHeap:
      freeHeap(frame, heapLines);
      break;
    case typeSmall:
      put(smallFree, frame, controlWords * sizeof(uint32_t));
      break;
    case typeHeapAlternate:
      freeHeap(frame, alternateLines);
      break;
    case typeBare:
      put(bareFree, frame, controlWords * sizeof(uint32_t));
      break;
    case typeRx:
      put(rxFree, frame, rxControlWords * sizeof(uint32_t));
      break;
    default:
      break;
  }
}

// Fills the pools. The transmit buffers take the descriptors wdev keeps for them, the small ones
// a descriptor with 64 bytes of their own.
void esf_buf_setup() {
  EsfBuf* buffer = buffers;
  uint32_t (*control)[controlWords] = controls;
  DmaDescriptor* const txDescriptors = *reinterpret_cast<DmaDescriptor**>(wDevCtrl + wDevTxDescriptors);
  for(size_t i = txBuffers; i > 0U; --i, ++buffer, ++control) {
    buffer->descriptors = 1U;
    buffer->control = *control;
    buffer->data = txDescriptors->buffer;
    buffer->first = &txDescriptors[i - 1U];
    buffer->last = &txDescriptors[i - 1U];
    esf_buf_recycle(buffer, typeTx);
  }
  for(SmallFrame& frame : smallFrames) {
    volatile uint32_t* const size = &frame.descriptor.control;
    *size = (*size & ~descriptorSizeMask) | smallLength;
    buffer->first = &frame.descriptor;
    buffer->last = &frame.descriptor;
    buffer->control = *control;
    buffer->descriptors = 1U;
    buffer->data = frame.data;
    esf_buf_recycle(buffer, typeSmall);
    ++buffer;
    ++control;
  }
  for(size_t i = 0U; i < bareBuffers; ++i, ++buffer, ++control) {
    buffer->control = *control;
    esf_buf_recycle(buffer, typeBare);
  }
  for(uint32_t (&rxControl)[rxControlWords] : rxControls) {
    buffer->control = rxControl;
    esf_buf_recycle(buffer, typeRx);
    ++buffer;
  }
}

void* IRAM_ATTR esf_rx_buf_alloc(uint32_t type) {
  if(type != typeRx) { return nullptr; }
  return take(rxFree);
}

}  // extern "C"

#endif  // ARDUINO_ARCH_ESP8266
