// 使用两端真实状态机验证串口往返 由测试提供时钟和驱动反馈
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <initializer_list>

#define BrakePolicy MountBrakePolicy
#include "../../src/telescope/mount/brake/BrakePolicy.h"
#undef BrakePolicy
#include "extensions/brake/Protocol.h"

struct BrakeLink {
  MountBrakePolicy mount;
  BrakePolicy sws;
  uint32_t now = 0;
  bool stopped = true;
  bool driverReady = true;
  bool driverEnabled = true;
  bool softFault = false;
  bool hardFault = false;
  bool transmit = true;
  bool receive = true;
  bool dropNextReply = false;
  bool identityLost = false;
  uint8_t persistedMode = 0;
  uint32_t stoppedAt = 0;
  uint32_t lockedAt = 0;
  uint32_t lastRequestAt = 0;
  uint32_t lastRequestAtStop = 0;
  uint32_t lastReplyAt = 0;
  uint32_t lastModeAt = 0;
  char lastMode = '?';
  static constexpr uint32_t transactionTimeout = 200;

  BrakeLink(bool native = false) {
    mount.init(false, false);
    sws.begin(native, !native, now);
  }

  uint32_t replyTimeoutAt = 0;

  void pollMount() {
    const bool movingWasAllowed = mount.motionAllowed();
    const MountBrakePolicy::Feedback sample = {mount.feedbackNeeded() && driverReady, stopped, hardFault, softFault,
      uint8_t(stopped ? 1 : 0), now / 220 + 1, now / 220 * 220};
    mount.poll(now, sample, stopped, driverEnabled);
    mount.takeStop();
    if (mount.takeEnable()) driverEnabled = true;
    if (mount.driverShutdownRequired() || mount.softLockComplete(now)) driverEnabled = false;
    if (const auto save = mount.storageRequest()) {
      persistedMode = save;
      mount.storageComplete(save, true);
    }
    if (movingWasAllowed && !mount.motionAllowed()) {
      stoppedAt = now;
      lastRequestAtStop = lastRequestAt;
    }
  }

  void exchange() {
    const char mode = sws.prepare(now);
    char text[5] = {};
    if (transmit) {
      lastRequestAt = now;
      if (lastMode != mode) { lastMode = mode; lastModeAt = now; }
      mount.exchange(mode, sws.released(), now, text);
    }
    BrakeReply reply;
    if (receive && !dropNextReply && parseBrakeReply(text, reply)) {
      lastReplyAt = now;
      sws.receive(reply, now);
    } else {
      dropNextReply = false;
      replyTimeoutAt = now + transactionTimeout;
    }
  }

  void advance(uint32_t duration) {
    const uint32_t until = now + duration;
    while (now < until) {
      now += 10;
      pollMount();
      const bool wasReleased = sws.released();
      if (replyTimeoutAt == now) {
        sws.miss(now);
        replyTimeoutAt = 0;
      }
      sws.tick(now, identityLost);
      if (!replyTimeoutAt && !identityLost && sws.due(now)) exchange();
      if (wasReleased && !sws.released()) lockedAt = now;
    }
  }
};

int main() {
  BrakeReply reply;
  assert(parseBrakeReply("1101", reply) && reply.target && reply.status == 1 && reply.driver == 1);
  assert(!parseBrakeReply("011101", reply));

  BrakeLink normal;
  normal.advance(12000);
  assert(normal.sws.released() && normal.mount.motionAllowed());
  normal.dropNextReply = true;
  normal.advance(3500);
  assert(!normal.dropNextReply && normal.sws.released() && normal.mount.motionAllowed());
  normal.sws.setProtection(false);
  normal.advance(8000);
  assert(!normal.sws.released() && !normal.mount.motionAllowed());
  normal.sws.unlockManually();
  normal.transmit = false;
  normal.advance(10000);
  assert(normal.sws.released() && !normal.mount.motionAllowed());

  BrakeLink fault;
  fault.advance(12000);
  fault.stopped = false;
  fault.softFault = true;
  fault.advance(3000);
  assert(!fault.mount.motionAllowed() && fault.sws.released());
  fault.stopped = true;
  fault.advance(4500);
  assert(!fault.sws.released() && fault.mount.softLockComplete(fault.now));

  BrakeLink hard;
  hard.advance(12000);
  hard.stopped = false;
  hard.hardFault = true;
  hard.advance(3000);
  assert(!hard.mount.motionAllowed() && hard.mount.hardStop() && !hard.sws.released());
  assert(hard.mount.driverShutdownRequired());
  assert(!hard.driverEnabled);
  hard.sws.unlockManually();
  hard.advance(1500);
  assert(hard.sws.released() && hard.mount.motionAllowed() && !hard.mount.feedbackNeeded());
  assert(!hard.mount.driverShutdownRequired() && !hard.mount.faulted());
  assert(hard.driverEnabled);

  for (const bool oneWay : {false, true}) {
    BrakeLink link;
    link.advance(12000);
    assert(link.mount.motionAllowed());
    link.stopped = false;
    link.transmit = oneWay;
    link.receive = false;
    const uint32_t lastReply = link.lastReplyAt;
    link.advance(7000);
    assert(link.sws.lost() && !link.sws.released());
    assert(link.stoppedAt && link.lockedAt > link.stoppedAt);
    assert(link.stoppedAt - link.lastRequestAtStop == 3000);
    assert(link.lockedAt - lastReply >= 4000);
    assert(!link.mount.driverShutdownRequired());
    std::printf("%s outage: STEP hold %lu ms after last request, brake lock %lu ms after last reply\n",
                oneWay ? "One-way" : "Full",
                static_cast<unsigned long>(link.stoppedAt - link.lastRequestAtStop),
                static_cast<unsigned long>(link.lockedAt - lastReply));
    link.stopped = true;
    link.transmit = link.receive = true;
    link.advance(8000);
    assert(!link.mount.motionAllowed());
    assert(link.sws.requestReset());
    link.advance(12000);
    assert(!link.sws.lost() && link.sws.released() && link.mount.motionAllowed());
  }

  BrakeLink identity;
  identity.advance(12000);
  const auto lastRequest = identity.lastRequestAt;
  identity.identityLost = true;
  identity.advance(5000);
  assert(identity.lastRequestAt == lastRequest && !identity.mount.motionAllowed() && identity.sws.lost());
  assert(identity.lockedAt > identity.stoppedAt && !identity.mount.driverShutdownRequired());

  BrakeLink native(true);
  native.driverReady = false;
  native.advance(10000);
  assert(native.sws.syncedOff() && native.mount.native());
  assert(!native.sws.due(native.now + 3600000));
  MountBrakePolicy reboot;
  reboot.init(true, true);
  assert(reboot.native() && reboot.motionAllowed());

  // 从已保存 OFF 的主控重新启用 SWS 时仍须等待驱动健康
  BrakeLink reenabled;
  reenabled.mount.init(true, true);
  reenabled.driverReady = false;
  reenabled.advance(1500);
  assert(!reenabled.sws.released() && !reenabled.mount.motionAllowed());
  reenabled.driverReady = true;
  reenabled.advance(12000);
  assert(reenabled.sws.released() && reenabled.mount.motionAllowed());
  BrakeLink bare;
  bare.driverReady = false;
  bare.advance(4000);
  assert(bare.sws.status() == 6 && !bare.sws.fault() && !bare.mount.feedbackNeeded());
  bare.sws.unlockManually();
  bare.advance(240);
  assert(bare.sws.released() && bare.mount.motionHeld() && !bare.mount.feedbackNeeded());
  bare.advance(1000);
  assert(bare.sws.released() && bare.mount.motionAllowed() && !bare.mount.feedbackNeeded());
  assert(bare.persistedMode == 0);
  bare.stopped = false;
  bare.sws.setProtection(true);
  bare.advance(2500);
  assert(bare.sws.released() && bare.mount.motionHeld());
  bare.stopped = true;
  bare.advance(3500);
  assert(!bare.sws.released() && bare.sws.status() == 6);
  bare.receive = false;
  bare.advance(6500);
  assert(bare.sws.lost() && !bare.mount.faulted());
  bare.receive = true;
  bare.advance(2000);
  assert(bare.sws.status() == 6 && !bare.sws.lost() && !bare.mount.feedbackNeeded());

  BrakeLink manual;
  manual.sws.unlockManually();
  manual.advance(1500);
  assert(manual.mount.motionAllowed() && manual.sws.released());
  assert(manual.persistedMode == 0);
  manual.stopped = false;
  manual.transmit = manual.receive = false;
  manual.advance(3500);
  assert(manual.sws.released() && manual.mount.motionHeld() && !manual.mount.driverShutdownRequired());
  manual.transmit = manual.receive = true;
  manual.advance(3000);
  assert(manual.mount.motionAllowed() && manual.sws.released());
  manual.sws.setProtection(true);
  manual.advance(1200);
  assert(manual.lastMode == 'A' && manual.mount.motionHeld() && manual.sws.released());
  manual.stopped = true;
  manual.advance(4500);
  assert(manual.mount.motionAllowed() && manual.sws.released() && manual.mount.feedbackNeeded());

  // 已松闸的自动模式转手动时 GPIO5 持续为 HIGH
  const auto lastLock = manual.lockedAt;
  manual.sws.unlockManually();
  manual.advance(1500);
  assert(manual.mount.motionAllowed() && manual.sws.released() && manual.lockedAt == lastLock);
  manual.stopped = false;
  manual.sws.setProtection(false);
  manual.advance(1200);
  assert(manual.lastMode == 'D' && manual.mount.motionHeld() && manual.sws.released());
  manual.stopped = true;
  manual.advance(3500);
  assert(manual.mount.motionHeld() && !manual.sws.released());

  BrakeLink returning;
  returning.sws.unlockManually();
  returning.advance(1500);
  assert(returning.mount.motionAllowed());
  returning.stopped = false;
  returning.receive = false;
  returning.advance(2500);
  assert(returning.sws.manual() && returning.sws.released());
  returning.sws.setProtection(true);
  returning.advance(6000);
  assert(returning.sws.lost() && !returning.sws.released());
  assert(returning.stoppedAt && returning.lockedAt > returning.stoppedAt);
  assert(!returning.mount.driverShutdownRequired());

  BrakeLink offFromManual;
  offFromManual.driverReady = false;
  offFromManual.sws.unlockManually();
  offFromManual.advance(1500);
  assert(offFromManual.mount.motionAllowed());
  offFromManual.stopped = false;
  offFromManual.sws = BrakePolicy{};
  offFromManual.sws.begin(true, false, offFromManual.now);
  offFromManual.advance(1200);
  assert(!offFromManual.sws.syncedOff() && offFromManual.sws.released() && offFromManual.mount.motionHeld());
  offFromManual.stopped = true;
  offFromManual.advance(4000);
  assert(offFromManual.sws.syncedOff() && offFromManual.mount.native() && offFromManual.persistedMode == 2);
  std::puts("PASS: automatic protection, manual interlocks, fixed-port recovery, stop-before-lock and native OFF");
}
