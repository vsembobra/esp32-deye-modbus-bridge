#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>

namespace modbus_tcp {

constexpr std::size_t kMaxAduSize = 260;

enum class Status { NeedMore, Complete, Invalid };

class FrameBuffer {
 public:
  Status append(std::uint8_t byte);
  const std::uint8_t* data() const { return data_; }
  std::size_t size() const { return size_; }
  void clear();

 private:
  std::uint8_t data_[kMaxAduSize];
  std::size_t size_ = 0;
  std::size_t frameSize_ = 0;
  Status status_ = Status::NeedMore;
};

// Request and response include the RTU CRC. The callback replaces responseLength
// (initially the buffer capacity) with the length read from the bus. It returns
// zero for a completed exchange, or a Modbus exception code.
using Exchange = std::function<std::uint8_t(const std::uint8_t*, std::size_t,
                                            std::uint8_t*, std::size_t&)>;

// response has capacity for kMaxAduSize bytes. Returns zero for malformed MBAP.
std::size_t reply(const std::uint8_t* adu, std::size_t length, std::uint8_t* response,
                  const Exchange& exchange);

}  // namespace modbus_tcp
