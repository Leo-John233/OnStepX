#pragma once

#include <cstdint>
#include <cstddef>
#include <deque>
#include <vector>

#define constrain(x, lo, hi) ((x) < (lo) ? (lo) : ((x) > (hi) ? (hi) : (x)))
long map(long x, long inMin, long inMax, long outMin, long outMax);
unsigned long millis();
unsigned long micros();
void yield();

// 模拟串口只在完整读请求发送后投递回显和回复
class HardwareSerial {
  public:
    std::deque<uint8_t> input;
    std::vector<uint8_t> request, response;
    bool echo = false;
    bool autoReply = false, dropAllReplies = false;
    int echoCorruptIndex = -1, echoPrefixLength = -1, failWriteAt = -1;
    int gconfReads = 0, dropGconfRead = -1, dropGconfFrom = -1;
    unsigned writes = 0;
    void begin(long) {}
    int available() { return static_cast<int>(input.size()); }
    int read();
    size_t write(uint8_t value);
    void flush() {}
};
