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
  bool softFault = false;
  bool hardFault = false;
  bool transmit = true;
  bool receive = true;
  uint32_t stoppedAt = 0;
  uint32_t lockedAt = 0;

  BrakeLink(bool native = false) {
    mount.init(false, false);
    sws.begin(native, true, true, now);
  }

  void advance(uint32_t duration) {
    const uint32_t until = now + duration;
    while (now < until) {
      now += 10;
      bool movingWasAllowed = mount.motionAllowed();
      MountBrakePolicy::Feedback sample = {driverReady, stopped, hardFault, softFault,
        uint8_t(stopped ? 1 : 0), now / 220 + 1, now / 220 * 220};
      mount.poll(now, sample, stopped, false, true);
      if (mount.storageRequest()) mount.storageComplete(mount.storageRequest(), true);
      if (movingWasAllowed && !mount.motionAllowed()) stoppedAt = now;
      const bool open = sws.released();
      sws.tick(now);
      if (sws.due(now)) {
        uint8_t ack;
        const char mode = sws.prepare(ack, now);
        char text[16] = {};
        if (transmit) mount.exchange(mode, sws.released(), ack, now, text);
        BrakeReply reply;
        if (receive && parseBrakeReply(text, reply)) sws.receive(reply, now);
        else sws.miss(now);
      }
      if (open && !sws.released()) lockedAt = now;
    }
  }
};

int main() {
  BrakeLink normal;
  normal.advance(12000);
  assert(normal.sws.released() && normal.mount.motionAllowed());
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

  for (bool reverse : {false, true}) {
    BrakeLink link;
    link.advance(12000);
    assert(link.mount.motionAllowed());
    link.transmit = reverse;
    link.receive = !reverse;
    link.advance(11000);
    assert(link.sws.lost() && !link.sws.released());
    assert(link.stoppedAt && link.lockedAt > link.stoppedAt);
    assert(!link.mount.driverShutdownRequired());
    link.transmit = link.receive = true;
    link.advance(8000);
    assert(!link.mount.motionAllowed());
    assert(link.sws.requestReset());
    link.advance(12000);
    assert(!link.sws.lost() && link.sws.released() && link.mount.motionAllowed());
  }

  BrakeLink native(true);
  native.driverReady = false;
  native.advance(10000);
  assert(native.sws.syncedOff() && native.mount.native());
  assert(!native.sws.due(native.now + 3600000));
  MountBrakePolicy reboot;
  reboot.init(true, true);
  assert(reboot.native() && reboot.motionAllowed());
  std::puts("PASS: startup, runtime off, offline manual release, both one-way outages, reset and native cold boot");
}
