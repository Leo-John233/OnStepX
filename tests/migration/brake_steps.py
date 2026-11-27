"""检查步进保持、排队回调及频率更新让出后的恢复"""

import argparse
from run import method, run


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--cxx', default='g++')
    args = parser.parse_args()
    path = 'src/lib/axis/motor/stepDir/StepDir.cpp'
    methods = '\n'.join(method(path, signature) for signature in (
        'void StepDirMotor::setMotionHold(bool hold)',
        'void StepDirMotor::stopStepTimerAndClearPulse()',
        'void StepDirMotor::setFrequencySteps(float frequency)',
        'IRAM_ATTR void StepDirMotor::move(const int16_t stepPin)',
        'IRAM_ATTR void StepDirMotor::moveFF(const int16_t stepPin)',
        'IRAM_ATTR void StepDirMotor::moveFR(const int16_t stepPin)',
    ))
    text = r'''
#include <cassert>
#include <cmath>
#include <cstdint>
using std::isnan;
#define IRAM_ATTR
#define SQUARE 1
#define PULSE 2
#define OFF 0
#define DEBUG OFF
#define VERBOSE 2
#define DirNone 253
#define DirSetRev 254
#define DirSetFwd 255
#define cli() ((void)0)
#define sei() ((void)0)
#define noInterrupts() ((void)0)
#define interrupts() ((void)0)
void doYield();
#define Y doYield()
enum { MMC_TRACKING, MMC_SLEWING, MMC_SLEWING_REQUEST, MMC_SLEWING_PAUSE,
       MMC_SLEWING_READY, MMC_TRACKING_READY };
int stepLevel = 0, pulses = 0;
void digitalWriteF(int pin, int value) { if (pin == 1) { stepLevel = value; if (value) ++pulses; } }
struct Tasks {
  unsigned long period = 0;
  void immediate(int) {}
  void setPeriodSubMicros(int, unsigned long value) { period = value; }
} tasks;
struct Driver {
  int getMicrostepRatio() { return 1; }
  bool hasStallDetect() { return false; }
  void stallDetectReset() {}
} driver;
struct PinsType { int step = 1, dir = 2; } pins;
struct StepDirMotor {
  Driver* driver = &::driver;
  PinsType* Pins = &pins;
  volatile bool motionHoldRequested = false, motionStepsBlocked = false;
  volatile uint32_t motionHoldGeneration = 0;
  bool ready = true, enabled = true;
  int taskHandle = 1, monitorHandle = 0, microstepModeControl = MMC_TRACKING;
  int direction = 1, dirFwd = 1, dirRev = 0, stepClr = 0, stepSet = 1;
  int32_t motorSteps = 0, targetSteps = 10, backlashSteps = 0, backlashAmountSteps = 0;
  int16_t step = 0, stepSize = 1;
  bool sync = false, inBacklash = false, takeStep = false;
  float currentFrequency = 0, lastFrequency = 0, backlashFrequency = 1;
  unsigned long lastPeriod = 0, lastPeriodSet = 0;
  void modeSwitch() {}
  void setMotionHold(bool hold);
  void stopStepTimerAndClearPulse();
  void setFrequencySteps(float frequency);
  void move(int16_t stepPin);
  void moveFF(int16_t stepPin);
  void moveFR(int16_t stepPin);
};
void (*yieldHook)() = nullptr;
void doYield() { if (yieldHook) { auto hook = yieldHook; yieldHook = nullptr; hook(); } }
''' + methods + r'''
using Callback = void (StepDirMotor::*)(int16_t);
void exercise(Callback callback, bool reverse) {
  StepDirMotor m;
  tasks.period = pulses = stepLevel = 0;
  if (reverse) { m.targetSteps = -10; m.direction = m.dirRev; }
  m.setFrequencySteps(reverse ? -100 : 100);
  assert(tasks.period != 0);
  m.takeStep = true;
  (m.*callback)(1);
  assert(m.motorSteps == (reverse ? -1 : 1) && pulses == 1 && stepLevel == 1);

  m.setMotionHold(true);
  assert(m.enabled && !tasks.period && !stepLevel && !m.takeStep && !m.lastPeriod && !m.step);
  m.setFrequencySteps(reverse ? -100 : 100);
  assert(!tasks.period && m.motionStepsBlocked);
  m.takeStep = true;
  (m.*callback)(1);
  assert(m.motorSteps == (reverse ? -1 : 1) && pulses == 1 && !stepLevel && !m.takeStep);

  // 模拟定时器已经排队，解除保持本身不能恢复输出
  m.setMotionHold(false);
  m.takeStep = true;
  (m.*callback)(1);
  assert(pulses == 1 && !stepLevel && !m.takeStep);
  m.inBacklash = true;
  m.setFrequencySteps(0);
  assert(!tasks.period && !m.lastPeriod);
  m.inBacklash = false;
  m.takeStep = true;
  (m.*callback)(1);
  assert(pulses == 1 && !stepLevel && m.motionStepsBlocked);

  m.setFrequencySteps(reverse ? -100 : 100);
  assert(tasks.period != 0 && !m.motionStepsBlocked && m.enabled);
  m.takeStep = true;
  (m.*callback)(1);
  assert(m.motorSteps == (reverse ? -2 : 2) && pulses == 2);
}
StepDirMotor* yieldingMotor = nullptr;
void holdAndRelease() { yieldingMotor->setMotionHold(true); yieldingMotor->setMotionHold(false); }
void holdOnly() { yieldingMotor->setMotionHold(true); }
void staleFrequency() {
  StepDirMotor m;
  yieldingMotor = &m;
  tasks.period = 0;
  m.setFrequencySteps(100);
  assert(tasks.period != 0);
  yieldHook = holdAndRelease;
  m.setFrequencySteps(200);
  assert(!tasks.period && !m.lastPeriod && !m.step && m.motionStepsBlocked && m.enabled);
  m.takeStep = true;
  m.moveFF(1);
  assert(!stepLevel && !m.takeStep);
  m.setFrequencySteps(300);
  assert(tasks.period != 0 && !m.motionStepsBlocked);
  yieldHook = holdOnly;
  m.setFrequencySteps(400);
  assert(!tasks.period && m.motionHoldRequested && m.motionStepsBlocked && m.enabled);
}
int main() {
  exercise(&StepDirMotor::move, false);
  exercise(&StepDirMotor::moveFF, false);
  exercise(&StepDirMotor::moveFR, true);
  staleFrequency();
  StepDirMotor early;
  early.ready = false;
  early.setMotionHold(true);
  early.ready = true;
  tasks.period = 0;
  early.setFrequencySteps(100);
  assert(!tasks.period && early.motionStepsBlocked);
}
'''
    run(args.cxx, 'brake_steps_square', text, flags=['-DSTEP_WAVE_FORM=1'])
    run(args.cxx, 'brake_steps_pulse', text, flags=['-DSTEP_WAVE_FORM=2'])

    axis_path = 'src/lib/axis/Axis.cpp'
    axis_methods = '\n'.join(method(axis_path, signature) for signature in (
        'void Axis::setMotionHold(bool hold)',
        'void Axis::setFrequency(float frequency)',
        'void Axis::poll()',
    ))
    axis_text = r'''
#include <cassert>
#include <cmath>
#include <cstdint>
#define OFF 0
#define DEBUG OFF
#define VERBOSE 2
#define VF(...) ((void)0)
#define V(...) ((void)0)
#define VLF(...) ((void)0)
#define FRACTIONAL_SEC 1
#define SLEW_HOME_REFINE_TIME_LIMIT 120
enum { AR_NONE, AR_RATE_BY_DISTANCE, AR_RATE_BY_TIME_FORWARD, AR_RATE_BY_TIME_REVERSE,
       AR_RATE_BY_TIME_END, AR_RATE_BY_TIME_ABORT };
enum { HOME_NONE, HOME_FAST, HOME_SLOW, HOME_FINE };
enum { DIR_BOTH };
unsigned long millis() { return 0; }
struct { bool isOn(int) { return true; } } sense;
struct Axis;
Axis* active = nullptr;
int yieldNumber = 0, injectOnYield = 0;
void holdAndRelease();
void doYield() { if (++yieldNumber == injectOnYield) holdAndRelease(); }
#define Y doYield()
struct Motor {
  bool inBacklash = false, enabled = true, held = false, injectOnEnable = false;
  float frequency = 0;
  int calls = 0, disabledCalls = 0;
  void setMotionHold(bool value) { held = value; if (value) frequency = 0; }
  void setFrequencySteps(float value) { frequency = value; ++calls; }
  void enable(bool value) {
    enabled = value;
    if (!value) ++disabledCalls;
    if (injectOnEnable) { injectOnEnable = false; holdAndRelease(); }
  }
  int getDirection() { return 0; }
  int getTargetDistanceSteps() { return 1; }
  void setSlewing(bool) {}
  void setSynchronized(bool) {}
  void poll() {}
};
struct Axis {
  Motor* motor;
  bool motionHold = false, enabled = true;
  uint32_t motionHoldGeneration = 0;
  bool powerDownStandstill = true, poweredDown = false, powerDownOverride = false;
  unsigned long powerDownOverrideEnds = 0, powerDownTime = 0, powerDownDelay = 1;
  float scaleFreq = 1, baseFreq = 0, minFreq = 0, maxFreq = 0;
  float stepsPerMeasureValue = 1, freq = 0, slewFreq = 1, backlashFreq = 0;
  float slewAccelRateFs = 1, abortAccelRateFs = 1, homeRefineRate = 0;
  int axisNumber = 1, autoRate = AR_NONE, homingStage = HOME_NONE, homeSenseHandle = 0;
  bool commonMinMaxSense = false, gotoAborted = false, homeSuccessful = false;
  unsigned long homeTimeoutTime = 10000;
  struct { bool minLimitSensed = false, maxLimitSensed = false; } errors;
  void setMotionHold(bool hold);
  void setFrequency(float frequency);
  void poll();
  void updatePhysicalLimits() {}
  void autoSlewStop() {}
  void autoSlewAbort() {}
  bool motionError(int) { return false; }
  bool motorFault() { return false; }
  bool atTarget() { return false; }
  float getOriginOrTargetDistance() { return 1; }
  void setFrequencySlew(float value) { slewFreq = value; }
  void autoSlewHome(unsigned long) {}
};
void holdAndRelease() { active->setMotionHold(true); active->setMotionHold(false); }
''' + axis_methods + r'''
int main() {
  Motor m;
  Axis a;
  a.motor = &m;
  active = &a;
  a.setMotionHold(true);
  a.setFrequency(8);
  assert(m.frequency == 0 && m.calls == 1 && m.enabled && m.disabledCalls == 0);
  a.setMotionHold(false);
  a.setFrequency(8);
  assert(m.frequency == 8 && m.calls == 2);

  // 重新上电时发生保持切换，不能提交旧频率
  a.poweredDown = true;
  m.injectOnEnable = true;
  int calls = m.calls;
  a.setFrequency(20);
  assert(m.calls == calls && m.frequency == 0 && m.enabled);

  // 回零监控两次让出时发生保持切换，旧监控轮次不设置频率
  a.homingStage = HOME_FAST;
  a.autoRate = AR_RATE_BY_TIME_FORWARD;
  for (int turn = 1; turn <= 2; ++turn) {
    yieldNumber = 0;
    injectOnYield = turn;
    calls = m.calls;
    a.poll();
    assert(yieldNumber == turn && m.calls == calls && m.frequency == 0);
  }
  injectOnYield = 0;
  a.poll();
  assert(m.calls == calls + 1 && m.frequency > 0);
}
'''
    run(args.cxx, 'axis_motion_hold', axis_text)


if __name__ == '__main__':
    main()
