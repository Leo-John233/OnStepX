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

  int unhex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  }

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
  required = !policy.native();
  axis1.setBrakeLeaseRequired(required);
  feedbackEnabled = required;
  axis1.setBrakeFeedbackEnabled(feedbackEnabled);
}

void Brake::begin() {
  if (!tasks.add(100, 0, true, 3, brakeWrapper, "RaBrake")) {
    policy.leaseFailure();
    DLF("ERR: Mount, brake task unavailable");
  }
}

bool Brake::command(char* reply, const char* parameter) {
  if (parameter[0] != 'b') return false;
  if (parameter[1] == 0 || parameter[2] == 0 || parameter[3] == 0 ||
      parameter[4] == 0 || parameter[5] != 0) return false;
  const char mode = parameter[1];
  const int hi = unhex(parameter[3]), lo = unhex(parameter[4]);
  if ((mode != 'A' && mode != 'D' && mode != 'H' && mode != 'X' && mode != 'R') ||
      (parameter[2] != '0' && parameter[2] != '1') || hi < 0 || lo < 0) return false;
  policy.exchange(mode, parameter[2] == '1', (hi << 4) | lo, millis(), reply);
  return true;
}

void Brake::poll() {
  const bool needsProtection = !policy.native();
  if (required != needsProtection) {
    required = needsProtection;
    axis1.setBrakeLeaseRequired(required);
    armed = false;
  }
  if (feedbackEnabled != needsProtection) {
    feedbackEnabled = needsProtection;
    axis1.setBrakeFeedbackEnabled(feedbackEnabled);
  }
  if (!needsProtection) return;

  BrakePolicy::Feedback sample = {false, false, false, false, 0xFF, 0, 0};
  if (needsProtection) {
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
                       goTo.state == GS_NONE && home.state == HS_NONE;
  // 驱动回读可能跨毫秒 使用采样完成后的时钟计算帧龄
  const uint32_t now = millis();
  policy.poll(now, sample, stopped, armed && axis1.brakeLeaseTripped(), axis1.isEnabled());

  if (policy.native()) {
    axis1.setBrakeLeaseRequired(false);
    axis1.setBrakeFeedbackEnabled(false);
    required = feedbackEnabled = armed = false;
    return;
  }

  if (policy.takeStop()) {
    stopMount();
    if (policy.faulted()) startupAuthority.requireHome();
    if (policy.hardStop()) {
      axis1.disarmBrakeLease();
      armed = false;
    }
  }
  if (policy.takeEnable()) {
    mount.enable(true);
    poweredDown = false;
  }
  // 失联时停止步进并保持电机 仅驱动故障允许提前去使能
  if (!poweredDown && (policy.driverShutdownRequired() || policy.softLockComplete(now))) {
    mount.enable(false);
    poweredDown = true;
  }
  if (policy.motionAllowed()) poweredDown = false;

  uint32_t anchor = 0;
  const bool gotAck = policy.takeAck(anchor);
  if (required && !policy.hardStop()) {
    if (policy.motionAllowed() && !armed) {
      armed = axis1.armBrakeLease(policy.leaseAnchor());
      if (!armed) policy.leaseFailure();
    } else if (armed && gotAck && (policy.motionAllowed() || policy.stopping())) {
      if (!axis1.renewBrakeLease(anchor)) { armed = false; policy.leaseFailure(); }
    }
  }
  if (armed && !policy.motionAllowed() && !policy.stopping()) {
    axis1.disarmBrakeLease();
    armed = false;
  }

  const uint8_t save = policy.storageRequest();
  if (save && !saving) {
    const uint32_t value = save == 2 ? modeOff : modeOn;
    const bool written = nv().kv().put(modeKey, value) == KvPartition::Status::Ok;
    const bool committed = written && (!nv().device().hasCommit() ||
                           nv().device().commit() == NvDevice::IoStatus::Ok);
    if (!committed) policy.storageComplete(save, false);
    else { saving = true; savingMode = save; }
  }
  if (saving && nv().device().commitDone()) {
    policy.storageComplete(savingMode, true);
    saving = false;
  }
}
#endif
