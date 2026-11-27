#pragma once
#include <cstddef>
#include <cstdint>

class Stream {
public:
  virtual ~Stream() = default;
  virtual int available() = 0;
  virtual int read() = 0;
  virtual size_t write(uint8_t value) = 0;
};
