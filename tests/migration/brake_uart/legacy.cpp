#include <cassert>
#include <cstdint>
#include <cstring>
#include <cstdio>

// 测试只注入传输状态 实际状态读取使用仓库库代码
#define ESP32
#define private public
#include "../../../libraries/TMC2209/src/TMC2209.h"
#undef private

static uint64_t timeUs = 100000;
unsigned long millis() { return static_cast<uint32_t>(timeUs / 1000); }
unsigned long micros() { return static_cast<uint32_t>(++timeUs); }
void yield() {}
long map(long x, long a, long b, long c, long d) { return (x-a)*(d-c)/(b-a)+c; }
static std::vector<uint8_t> frame(uint32_t raw, uint8_t reg = 0x6F);

int HardwareSerial::read() {
  ++reads;
  lastReadAt = timeUs;
  if (input.empty()) return continuousNoise ? 0xA5 : -1;
  int result = input.front();
  input.pop_front();
  return result;
}

size_t HardwareSerial::write(uint8_t value) {
  if (failWriteAt == static_cast<int>(request.size())) return 0;
  if (request.empty()) sendStarts.push_back(timeUs);
  request.push_back(value);
  const size_t needed = request.size() >= 3 && (request[2] & 0x80) ? 8 : 4;
  if (request.size() == needed) {
    ++writes;
    sendEnds.push_back(timeUs);
    sendAddresses.push_back(request[1]);
    sendRegisters.push_back(request[2]);
    if (needed == 8) ++writeFrames;
    if (echo) {
      const bool shortWrite = needed == 8 && (writeFrames == shortWriteFrame ||
                              (shortWriteFrom >= 0 && writeFrames >= shortWriteFrom));
      const size_t count = shortWrite ? 3 : echoPrefixLength < 0 ? request.size() : static_cast<size_t>(echoPrefixLength);
      for (size_t i = 0; i < count && i < request.size(); ++i)
        input.push_back(request[i] ^ (static_cast<int>(i) == echoCorruptIndex ? 1 : 0));
    }
    if (autoReply && needed == 4) {
      const uint8_t reg = request[2];
      if (reg == 0) ++gconfReads;
      const bool dropGconf = reg == 0 && (gconfReads == dropGconfRead ||
                              (dropGconfFrom >= 0 && gconfReads >= dropGconfFrom));
      if (!dropAllReplies && !dropGconf) {
        const std::vector<uint8_t> answer = frame(reg == 0 ? 0x40 : 0x80000001UL, reg);
        for (uint8_t ch : answer) input.push_back(ch);
      }
    } else if (!autoReply) {
      for (uint8_t ch : response) input.push_back(ch);
    }
    request.clear();
  }
  return 1;
}

static uint8_t crc(const std::vector<uint8_t>& data) {
  uint8_t value = 0;
  for (uint8_t byte : data) {
    for (int bit = 0; bit < 8; ++bit) {
      value = ((value >> 7) ^ (byte & 1)) ? (value << 1) ^ 0x07 : value << 1;
      byte >>= 1;
    }
  }
  return value;
}

static std::vector<uint8_t> frame(uint32_t raw, uint8_t reg) {
  std::vector<uint8_t> result = {0x05, 0xFF, reg, uint8_t(raw >> 24),
    uint8_t(raw >> 16), uint8_t(raw >> 8), uint8_t(raw)};
  result.push_back(crc(result));
  return result;
}

static uint32_t statusRaw(const TMC2209Stepper::Status& status) {
  static_assert(sizeof(status) == sizeof(uint32_t), "status size");
  uint32_t result;
  std::memcpy(&result, &status, sizeof(result));
  return result;
}

static void configure(TMC2209Stepper& driver, HardwareSerial& serial, bool echo) {
  driver.serial_ptr_ = &serial;
  driver.blocking_ = false;
  driver.tx_only_ = false;
  driver.no_echo = !echo;
  driver.serial_baud_rate_ = 115200;
  driver.serial_address_ = 2;
  serial.echo = echo;
}

static void validSamples(bool echo) {
  TMC2209Stepper driver;
  HardwareSerial serial;
  configure(driver, serial, echo);
  for (int bit = 0; bit < 32; ++bit) {
    uint32_t raw = uint32_t(1) << bit;
    serial.response = frame(raw);
    TMC2209Stepper::Status result = {};
    assert(driver.getStatus(result));
    assert(statusRaw(result) == raw);
  }
  for (uint32_t raw : {0U, 0xFFFFFFFFU}) {
    serial.response = frame(raw);
    TMC2209Stepper::Status result = {};
    assert(driver.getStatus(result) && statusRaw(result) == raw);
  }
  // 首次无回显读取无需先用写指令探测
  if (!echo) {
    driver.no_echo = false;
    serial.response = frame(0x80000001UL);
    TMC2209Stepper::Status result = {};
    assert(driver.getStatus(result));
    assert(statusRaw(result) == 0x80000001UL);
  }
}

#ifndef BRAKE_UART_BACKEND_TEST
static void sharedPorts() {
  HardwareSerial shared, other;
  shared.autoReply = other.autoReply = true;
  TMC2209Stepper first, second, separate;
  first.setup(shared, 9600, 0, 39, 17);
  second.setup(shared, 9600, 1, 39, 17);
  separate.setup(other, 9600, 0, 33, 32);
  assert(shared.begins == 1 && other.begins == 1);
  assert(!first.debugBlocking() && !second.debugBlocking() && !separate.debugBlocking());

  TMC2209Stepper::Status status = {};
  timeUs += 50000;
  assert(first.getStatus(status));
  assert(shared.sendAddresses.back() == 0);
  const uint64_t readEnd = shared.lastReadAt;
  assert(second.getStatus(status));
  assert(shared.sendAddresses.back() == 1);
  assert(shared.sendStarts.back() - readEnd >= 3300);
  const uint64_t secondReadEnd = shared.lastReadAt;
  first.write(TMC2209Stepper::ADDRESS_GCONF, 0x40);
  assert(shared.sendStarts.back() - secondReadEnd >= 3300);
  const uint64_t writeEnd = shared.sendEnds.back();
  assert(second.getStatus(status));
  assert(shared.sendStarts.back() - writeEnd >= 1600);

  timeUs += 50000;
  assert(first.getStatus(status));
  const uint64_t independentEnd = shared.lastReadAt;
  assert(separate.getStatus(status));
  assert(other.sendStarts.back() - independentEnd < 1600);

  // 两轴共享间隔在微秒与毫秒计数回卷时仍然生效
  for (uint64_t wrap : {1ULL << 32, (1ULL << 32) * 1000ULL}) {
    timeUs = wrap - 2000;
    assert(first.getStatus(status));
    const uint64_t previousEnd = shared.lastReadAt;
    assert(second.getStatus(status));
    assert(shared.sendStarts.back() - previousEnd >= 3300);
  }
}

static void echoRecovery() {
  TMC2209Stepper driver;
  HardwareSerial serial;
  configure(driver, serial, false);
  driver.serial_baud_rate_ = 460800;
  for (int length : {0, 1, 3, 7}) {
    driver.no_echo = false;
    serial.echo = true;
    serial.echoPrefixLength = length;
    serial.response.clear();
    const uint64_t start = timeUs;
    const unsigned before = serial.writes;
    driver.write(TMC2209Stepper::ADDRESS_GCONF, 0x40);
    assert(timeUs - start < 7000 && serial.writes == before + 1);
    assert(!driver.blocking_ && !driver.tx_only_);
    serial.echo = false;
    serial.echoPrefixLength = -1;
    serial.response = frame(0x80000001UL);
    TMC2209Stepper::Status status = {};
    assert(driver.getStatus(status) && statusRaw(status) == 0x80000001UL);
    serial.response.clear();
    const unsigned beforeRetry = serial.writes;
    driver.write(TMC2209Stepper::ADDRESS_GCONF, 0x40);
    assert(serial.writes == beforeRetry + 1 && !driver.blocking_);
  }
}

static void continuousNoise() {
  TMC2209Stepper driver;
  HardwareSerial serial;
  configure(driver, serial, false);
  driver.serial_baud_rate_ = 460800;
  serial.continuousNoise = true;
  TMC2209Stepper::Status status = {};
  const unsigned initialReads = serial.reads, initialWrites = serial.writes;
  const size_t initialStarts = serial.sendStarts.size();
  uint64_t start = timeUs;
  assert(!driver.getStatus(status));
  assert(timeUs - start < 10000 && serial.reads - initialReads <= 64 &&
         serial.writes == initialWrites && serial.sendStarts.size() == initialStarts);
  start = timeUs;
  const unsigned beforeWriteReads = serial.reads;
  driver.write(TMC2209Stepper::ADDRESS_GCONF, 0x40);
  assert(timeUs - start < 10000 && serial.reads - beforeWriteReads <= 64);
  assert(serial.writes == initialWrites && serial.sendStarts.size() == initialStarts && !driver.blocking_);
  serial.continuousNoise = false;
  serial.response = frame(0x80000001UL);
  assert(driver.getStatus(status) && statusRaw(status) == 0x80000001UL);
  serial.response.clear();
  driver.write(TMC2209Stepper::ADDRESS_GCONF, 0x40);
  assert(serial.writes == initialWrites + 2 && !driver.blocking_);
}

static void slidingFrames() {
  TMC2209Stepper driver;
  HardwareSerial serial;
  configure(driver, serial, false);
  TMC2209Stepper::Status status = {};
  const std::vector<uint8_t> good = frame(0x80000001UL);

  // 杂音 错寄存器及坏 CRC 帧后仍须找到匹配的合法回复
  serial.response = {0xA5, 0x05, 0x02, 0x6F, 0x7F};
  std::vector<uint8_t> wrongRegister = frame(0x12345678UL, 0x00);
  serial.response.insert(serial.response.end(), wrongRegister.begin(), wrongRegister.end());
  std::vector<uint8_t> bad = frame(0x87654321UL);
  bad.back() ^= 1;
  serial.response.insert(serial.response.end(), bad.begin(), bad.end());
  serial.response.insert(serial.response.end(), good.begin(), good.end());
  serial.response.insert(serial.response.end(), {0xCC, 0x55, 0x05});
  assert(driver.getStatus(status) && statusRaw(status) == 0x80000001UL);

  // 上次尾噪不能污染下一次新鲜采样
  serial.response = frame(0x40000000UL);
  assert(driver.getStatus(status) && statusRaw(status) == 0x40000000UL);

  // 窗口允许在本轮最后一个字节完成匹配 超过预算则留待新事务
  serial.response.assign(120, 0xA5);
  serial.response.insert(serial.response.end(), good.begin(), good.end());
  assert(driver.getStatus(status) && statusRaw(status) == 0x80000001UL);
  serial.response.insert(serial.response.begin(), 0xA5);
  assert(!driver.getStatus(status) && statusRaw(status) == 0x80000001UL);
  serial.response = frame(0x40000000UL);
  assert(driver.getStatus(status) && statusRaw(status) == 0x40000000UL);
}

int main() {
  assert(crc({0x05, 0x00, 0x00}) == 0x48);
  sharedPorts();
  echoRecovery();
  continuousNoise();
  slidingFrames();
  validSamples(true);
  validSamples(false);

  // 真实初始化流程中 最终确认丢一帧可重读 持续无回复仍阻止写入
  HardwareSerial setupSerial;
  setupSerial.autoReply = true;
  setupSerial.dropGconfRead = 2;
  TMC2209Stepper setupDriver;
  setupDriver.setup(setupSerial, 460800, 2, 39, 17);
  assert(!setupDriver.debugBlocking() && !setupDriver.debugTransmitOnly());
  assert(setupSerial.gconfReads == 3);
  TMC2209Stepper::Status setupStatus = {};
  assert(setupDriver.getStatus(setupStatus) && statusRaw(setupStatus) == 0x80000001UL);
  HardwareSerial transientWriteSerial;
  transientWriteSerial.autoReply = true;
  transientWriteSerial.echo = true;
  transientWriteSerial.shortWriteFrame = 2;
  TMC2209Stepper transientWriteDriver;
  transientWriteDriver.setup(transientWriteSerial, 460800, 2, 39, 17);
  assert(!transientWriteDriver.debugBlocking() && transientWriteSerial.writeFrames >= 3);
  assert(transientWriteSerial.sendRegisters[1] == transientWriteSerial.sendRegisters[2]);
  HardwareSerial failedWriteSerial;
  failedWriteSerial.autoReply = true;
  failedWriteSerial.echo = true;
  failedWriteSerial.shortWriteFrom = 1;
  TMC2209Stepper failedWriteDriver;
  failedWriteDriver.setup(failedWriteSerial, 460800, 2, 39, 17);
  assert(failedWriteDriver.debugBlocking() && failedWriteSerial.writeFrames >= 2);
  assert(failedWriteSerial.sendRegisters[0] == failedWriteSerial.sendRegisters[1]);
  HardwareSerial badConfirmSerial;
  badConfirmSerial.autoReply = true;
  badConfirmSerial.dropGconfFrom = 2;
  TMC2209Stepper badConfirmDriver;
  badConfirmDriver.setup(badConfirmSerial, 460800, 2, 39, 17);
  assert(badConfirmDriver.debugBlocking() && badConfirmSerial.gconfReads == 3);
  HardwareSerial offlineSerial;
  offlineSerial.autoReply = true;
  offlineSerial.dropAllReplies = true;
  TMC2209Stepper offlineDriver;
  offlineDriver.setup(offlineSerial, 460800, 2, 39, 17);
  assert(offlineDriver.debugBlocking() && !offlineDriver.debugTransmitOnly());
  assert(offlineSerial.gconfReads == 3 && !offlineDriver.getStatus(setupStatus));

  // 真实写寄存器探测无回显后仍保留接收能力
  TMC2209Stepper writeDriver;
  HardwareSerial writeSerial;
  configure(writeDriver, writeSerial, false);
  writeDriver.no_echo = false;
  writeSerial.response.clear();
  writeDriver.write(TMC2209Stepper::ADDRESS_GCONF, 0);
  assert(writeDriver.no_echo && !writeDriver.tx_only_ && !writeDriver.blocking_);
  writeSerial.response = frame(0x80000001UL);
  TMC2209Stepper::Status afterWrite = {};
  assert(writeDriver.getStatus(afterWrite) && statusRaw(afterWrite) == 0x80000001UL);

  TMC2209Stepper driver;
  HardwareSerial serial;
  configure(driver, serial, false);
  TMC2209Stepper::Status status;
  std::memset(&status, 0xA5, sizeof(status));

  // 回复头 地址 寄存器与 CRC 分别错误时保留原快照
  for (int index : {0, 1, 2, 7}) {
    serial.response = frame(0x80000001UL);
    serial.response[index] ^= 1;
    if (index != 7) {
      serial.response.pop_back();
      serial.response.push_back(crc(serial.response));
    }
    assert(!driver.getStatus(status));
    assert(statusRaw(status) == 0xA5A5A5A5UL);
  }

  // 错误或截断回显后的合法回复仍可同步
  serial.echo = true;
  for (int index : {0, 1, 2, 3}) {
    serial.response = frame(0x80000001UL);
    serial.echoCorruptIndex = index;
    assert(driver.getStatus(status) && statusRaw(status) == 0x80000001UL);
  }
  serial.echo = false;
  serial.echoCorruptIndex = -1;

  serial.echo = true;
  for (int length : {1, 2, 3}) {
    serial.echoPrefixLength = length;
    assert(driver.getStatus(status) && statusRaw(status) == 0x80000001UL);
  }
  serial.echo = false;
  serial.echoPrefixLength = -1;
  std::memset(&status, 0xA5, sizeof(status));

  // 写请求中断不能作为有效回复
  serial.failWriteAt = 2;
  assert(!driver.getStatus(status) && statusRaw(status) == 0xA5A5A5A5UL);
  serial.failWriteAt = -1;
  serial.request.clear();

  // 半帧和超时均无效 随后完整帧应恢复
  for (unsigned length = 0; length < 8; ++length) {
    serial.response = frame(0x80000001UL);
    serial.response.resize(length);
    assert(!driver.getStatus(status));
    assert(statusRaw(status) == 0xA5A5A5A5UL);
  }
  serial.response = frame(0x80000001UL);
  assert(driver.getStatus(status));
  assert(statusRaw(status) == 0x80000001UL);

  // 以模拟时钟记录 460800 波特率无回复的超时预算
  driver.serial_baud_rate_ = 460800;
  serial.response.clear();
  uint32_t beforeTimeout = timeUs;
  assert(!driver.getStatus(status));
  uint32_t duration = timeUs - beforeTimeout;
  assert(duration > 0 && duration < 10000);
  std::printf("legacy UART timeout at 460800: %lu us simulated\n", static_cast<unsigned long>(duration));

  // 单向发送和阻塞状态不能产生新鲜反馈
  unsigned before = serial.writes;
  driver.tx_only_ = true;
  assert(!driver.getStatus(status));
  assert(serial.writes == before && statusRaw(status) == 0x80000001UL);
  driver.tx_only_ = false;
  driver.blocking_ = true;
  assert(!driver.getStatus(status));
  assert(statusRaw(status) == 0x80000001UL);
  std::puts("legacy UART frames: PASS");
}
#endif
