#include <cstring>
#include <memory>
#include <vector>

#include "BDDTest.h"
#include "esp8266PpFrameRules.hpp"

namespace {

  namespace Frame = Esp8266Pp::FrameRules;
  using Bytes = std::vector<uint8_t>;

  // A heap copy exactly as long as the bytes, so that AddressSanitizer catches a read past them.
  struct Buffer {
    explicit Buffer(const Bytes& bytes) :
      data(new uint8_t[bytes.size()]),
      size(bytes.size()) { memcpy(data.get(), bytes.data(), size); }
    const uint8_t* begin() const { return data.get(); }
    const uint8_t* end() const { return data.get() + size; }
    std::unique_ptr<uint8_t[]> data;
    size_t size;
  };

  // A beacon body: timestamp, interval and capability, then the elements.
  Bytes beacon(uint16_t interval, const Bytes& elements) {
    Bytes body(12, 0);
    body[8] = static_cast<uint8_t>(interval & 0xffU);
    body[9] = static_cast<uint8_t>(interval >> 8U);
    body.insert(body.end(), elements.begin(), elements.end());
    return body;
  }

}  // namespace

bool test_body_length() {
  IT("gives a frame's body length, and 0 for one too short to have a body");
  Bytes frame(32, 0);
  frame[0] = 0x80;
  IS_EQUAL(Frame::bodyLengthOf(frame.data(), 100U), 72U);
  IS_EQUAL(Frame::bodyLengthOf(frame.data(), 28U), 0U);
  IS_EQUAL(Frame::bodyLengthOf(frame.data(), 27U), 0U);
  IS_EQUAL(Frame::bodyLengthOf(frame.data(), 0U), 0U);
  frame[0] = 0x88;
  IS_EQUAL(Frame::headerLengthOf(frame.data()), 26U);
  frame[1] = 0x03;
  IS_EQUAL(Frame::headerLengthOf(frame.data()), 32U);
  IS_EQUAL(Frame::bodyLengthOf(frame.data(), 36U), 0U);
  END_IT
}

bool test_beacon() {
  IT("reads a beacon's interval in microseconds and its TIM");
  const Buffer body(beacon(100U, { 0, 2, 'w', 's', 5, 4, 1, 3, 0, 2, 3, 1, 6 }));
  Frame::Beacon found{};
  IS_TRUE(Frame::parseBeacon(body.begin(), body.end(), found));
  IS_EQUAL(found.interval, 102400U);
  IS_TRUE(found.tim == body.begin() + 16);
  const Buffer without(beacon(100U, { 0, 4, 'w', 'i', 'f', 'i' }));
  IS_TRUE(Frame::parseBeacon(without.begin(), without.end(), found));
  IS_TRUE(found.tim == nullptr);
  END_IT
}

bool test_beacon_unusable() {
  IT("takes no timing from a beacon that is cut short or names no interval");
  Frame::Beacon found{};
  const Buffer zero(beacon(0U, { 5, 4, 1, 3, 0, 2 }));
  IS_FALSE(Frame::parseBeacon(zero.begin(), zero.end(), found));
  const Buffer cut(beacon(100U, { 5, 4, 1, 3, 0 }));
  IS_FALSE(Frame::parseBeacon(cut.begin(), cut.end(), found));
  const Buffer fixed(Bytes(11, 1));
  IS_FALSE(Frame::parseBeacon(fixed.begin(), fixed.end(), found));
  END_IT
}

bool test_short_tim() {
  IT("does not take a TIM without its bitmap");
  Frame::Beacon found{};
  const Buffer body(beacon(100U, { 5, 3, 1, 3, 0 }));
  IS_TRUE(Frame::parseBeacon(body.begin(), body.end(), found));
  IS_TRUE(found.tim == nullptr);
  END_IT
}

bool test_holds_transmitter() {
  IT("tells a frame that ends before its transmitter address, FCS counted");
  IS_FALSE(Frame::holdsTransmitter(0U));
  IS_FALSE(Frame::holdsTransmitter(19U));
  IS_TRUE(Frame::holdsTransmitter(20U));
  END_IT
}

int main() {
  SUITE("FrameRules");
  test_body_length();
  test_beacon();
  test_beacon_unusable();
  test_short_tim();
  test_holds_transmitter();
  FINISH
}
