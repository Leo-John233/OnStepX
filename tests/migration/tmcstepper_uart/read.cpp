#include <cassert>
#include <cstdint>
#include <deque>
#include <vector>
#include <TMCStepper.h>

static unsigned long clockMs = 0;
static unsigned clockCalls = 0;
unsigned long millis() { if (++clockCalls % 16 == 0) ++clockMs; return clockMs; }
void delay(unsigned long duration) { clockMs += duration; }

// 不使用电流与 SPI 方法，保留库中真实的串口事务和寄存器读取
void TMC2208Stepper::vsense(bool) {}
bool TMC2208Stepper::vsense() { return false; }
void TMC2208Stepper::hend(uint8_t) {}
uint8_t TMC2208Stepper::hend() { return 0; }
void TMC2208Stepper::hstrt(uint8_t) {}
uint8_t TMC2208Stepper::hstrt() { return 0; }
void TMC2208Stepper::mres(uint8_t) {}
uint8_t TMC2208Stepper::mres() { return 0; }
void TMC2208Stepper::tbl(uint8_t) {}
uint8_t TMC2208Stepper::tbl() { return 0; }
void TMC2208Stepper::pdn_disable(bool) {}
void TMC2208Stepper::mstep_reg_select(bool) {}
void TMC2208Stepper::GCONF(uint32_t) {}
void TMC2208Stepper::CHOPCONF(uint32_t) {}
void TMC2208Stepper::PWMCONF(uint32_t) {}
uint8_t TMC2208Stepper::toff() { return 0; }
void TMCStepper::IHOLD_IRUN(uint32_t) {}
void TMCStepper::TPOWERDOWN(uint8_t) {}
void TMCStepper::TPWMTHRS(uint32_t) {}
SSwitch::SSwitch(uint16_t a, uint16_t b, uint8_t c) : p1(a), p2(b), addr(c) {}
void SSwitch::active() {}

class FakeSerial : public Stream {
public:
  std::deque<uint8_t> input;
  std::vector<uint8_t> request;
  std::vector<std::vector<uint8_t>> replies;
  unsigned transactions = 0, reads = 0, noiseReads = 0, tailBytes = 0;
  bool noisyBefore = false, noisyAfter = false, responseStarted = false;

  int available() override {
    if (!input.empty()) return int(input.size());
    return noisyBefore || (noisyAfter && responseStarted) ? 1 : 0;
  }
  int read() override {
    ++reads;
    if (!input.empty()) { uint8_t byte = input.front(); input.pop_front(); return byte; }
    if (noisyBefore || (noisyAfter && responseStarted)) { ++noiseReads; return 0xAA; }
    return -1;
  }
  size_t write(uint8_t value) override {
    request.push_back(value);
    if (request.size() == 4) {
      assert(request[0] == 0x05 && request[1] == 0 && request[2] == 0x6F);
      request.clear();
      if (transactions < replies.size()) {
        for (uint8_t byte : replies[transactions]) input.push_back(byte);
      }
      for (unsigned i = 0; i < tailBytes; ++i) input.push_back(0xAA);
      ++transactions;
      responseStarted = true;
    }
    return 1;
  }
};

int main() {
  const std::vector<uint8_t> zeroCrc{0x05, 0xFF, 0x6F, 0x80, 0x00, 0x00, 0x4F, 0x00};
  std::vector<uint8_t> badCrc = zeroCrc; badCrc.back() = 0x01;

  FakeSerial zero; zero.replies = {zeroCrc};
  TMC2209Stepper good(&zero, 0.11F, 0);
  assert(good.DRV_STATUS() == 0x8000004FUL && !good.CRCerror && zero.transactions == 1);

  FakeSerial broken; broken.replies = {badCrc, badCrc};
  TMC2209Stepper invalid(&broken, 0.11F, 0);
  assert(invalid.DRV_STATUS() == 0 && invalid.CRCerror && broken.transactions == 2);

  FakeSerial retry; retry.replies = {badCrc, zeroCrc};
  TMC2209Stepper recovered(&retry, 0.11F, 0);
  assert(recovered.DRV_STATUS() == 0x8000004FUL && !recovered.CRCerror && retry.transactions == 2);

  FakeSerial timeout;
  TMC2209Stepper silent(&timeout, 0.11F, 0);
  assert(silent.DRV_STATUS() == 0 && silent.CRCerror && timeout.transactions == 2);

  FakeSerial partial; partial.replies = {{0x05, 0xFF, 0x6F, 0x80}, {0x05, 0xFF, 0x6F, 0x80}};
  TMC2209Stepper incomplete(&partial, 0.11F, 0);
  assert(incomplete.DRV_STATUS() == 0 && incomplete.CRCerror && partial.transactions == 2);

  FakeSerial noisyReply; noisyReply.noisyAfter = true;
  TMC2209Stepper interrupted(&noisyReply, 0.11F, 0);
  assert(interrupted.DRV_STATUS() == 0 && interrupted.CRCerror && noisyReply.transactions == 1);
  assert(noisyReply.noiseReads < 200);

  FakeSerial blocked; blocked.noisyBefore = true;
  TMC2209Stepper noisy(&blocked, 0.11F, 0);
  assert(noisy.DRV_STATUS() == 0 && noisy.CRCerror && blocked.transactions == 0);
  assert(blocked.noiseReads == 128);

  FakeSerial queued; queued.replies = {zeroCrc};
  for (unsigned i = 0; i < 64; ++i) queued.input.push_back(0xAA);
  TMC2209Stepper prior(&queued, 0.11F, 0);
  assert(prior.DRV_STATUS() == 0x8000004FUL && !prior.CRCerror && queued.transactions == 1);

  FakeSerial oversized; oversized.replies = {zeroCrc};
  for (unsigned i = 0; i < 65; ++i) oversized.input.push_back(0xAA);
  TMC2209Stepper retryDrain(&oversized, 0.11F, 0);
  assert(retryDrain.DRV_STATUS() == 0x8000004FUL && !retryDrain.CRCerror && oversized.transactions == 1);

  FakeSerial trailing; trailing.replies = {zeroCrc, zeroCrc}; trailing.tailBytes = 3;
  TMC2209Stepper clean(&trailing, 0.11F, 0);
  assert(clean.DRV_STATUS() == 0x8000004FUL && !clean.CRCerror && trailing.input.empty());
  assert(clean.DRV_STATUS() == 0x8000004FUL && !clean.CRCerror && trailing.input.empty());

  FakeSerial longTail; longTail.replies = {zeroCrc, zeroCrc}; longTail.tailBytes = 80;
  TMC2209Stepper limited(&longTail, 0.11F, 0);
  assert(limited.DRV_STATUS() == 0x8000004FUL && !limited.CRCerror && longTail.input.size() == 16);
  assert(limited.DRV_STATUS() == 0x8000004FUL && !limited.CRCerror && longTail.transactions == 2);

  FakeSerial endlessTail; endlessTail.replies = {zeroCrc}; endlessTail.noisyAfter = true;
  TMC2209Stepper bounded(&endlessTail, 0.11F, 0);
  assert(bounded.DRV_STATUS() == 0x8000004FUL && !bounded.CRCerror);
  assert(endlessTail.noiseReads == 64);
}
