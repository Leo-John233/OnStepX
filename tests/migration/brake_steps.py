"""检查普通与快速步进回调在许可过期时停止输出"""

import argparse
from run import method, run


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--cxx', default='g++')
    args = parser.parse_args()
    path = 'src/lib/axis/motor/stepDir/StepDir.cpp'
    methods = '\n'.join(method(path, signature) for signature in (
        'IRAM_ATTR bool StepDirMotor::brakeStepAllowed()',
        'IRAM_ATTR void StepDirMotor::move(const int16_t stepPin)',
        'IRAM_ATTR void StepDirMotor::moveFF(const int16_t stepPin)',
        'IRAM_ATTR void StepDirMotor::moveFR(const int16_t stepPin)',
    ))
    text = r'''
#include <cassert>
#include <cstdint>
#include "../../src/lib/axis/motor/stepDir/BrakeLease.h"
#define IRAM_ATTR
#define SQUARE 1
#define PULSE 2
#define DirNone 253
#define DirSetRev 254
#define DirSetFwd 255
enum { MMC_TRACKING, MMC_SLEWING, MMC_SLEWING_REQUEST, MMC_SLEWING_PAUSE };
uint64_t clockNow = 0;
int clockReads = 0, stepLevel = 0, pulses = 0;
uint64_t brakeLeaseClock() { ++clockReads; return clockNow; }
void digitalWriteF(int pin, int value) { if (pin == 1) { stepLevel = value; if (value) ++pulses; } }
struct { void immediate(int) {} } tasks;
struct Driver { int getMicrostepRatio() { return 1; } } driver;
struct PinsType { int dir = 2; } pins;
struct StepDirMotor {
  StepDirBrakeLease brakeLease;
  Driver* driver = &::driver;
  PinsType* Pins = &pins;
  int monitorHandle = 0, microstepModeControl = MMC_TRACKING;
  int direction = 1, dirFwd = 1, dirRev = 0, stepClr = 0, stepSet = 1;
  int32_t motorSteps = 0, targetSteps = 10, backlashSteps = 0, backlashAmountSteps = 0;
  int16_t step = 1, stepSize = 1;
  bool sync = false, inBacklash = false, takeStep = true;
  bool brakeStepAllowed();
  void move(int16_t stepPin);
  void moveFF(int16_t stepPin);
  void moveFR(int16_t stepPin);
};
''' + methods + r'''
void exercise(void (StepDirMotor::*callback)(int16_t), bool reverse) {
  StepDirMotor m;
  clockNow = 10000000; clockReads = pulses = stepLevel = 0;
  if (reverse) m.targetSteps = -10;
  m.brakeLease.setRequired(true);
  (m.*callback)(1);
  assert(!m.motorSteps && !pulses && !stepLevel && !clockReads);
  assert(m.brakeLease.arm(clockNow, clockNow));
  m.takeStep = true;
  (m.*callback)(1);
  assert(m.motorSteps == (reverse ? -1 : 1) && pulses == 1);
  clockNow += 4000000;
  m.takeStep = true;
  (m.*callback)(1);
  assert(m.motorSteps == (reverse ? -1 : 1) && pulses == 1 && !stepLevel);
  assert(m.brakeLease.tripped(clockNow));
  assert(!m.brakeLease.renew(clockNow, clockNow));
  m.takeStep = true;
  (m.*callback)(1);
  assert(pulses == 1 && !stepLevel);
}
int main() {
  StepDirMotor native;
  clockReads = pulses = 0;
  native.move(1);
  assert(pulses == 1 && clockReads == 0);
  exercise(&StepDirMotor::move, false);
  exercise(&StepDirMotor::moveFF, false);
  exercise(&StepDirMotor::moveFR, true);
}
'''
    run(args.cxx, 'brake_steps_square', text, flags=['-DSTEP_WAVE_FORM=1'])
    run(args.cxx, 'brake_steps_pulse', text, flags=['-DSTEP_WAVE_FORM=2'])


if __name__ == '__main__':
    main()
