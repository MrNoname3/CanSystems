#pragma once
// The other end of the wire: a broker behind OpenSSL's TLS, or somebody who only looks like it.
#include <stddef.h>
#include <stdint.h>
#include <deque>
#include <memory>
#include <string>
#include <vector>

namespace Link {

  /// @brief Who answers. Only the first two have a certificate the device may accept.
  enum class Identity : uint8_t { Broker,
                                  BrokerP384,
                                  OtherCa,
                                  OtherName,
                                  Expired,
                                  Early,
                                  SelfSigned,
                                  IssuedByLeaf,
                                  Count };

  struct PeerSetup {
    Identity identity = Identity::Broker;
    bool tls13 = true;
    uint8_t suite = 0U;                                             // Which of three comes first.
    uint8_t group = 0U;                                             // Which curves it takes; some make the client start over.
    uint16_t fragment = 0U;                                         // The longest record it sends; 0: as agreed.
    uint8_t connAck = 0U;
  };

  /// @brief Makes the certificates; `now` is the time they are judged at.
  void makeCertificates(int64_t now);
  /// @brief The certificate the device is given, as its configuration file has it.
  const std::string& trustAnchor();
  /// @brief Starts OpenSSL's random numbers over, so that an input runs the same every time.
  void seedPeer(uint32_t seed);

  class Peer {
  public:
    virtual ~Peer() = default;
    /// @brief Takes bytes off the wire and puts its own on it.
    virtual void receive(const uint8_t* data, size_t size) = 0;
    virtual void send(const std::string& topic, const std::string& payload) = 0;
    /// @brief Asks the device for new keys, or only changes its own.
    virtual void updateKeys(bool both) = 0;
    /// @brief Ends the session as TLS asks for it.
    virtual void close() = 0;
    [[nodiscard]] virtual bool isUp() const = 0;
    [[nodiscard]] virtual uint16_t suite() const = 0;

    std::deque<uint8_t> out;                                        // What it has put on the wire.
    std::vector<std::string> packets;                               // Every whole MQTT packet it has understood,
    bool malformed = false;                                         // and whether what came was ever something else.
    bool subscribed = false;
  };

  std::unique_ptr<Peer> makePeer(const PeerSetup& setup);

}  // namespace Link
