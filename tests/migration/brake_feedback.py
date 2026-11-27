"""检查抱闸反馈复用驱动状态的节流与有效性"""

import argparse
import subprocess
from run import ROOT, OUT, method, run, source


def check(cxx):
    path = 'src/lib/axis/motor/stepDir/StepDirDriver.cpp'
    methods = '\n'.join(method(path, signature) for signature in (
        'void StepDirDriver::setBrakeFeedbackEnabled(bool enabled)',
        'void StepDirDriver::updateStatus()',
    ))
    run(cxx, 'brake_feedback', r'''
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
  StepDirDriver cold;
  cold.readValid = false;
  cold.setBrakeFeedbackEnabled(true); cold.updateStatus();
  assert(!cold.brakeFeedback.valid && cold.brakeFeedback.generation == 0);
  assert(cold.brakeFeedback.sampledAtMs == 0);
  StepDirDriver d;
  d.status.outputB.openLoad = true;
  d.updateStatus(); assert(d.reads == 0);
  d.setBrakeFeedbackEnabled(true); d.updateStatus();
  assert(d.reads == 1 && d.brakeFeedback.valid && d.brakeFeedback.generation == 1);
  assert(d.brakeFeedback.sampledAtMs == 1000 && d.brakeFeedback.status.standstill);
  assert(d.brakeFeedback.status.fault && !d.status.fault && !d.status.active);
  assert(!d.status.outputA.shortToGround && d.status.outputB.openLoad && !d.status.standstill);
  nowMs = 1200; d.updateStatus();
  assert(d.reads == 1 && d.brakeFeedback.generation == 1);
  nowMs = 1201; d.updateStatus();
  assert(d.reads == 2 && d.brakeFeedback.generation == 2 && d.brakeFeedback.sampledAtMs == 1201);
  d.readValid = false; nowMs = 1402; d.updateStatus();
  assert(d.reads == 3 && d.brakeFeedback.valid && d.brakeFeedback.generation == 2);
  assert(d.brakeFeedback.sampledAtMs == 1201 && !d.status.fault);
  assert(d.brakeFeedback.status.outputA.shortToGround && d.brakeFeedback.status.standstill);
  assert(!d.status.outputA.shortToGround && d.status.outputB.openLoad && !d.status.standstill);
  d.setBrakeFeedbackEnabled(false); nowMs = 2000; d.updateStatus();
  assert(d.reads == 3 && !d.status.fault && !d.brakeFeedback.valid);
  d.statusMode = ON; d.updateStatus();
  assert(d.reads == 4 && d.status.fault);
  d.setBrakeFeedbackEnabled(true); d.updateStatus();
  assert(!d.brakeFeedback.valid && d.brakeFeedback.generation == 2);
  d.readValid = true; nowMs += 201; d.updateStatus();
  assert(d.brakeFeedback.valid && d.brakeFeedback.generation == 3);
  assert(d.brakeFeedback.sampledAtMs == nowMs);
}
''')
    spi = method('src/lib/axis/motor/stepDir/tmc/legacy/TmcSPI.cpp',
                 'int TmcSPI::refresh_DRVSTATUS()')
    run(cxx, 'brake_spi_validity', r'''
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

    # 板型与驱动不匹配时保持原生空实现
    headers = source('src/telescope/mount/brake/BrakePolicy.h') + source('src/telescope/mount/brake/Brake.h')
    prefix = r'''
#include <cassert>
#include <cstdint>
#define MaxESP4 18
#define MaxESP3 17
#define TMC5160 16
#define TMC2209 9
#define TMC2130 13
'''
    suffix = r'''
int main() {
  Brake b;
  #ifdef RA_BRAKE_CONTROL_PRESENT
    assert(EXPECT_CONTROL && !b.motionAllowed());
  #else
    assert(!EXPECT_CONTROL);
    b.init(); b.begin(); assert(b.motionAllowed());
  #endif
}
'''
    for name, board, driver, mounted, expected in [
        ('maxesp4_5160', 'MaxESP4', 'TMC5160', True, 1),
        ('maxesp4_2209', 'MaxESP4', 'TMC2209', True, 1),
        ('maxesp3_2209', 'MaxESP3', 'TMC2209', True, 0),
        ('maxesp4_other', 'MaxESP4', 'TMC2130', True, 0),
        ('no_mount', 'MaxESP4', 'TMC2209', False, 0),
    ]:
        flags = ['-DPINMAP=' + board, '-DAXIS1_DRIVER_MODEL=' + driver, '-DEXPECT_CONTROL=' + str(expected)]
        if mounted:
            flags.append('-DMOUNT_PRESENT')
        run(cxx, 'brake_config_' + name, prefix + headers + suffix, flags)

    # 验证实际源文件的两个互斥后端编译条件
    for backend, path in [
        ('legacy', 'src/lib/axis/motor/stepDir/tmc/legacy/tmc2209/Tmc2209.cpp'),
        ('stepper', 'src/lib/axis/motor/stepDir/tmc/tmcStepper/tmc2209/Tmc2209.cpp'),
    ]:
        for present, selected in [(False, False), (False, True), (True, False), (True, True)]:
            flags = ['-DTMC2209_PRESENT'] if present else []
            if selected:
                flags.append('-DDRIVER_TMC_STEPPER')
            result = subprocess.run([cxx, '-std=c++11', '-x', 'c++', '-E', '-P', *flags, '-'],
                                    input=source(path), text=True, capture_output=True, check=True)
            enabled = 'StepDirTmc2209::readStatusWithValidity()' in result.stdout
            assert enabled == (present and (selected == (backend == 'stepper')))
        print('brake_backend_' + backend + ': PASS', flush=True)

    # TMCStepper 抽取真实保护读取与解码 由假驱动提供单次寄存器响应
    stepper_path = 'src/lib/axis/motor/stepDir/tmc/tmcStepper/tmc2209/Tmc2209.cpp'
    stepper_methods = '\n'.join(method(stepper_path, signature) for signature in (
        'void StepDirTmc2209::readStatus()',
        'bool StepDirTmc2209::readStatusWithValidity()',
        'void StepDirTmc2209::applyStatus(',
    ))
    stepper_test = r'''
#include <cassert>
#include <cstdint>
#include <initializer_list>
#include "../../libraries/TMCStepper/src/source/TMC2208_bitfields.h"
#define OFF -1
#define rx m3
struct DriverOutputStatus { bool shortToGround = false, openLoad = false; };
struct DriverStatus { DriverOutputStatus outputA, outputB; bool overTemperatureWarning = false, overTemperature = false, standstill = false; };
struct PinsType { int m3 = 4; };
struct FakeDriver {
  uint32_t raw = 0x80000000UL;
  bool CRCerror = false;
  int reads = 0;
  uint32_t DRV_STATUS() { ++reads; return raw; }
};
struct StepDirTmc2209 {
  DriverStatus status;
  PinsType* Pins;
  FakeDriver* driver;
  void readStatus();
  bool readStatusWithValidity();
  void applyStatus(uint32_t raw, bool protection);
};
static unsigned encode(const DriverStatus& s) {
  return unsigned(s.standstill) | (unsigned(s.outputA.openLoad) << 1) |
    (unsigned(s.outputB.openLoad) << 2) | (unsigned(s.outputA.shortToGround) << 3) |
    (unsigned(s.outputB.shortToGround) << 4) | (unsigned(s.overTemperature) << 5) |
    (unsigned(s.overTemperatureWarning) << 6);
}
''' + stepper_methods + r'''
int main() {
  PinsType pins;
  FakeDriver driver;
  StepDirTmc2209 d{}; d.Pins = &pins; d.driver = &driver;
  #if defined(TEST_PIN_OFF)
    pins.m3 = OFF;
  #endif
  #if EXPECT_RX
    const uint32_t raw[] = {1UL << 31, 1UL << 6, 1UL << 7, 1UL << 2, 1UL << 3, 1UL << 1, 1UL << 0, 1UL << 4, 1UL << 5};
    const unsigned flags[] = {1, 2, 4, 8, 16, 32, 64, 8, 16};
    for (unsigned i = 0; i < sizeof(raw)/sizeof(raw[0]); ++i) {
      driver.raw = raw[i];
      assert(d.readStatusWithValidity());
      assert(encode(d.status) == flags[i]);
    }
    driver.raw = 0x80000001UL;
    assert(d.readStatusWithValidity());
    const unsigned before = encode(d.status);
    for (uint32_t invalid : {0UL, 0xFFFFFFFFUL}) {
      driver.raw = invalid;
      assert(!d.readStatusWithValidity() && encode(d.status) == before);
    }
    driver.raw = 0x80000000UL; driver.CRCerror = true;
    assert(!d.readStatusWithValidity() && encode(d.status) == before);
    driver.CRCerror = false;
    assert(d.readStatusWithValidity() && encode(d.status) == 1);
    // 普通状态读取保留旧低侧短路映射
    driver.raw = 1UL << 4; d.readStatus();
    assert(!d.status.outputA.shortToGround);
    assert(d.readStatusWithValidity() && d.status.outputA.shortToGround);
    d.driver = nullptr;
    assert(!d.readStatusWithValidity());
  #else
    assert(!d.readStatusWithValidity() && driver.reads == 0);
  #endif
}
'''
    for name, flags in [
        ('hw_rx', ['-DSERIAL_TMC_HARDWARE_UART', '-DSERIAL_TMC_RX=39', '-DEXPECT_RX=1']),
        ('hw_default', ['-DSERIAL_TMC_HARDWARE_UART', '-DEXPECT_RX=1']),
        ('hw_missing', ['-DSERIAL_TMC_HARDWARE_UART', '-DSERIAL_TMC_RX=-1', '-DEXPECT_RX=0']),
        ('soft_rx', ['-DSERIAL_TMC_RX_DISABLE=false', '-DEXPECT_RX=1']),
        ('soft_disabled', ['-DSERIAL_TMC_RX_DISABLE=true', '-DEXPECT_RX=0']),
        ('soft_missing', ['-DSERIAL_TMC_RX_DISABLE=false', '-DTEST_PIN_OFF', '-DEXPECT_RX=0']),
    ]:
        run(cxx, 'brake_tmcstepper_' + name, stepper_test, flags)

    # legacy 后端使用真实库和真实解码方法验证状态不陈旧
    legacy_path = 'src/lib/axis/motor/stepDir/tmc/legacy/tmc2209/Tmc2209.cpp'
    legacy_methods = '\n'.join(method(legacy_path, signature) for signature in (
        'void StepDirTmc2209::readStatus()',
        'bool StepDirTmc2209::readStatusWithValidity()',
        'void StepDirTmc2209::applyStatus(',
    ))
    legacy_test = r'''
#define BRAKE_UART_BACKEND_TEST
#include "../../tests/migration/brake_uart/legacy.cpp"
struct DriverOutputStatus { bool shortToGround = false, openLoad = false; };
struct DriverStatus { DriverOutputStatus outputA, outputB; bool overTemperatureWarning = false, overTemperature = false, standstill = false; };
struct StepDirTmc2209 {
  DriverStatus status;
  TMC2209Stepper* driver;
  TMC2209Stepper::Status driverStatus{};
  void readStatus();
  bool readStatusWithValidity();
  void applyStatus(const TMC2209Stepper::Status& sample);
};
static unsigned encode(const DriverStatus& s) {
  return unsigned(s.standstill) | (unsigned(s.outputA.openLoad) << 1) |
    (unsigned(s.outputB.openLoad) << 2) | (unsigned(s.outputA.shortToGround) << 3) |
    (unsigned(s.outputB.shortToGround) << 4) | (unsigned(s.overTemperature) << 5) |
    (unsigned(s.overTemperatureWarning) << 6);
}
''' + legacy_methods + r'''
int main() {
  TMC2209Stepper driver;
  HardwareSerial serial;
  configure(driver, serial, false);
  StepDirTmc2209 d{}; d.driver = &driver;
  const uint32_t raw[] = {1UL << 31, 1UL << 6, 1UL << 7, 1UL << 2, 1UL << 3, 1UL << 1, 1UL << 0, 1UL << 4, 1UL << 5};
  const unsigned flags[] = {1, 2, 4, 8, 16, 32, 64, 8, 16};
  for (unsigned i = 0; i < sizeof(raw)/sizeof(raw[0]); ++i) {
    serial.response = frame(raw[i]);
    assert(d.readStatusWithValidity());
    assert(encode(d.status) == flags[i]);
  }
  serial.response = frame(0x80000000UL);
  assert(d.readStatusWithValidity() && encode(d.status) == 1);
  serial.response.back() ^= 1;
  assert(!d.readStatusWithValidity() && encode(d.status) == 1);
  serial.response.clear();
  assert(!d.readStatusWithValidity() && encode(d.status) == 1);
  serial.response = frame(0x80000001UL);
  assert(d.readStatusWithValidity() && encode(d.status) == 65);
  serial.response.back() ^= 1;
  d.readStatus();
  assert(d.status.overTemperature && d.status.outputA.shortToGround);
  d.driver = nullptr;
  assert(!d.readStatusWithValidity());
}
'''
    run(cxx, 'brake_legacy_backend', legacy_test, ['-I' + str(ROOT / 'tests/migration/brake_uart')])

    # 编译真实 legacy 库 由串口替身提供原始报文
    exe = OUT / 'brake_uart_legacy.exe'
    subprocess.run([cxx, '-std=c++11', '-I' + str(ROOT / 'tests/migration/brake_uart'),
                    str(ROOT / 'tests/migration/brake_uart/legacy.cpp'), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--cxx', default='g++')
    args = parser.parse_args()
    check(args.cxx)


if __name__ == '__main__':
    main()
