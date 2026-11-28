#include "Brake.h"

Brake brake;

#ifdef RA_BRAKE_CONTROL_PRESENT

#include "../Mount.h"
#include "../goto/Goto.h"
#include "../guide/Guide.h"
#include "../home/Home.h"
#include "../startupAuthority/StartupAuthority.h"
#include "../../../lib/nv/Nv.h"
#include "../../../lib/tasks/OnTask.h"

namespace {
  const uint32_t modeOn = 0x52414231UL, modeOff = 0x52414230UL;
  const char* modeKey = "RA_BRAKE_MODE";

  void brakeWrapper() { brake.poll(); }

  // 沿用限位保护的原生停机路径
  void stopMount() {
    home.abort();
    #if GOTO_FEATURE == ON
      goTo.abort(true);
    #endif
    guide.stopAxis1(GA_BREAK, true);
    guide.stopAxis2(GA_BREAK, true);
    mount.tracking(false);
  }
}

void Brake::init() {
  uint32_t value = 0;
  const bool valid = nv().kv().get(modeKey, value) == KvPartition::Status::Ok &&
                     (value == modeOn || value == modeOff);
  policy.init(valid && value == modeOff, valid);
  axis1.setMotionHold(policy.motionHeld());
  feedbackEnabled = policy.feedbackNeeded();
  axis1.setBrakeFeedbackEnabled(feedbackEnabled);
}

void Brake::begin() {
  if (!tasks.add(100, 0, true, 3, brakeWrapper, "RaBrake")) {
    policy.supervisionFailed();
    axis1.setMotionHold(true);
    startupAuthority.requireHome();
    stopMount();
    DLF("ERR: Mount, brake task unavailable");
  }
}

bool Brake::command(char* reply, const char* parameter) {
  if (parameter[0] != 'b' || !parameter[1] || !parameter[2] || parameter[3]) return false;
  const char mode = parameter[1];
  if ((mode != 'A' && mode != 'D' && mode != 'H' && mode != 'X' && mode != 'R') ||
      (parameter[2] != '0' && parameter[2] != '1')) return false;
  policy.exchange(mode, parameter[2] == '1', millis(), reply);
  return true;
}

void Brake::poll() {
  const bool feedbackNeeded = policy.feedbackNeeded();
  if (feedbackEnabled != feedbackNeeded) {
    axis1.setBrakeFeedbackEnabled(feedbackNeeded);
    feedbackEnabled = feedbackNeeded;
  }
  if (policy.native()) return;
  BrakePolicy::Feedback sample{};
  if (feedbackNeeded) {
    const DriverFeedback f = axis1.getBrakeFeedback();
    const DriverStatus& s = f.status;
    sample.valid = f.valid;
    sample.standstill = s.standstill;
    sample.hardFault = s.outputA.shortToGround || s.outputB.shortToGround || s.overTemperature;
    sample.softFault = s.overTemperatureWarning ||
                       (!s.standstill && (s.outputA.openLoad || s.outputB.openLoad));
    sample.flags = (s.standstill ? 1 : 0) | (s.outputA.openLoad ? 2 : 0) |
                   (s.outputB.openLoad ? 4 : 0) | (s.outputA.shortToGround ? 8 : 0) |
                   (s.outputB.shortToGround ? 16 : 0) | (s.overTemperature ? 32 : 0) |
                   (s.overTemperatureWarning ? 64 : 0) | (s.fault ? 128 : 0);
    sample.generation = f.generation;
    sample.sampledAt = f.sampledAtMs;
  }
  const bool stopped = !mount.isTracking() && !mount.isSlewing() && guide.state == GU_NONE &&
                       goTo.state == GS_NONE && home.state == HS_NONE &&
                       axis1.getFrequencySteps() == 0.0F && axis2.getFrequencySteps() == 0.0F;
  // 驱动回读可能跨毫秒 使用采样完成后的时钟计算帧龄
  const uint32_t now = millis();
  policy.poll(now, sample, stopped, axis1.isEnabled());
  if (policy.motionHeld()) axis1.setMotionHold(true);
  if (feedbackEnabled && !policy.feedbackNeeded()) {
    axis1.setBrakeFeedbackEnabled(false);
    feedbackEnabled = false;
  }
  if (policy.native()) {
    axis1.setMotionHold(false);
    return;
  }

  if (policy.takeStop()) {
    if (policy.faulted()) startupAuthority.requireHome();
    stopMount();
  }
  if (policy.takeEnable()) mount.enable(true);
  if (!policy.motionHeld()) axis1.setMotionHold(false);
  // 链路故障保留使能 硬驱动故障立即去使能 软故障等待落闸确认
  if ((policy.driverShutdownRequired() || policy.softLockComplete(now)) &&
      (axis1.isEnabled() || axis2.isEnabled())) {
    mount.enable(false);
  }

  const uint8_t save = policy.storageRequest();
  if (save && !savingMode) {
    const uint32_t value = save == 2 ? modeOff : modeOn;
    const bool written = nv().kv().put(modeKey, value) == KvPartition::Status::Ok;
    const bool committed = written && (!nv().device().hasCommit() ||
                           nv().device().commit() == NvDevice::IoStatus::Ok);
    if (!committed) policy.storageComplete(save, false);
    else savingMode = save;
  }
  if (savingMode && nv().device().commitDone()) {
    policy.storageComplete(savingMode, true);
    savingMode = 0;
  }
}
#endif
