"""检查抱闸反馈复用驱动状态的节流与有效性"""

import argparse
from run import method, run


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--cxx', default='g++')
    args = parser.parse_args()
    path = 'src/lib/axis/motor/stepDir/StepDirDriver.cpp'
    methods = '\n'.join(method(path, signature) for signature in (
        'void StepDirDriver::setBrakeFeedbackEnabled(bool enabled)',
        'void StepDirDriver::updateStatus()',
    ))
    run(args.cxx, 'brake_feedback', r'''
#include <cassert>
#include <cstdint>
#define OFF 0
#define ON 1
#define LOW 2
#define HIGH 3
#define DEBUG OFF
#define VERBOSE 4
uint32_t nowMs = 1000;
uint32_t millis() { return nowMs; }
int digitalReadEx(int) { return LOW; }
struct DriverOutputStatus { bool shortToGround, openLoad; };
struct DriverStatus {
  bool active;
  DriverOutputStatus outputA, outputB;
  bool overTemperatureWarning, overTemperature, standstill, fault;
};
struct DriverFeedback { DriverStatus status; uint32_t generation, sampledAtMs; bool valid; };
struct StepDirDriver {
  struct { int fault = 0; } pins;
  decltype(pins)* Pins = &pins;
  int statusMode = OFF, reads = 0;
  bool readValid = true, brakeFeedbackEnabled = false;
  uint32_t timeLastStatusUpdate = 0;
  DriverStatus status = {};
  DriverFeedback brakeFeedback = {};
  void readStatus() { ++reads; status.outputA.shortToGround = true; status.standstill = true; }
  bool readStatusWithValidity() { ++reads; if (!readValid) return false;
    status.outputA.shortToGround = true; status.standstill = true; return true; }
  void setBrakeFeedbackEnabled(bool enabled);
  void updateStatus();
};
''' + methods + r'''
int main() {
  StepDirDriver d;
  d.updateStatus(); assert(d.reads == 0);
  d.setBrakeFeedbackEnabled(true); d.updateStatus();
  assert(d.reads == 1 && d.brakeFeedback.valid && d.brakeFeedback.generation == 1);
  assert(d.brakeFeedback.sampledAtMs == 1000 && d.brakeFeedback.status.standstill);
  assert(d.brakeFeedback.status.fault && !d.status.fault && !d.status.active);
  nowMs = 1200; d.updateStatus();
  assert(d.reads == 1 && d.brakeFeedback.generation == 1);
  nowMs = 1201; d.updateStatus();
  assert(d.reads == 2 && d.brakeFeedback.generation == 2 && d.brakeFeedback.sampledAtMs == 1201);
  d.readValid = false; nowMs = 1402; d.updateStatus();
  assert(d.reads == 3 && !d.brakeFeedback.valid && d.brakeFeedback.generation == 2);
  assert(d.brakeFeedback.sampledAtMs == 1201 && !d.status.fault);
  d.setBrakeFeedbackEnabled(false); nowMs = 2000; d.updateStatus();
  assert(d.reads == 3 && !d.status.fault);
  d.statusMode = ON; d.updateStatus();
  assert(d.reads == 4 && d.status.fault);
}
''')
    spi = method('src/lib/axis/motor/stepDir/tmc/legacy/TmcSPI.cpp',
                 'int TmcSPI::refresh_DRVSTATUS()')
    run(args.cxx, 'brake_spi_validity', r'''
#include <cassert>
#include <cstdint>
#define OFF 0
#define DEBUG OFF
#define TMC2130 1
#define TMC5160 2
#define bitRead(value, bit) (((value) >> (bit)) & 1U)
struct SoftSpi {
  bool outputOnly = false;
  void begin() {} void pause() {} void end() {}
  bool outOnly() { return outputOnly; }
};
struct TmcSPI {
  enum { REG_DRVSTATUS = 0x6F };
  SoftSpi softSpi;
  bool active = true, statusReadValid = false;
  int model = TMC5160, reads = 0;
  uint32_t data = 0;
  bool ds_stst = false, ds_olb = false, ds_ola = false, ds_s2ga = false, ds_s2gb = false;
  bool ds_otpw = false, ds_ot = false, ds_stallguard = false, ds_fs_active = false;
  int ds_cs_actual = 0, ds_result = 0;
  uint8_t read(uint8_t, uint32_t* output) { ++reads; *output = data; return 0; }
  int refresh_DRVSTATUS();
};
''' + spi + r'''
int main() {
  TmcSPI d;
  d.data = 0x80000001UL;
  assert(d.refresh_DRVSTATUS() && d.statusReadValid && d.ds_stst && d.reads == 2);
  d.data = 0;
  assert(!d.refresh_DRVSTATUS() && !d.statusReadValid && d.reads == 4);
  d.data = 0xFFFFFFFFUL;
  assert(d.refresh_DRVSTATUS() && !d.statusReadValid && d.reads == 6);
  d.data = 0x80000001UL; d.softSpi.outputOnly = true;
  assert(d.refresh_DRVSTATUS() && !d.statusReadValid && d.reads == 8);
  d.active = false;
  assert(!d.refresh_DRVSTATUS() && !d.statusReadValid && d.reads == 8);
}
''')


if __name__ == '__main__':
    main()
