#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "../../src/telescope/mount/brake/BrakePolicy.h"

struct Rig {
  BrakePolicy policy;
  BrakePolicy::Feedback feedback{true, true, false, false, 1, 0, 0};
  bool stopped = true, enabled = true;
  uint32_t now;
  char reply[5] = {};

  explicit Rig(bool storedOff = false, bool valid = true, uint32_t start = 0) : now(start) {
    policy.init(storedOff, valid);
    feedback.sampledAt = start;
  }

  void send(char mode, bool pin) {
    policy.exchange(mode, pin, now, reply);
    assert(std::strlen(reply) == 4);
  }

  void tick(uint32_t elapsed, bool newFrame = true) {
    now += elapsed;
    if (newFrame) { ++feedback.generation; feedback.sampledAt = now; }
    policy.poll(now, feedback, stopped, enabled);
    assert(policy.motionHeld() != policy.motionAllowed());
  }

  void ready() {
    send('A', false);
    tick(0);
    assert(policy.takeStop());
    tick(250);
    tick(250);
    send('A', false);
    assert(reply[0] == '1' && !policy.motionAllowed());
    send('A', true);
    tick(250);
    send('A', true);
    assert(std::strcmp(reply, "1101") == 0 && policy.motionAllowed());
  }
};

void startup() {
  Rig r;
  r.enabled = false;
  r.send('A', true);
  assert(std::strcmp(r.reply, "02FF") == 0);
  r.tick(0);
  r.tick(249);
  assert(!r.policy.takeEnable());
  r.tick(1);
  assert(r.policy.takeEnable());
  r.enabled = true;
  r.tick(1);
  r.tick(499);
  r.send('A', true);
  assert(r.reply[0] == '0' && !r.policy.motionAllowed());
  r.tick(1);
  r.send('A', true);
  assert(r.reply[0] == '1');
  // 接到首次松闸应答前就已报告的 HIGH 不能算作这次执行确认
  r.tick(250);
  assert(!r.policy.motionAllowed());
  r.send('A', true);
  r.tick(249);
  r.send('A', true);
  assert(!r.policy.motionAllowed());
  r.tick(1);
  assert(r.policy.motionAllowed());

  Rig one;
  one.send('A', false);
  one.tick(0);
  one.tick(250, false);
  one.tick(250, false);
  one.tick(250, false);
  one.send('A', false);
  assert(one.reply[0] == '0' && !one.policy.driverShutdownRequired());
  one.tick(1, false);
  one.send('A', false);
  assert(std::strcmp(one.reply, "03FF") == 0 && one.policy.driverShutdownRequired());
}

void modeChanges() {
  Rig r;
  r.ready();
  r.stopped = r.feedback.standstill = false;
  r.send('D', true);
  assert(!r.policy.motionAllowed());
  r.tick(0);
  assert(r.policy.takeStop() && !r.policy.faulted());
  r.tick(500);
  r.send('D', true);
  assert(r.reply[0] == '1');
  r.stopped = r.feedback.standstill = true;
  r.tick(100);
  r.tick(249);
  r.send('D', true);
  assert(r.reply[0] == '1');
  r.tick(1);
  r.send('D', true);
  assert(r.reply[0] == '0');
  r.send('D', false);
  r.tick(250);
  r.send('D', false);
  assert(r.reply[1] == '0' && !r.policy.motionAllowed());
  r.send('H', true);
  assert(r.policy.takeStop() && r.reply[0] == '1');
  r.tick(249);
  assert(!r.policy.motionAllowed());
  r.tick(1);
  r.send('H', true);
  assert(r.reply[1] == '1' && r.policy.motionAllowed());
}

void softFault() {
  Rig r;
  r.ready();
  r.stopped = r.feedback.standstill = false;
  r.feedback.softFault = true;
  r.tick(1);
  r.send('A', true);
  assert(r.policy.takeStop() && r.policy.motionHeld() && !r.policy.hardStop());
  assert(r.reply[0] == '1' && r.reply[1] == '2');
  r.tick(500);
  r.stopped = r.feedback.standstill = true;
  r.tick(1);
  r.tick(249);
  r.send('A', true);
  assert(r.reply[0] == '1' && !r.policy.softLockComplete(r.now));
  r.tick(1);
  r.send('A', false);
  assert(r.reply[0] == '0' && r.reply[1] == '3');
  r.tick(250);
  assert(!r.policy.softLockComplete(r.now));
  r.send('A', false);
  r.tick(249);
  r.send('A', true);
  r.tick(1);
  assert(!r.policy.softLockComplete(r.now));
  r.send('A', false);
  r.tick(249);
  r.send('A', false);
  assert(!r.policy.softLockComplete(r.now));
  r.tick(1);
  assert(r.policy.softLockComplete(r.now) && !r.policy.driverShutdownRequired());
  r.send('R', false);
  r.tick(0, false);
  assert(r.policy.faulted());
}

void hardFaultAndReset() {
  Rig r;
  r.ready();
  r.stopped = r.feedback.standstill = false;
  r.feedback.hardFault = true;
  r.feedback.flags = 0xA8;
  r.tick(1);
  r.send('A', true);
  assert(std::strcmp(r.reply, "03A8") == 0 && r.policy.takeStop());
  assert(r.policy.motionHeld() && r.policy.hardStop() && r.policy.driverShutdownRequired());
  r.enabled = false;
  r.feedback.hardFault = false;
  r.feedback.flags = 1;
  r.stopped = r.feedback.standstill = true;
  r.tick(1);
  r.tick(500);
  r.send('R', true);
  r.tick(0, false);
  assert(r.policy.faulted());
  r.send('R', false);
  r.tick(249);
  r.send('R', false);
  r.tick(0, false);
  assert(r.policy.faulted() && !r.policy.takeEnable());
  r.tick(1);
  assert(r.policy.faulted());
  r.send('R', false);
  r.tick(0, false);
  assert(!r.policy.faulted() && r.policy.takeEnable() && r.policy.motionHeld());
  r.enabled = true;
  r.tick(1);
  r.send('R', false);
  r.tick(500);
  r.send('R', false);
  assert(r.reply[0] == '1' && r.reply[1] == '0');
  r.send('R', true);
  r.tick(250);
  r.send('R', true);
  assert(std::strcmp(r.reply, "1101") == 0 && r.policy.motionAllowed() && !r.policy.takeStop());
}

void linkLoss() {
  Rig r(false, true, UINT32_MAX - 850);
  r.ready();
  for (int i = 0; i < 3; ++i) {
    r.tick(700);
    r.send('A', true);
    assert(r.policy.motionAllowed());
  }
  for (int i = 0; i < 4; ++i) r.tick(700);
  r.tick(199);
  assert(r.policy.motionAllowed());
  r.tick(1);
  assert(r.policy.motionHeld() && r.policy.takeStop() && !r.policy.driverShutdownRequired());
  r.send('A', true);
  assert(r.reply[0] == '0' && r.reply[1] == '4');
  r.send('A', false);
  r.tick(500);
  assert(r.policy.faulted() && !r.policy.motionAllowed());
  r.feedback.hardFault = true;
  r.tick(1);
  r.send('A', false);
  assert(r.reply[1] == '3' && r.policy.driverShutdownRequired());

  Rig late;
  late.ready();
  late.now += 3000;
  late.send('A', true);
  assert(late.reply[0] == '1' && late.reply[1] == '2' && !late.policy.motionAllowed());
  late.tick(0);
  late.send('A', true);
  assert(late.reply[0] == '0' && late.reply[1] == '4' && late.policy.takeStop());

  Rig restarted;
  restarted.ready();
  restarted.send('A', false);
  assert(restarted.reply[0] == '0' && !restarted.policy.motionAllowed());
  restarted.tick(1);
  restarted.send('A', true);
  assert(restarted.reply[0] == '0' && restarted.reply[1] == '4' && !restarted.policy.driverShutdownRequired());
}

void persistence() {
  Rig cold(false, false);
  cold.feedback.valid = false;
  cold.send('X', true);
  cold.tick(0);
  cold.send('X', true);
  cold.tick(250);
  assert(!cold.policy.storageRequest() && cold.policy.motionHeld());
  cold.send('X', true);
  cold.tick(249);
  assert(!cold.policy.storageRequest());
  cold.tick(1);
  assert(cold.policy.storageRequest() == 2 && !cold.policy.native());
  cold.tick(500);
  cold.send('X', true);
  assert(cold.reply[1] != '5');
  cold.policy.storageComplete(2, true);
  cold.tick(0);
  cold.send('X', true);
  assert(std::strcmp(cold.reply, "15FF") == 0 && !cold.policy.storageRequest());

  Rig reboot(true, true);
  reboot.tick(60000);
  assert(reboot.policy.native() && reboot.policy.motionAllowed());
  Rig unknown(true, false);
  assert(!unknown.policy.native() && unknown.policy.motionHeld());

  Rig active;
  active.ready();
  active.stopped = active.feedback.standstill = false;
  active.send('X', true);
  active.tick(0);
  active.tick(751, false);
  active.send('X', true);
  active.tick(500, false);
  assert(active.policy.driverShutdownRequired() && !active.policy.storageRequest() && !active.policy.native());
  active.stopped = active.feedback.standstill = true;
  active.tick(1);
  active.tick(250);
  active.send('X', true);
  active.send('X', true);
  active.tick(250);
  assert(active.policy.storageRequest() == 2);
  active.policy.storageComplete(2, false);
  active.send('X', true);
  assert(active.reply[1] != '5' && !active.policy.native());

  // 从原生模式重新启用时 必须先保存保护模式 并重新取得健康和引脚确认
  reboot.send('A', false);
  assert(reboot.reply[0] == '0' && !reboot.policy.motionAllowed());
  reboot.tick(0);
  reboot.tick(250);
  assert(reboot.policy.storageRequest() == 1);
  reboot.tick(250);
  reboot.send('A', false);
  assert(reboot.reply[0] == '0' && reboot.policy.motionHeld());
  reboot.policy.storageComplete(1, true);
  reboot.tick(1);
  reboot.send('A', false);
  assert(reboot.reply[0] == '1');
  reboot.tick(250);
  assert(reboot.policy.motionHeld());
  reboot.send('A', true);
  reboot.tick(250);
  assert(reboot.policy.motionAllowed() && !reboot.policy.native() && !reboot.policy.storageRequest());
}

void missingDriver() {
  Rig r(false, false, UINT32_MAX - 1000);
  r.enabled = r.feedback.valid = false;
  r.tick(0);
  r.tick(1999);
  assert(r.policy.feedbackNeeded() && r.policy.motionHeld() && !r.policy.faulted());
  r.tick(1);
  assert(!r.policy.feedbackNeeded() && r.policy.motionHeld() && !r.policy.faulted());
  for (const char mode : "ADR") {
    if (!mode) break;
    r.send(mode, mode == 'H');
    assert(std::strcmp(r.reply, "06FF") == 0);
    r.tick(3100);
    assert(!r.policy.feedbackNeeded() && r.policy.motionHeld());
    assert(!r.policy.faulted() && !r.policy.takeStop() && !r.policy.takeEnable());
  }
  // 已停检时不消费新反馈 直到编译关闭模式完成持久化
  r.feedback.valid = true;
  r.tick(250);
  r.send('A', false);
  assert(std::strcmp(r.reply, "06FF") == 0);
  r.send('X', true);
  r.tick(0);
  assert(!r.policy.feedbackNeeded() && r.policy.motionHeld());
  r.send('X', true);
  assert(std::strcmp(r.reply, "12FF") == 0);
  r.send('X', true);
  r.tick(250);
  assert(r.policy.storageRequest() == 2 && !r.policy.native());
  r.policy.storageComplete(2, true);
  r.tick(0);
  r.send('X', true);
  assert(std::strcmp(r.reply, "15FF") == 0 && r.policy.native() && !r.policy.feedbackNeeded());

  Rig delayed;
  delayed.feedback.valid = false;
  delayed.send('A', false);
  delayed.tick(0);
  assert(delayed.policy.takeStop());
  delayed.tick(3200);
  delayed.send('A', false);
  assert(std::strcmp(delayed.reply, "06FF") == 0 && !delayed.policy.faulted());
}

void manualBypass() {
  Rig bare(false, false);
  bare.feedback.valid = false;
  bare.enabled = false;
  bare.tick(0);
  bare.tick(2000);
  bare.send('H', false);
  assert(std::strcmp(bare.reply, "12FF") == 0 && bare.policy.motionHeld());
  assert(bare.policy.takeStop() && !bare.policy.feedbackNeeded() && !bare.policy.faulted());
  bare.tick(500);
  assert(bare.policy.motionHeld() && !bare.policy.takeEnable());
  bare.send('H', true);
  bare.tick(249);
  assert(bare.policy.motionHeld());
  bare.tick(1);
  assert(bare.policy.motionAllowed() && bare.policy.takeEnable() && !bare.policy.storageRequest());
  bare.send('H', false);
  assert(bare.policy.motionHeld() && bare.policy.takeStop());

  Rig fault;
  fault.ready();
  fault.feedback.hardFault = true;
  fault.tick(1);
  assert(fault.policy.driverShutdownRequired());
  fault.enabled = false;
  fault.send('H', true);
  assert(!fault.policy.faulted() && !fault.policy.driverShutdownRequired() && fault.policy.takeStop());
  fault.tick(250);
  assert(fault.policy.motionAllowed() && fault.policy.takeEnable() && !fault.policy.feedbackNeeded());

  Rig offline;
  offline.ready();
  offline.tick(3000);
  assert(offline.policy.faulted() && offline.policy.motionHeld());
  offline.send('H', true);
  assert(!offline.policy.faulted() && offline.policy.takeStop());
  offline.tick(250);
  assert(offline.policy.motionAllowed());
  offline.tick(2749);
  assert(offline.policy.motionAllowed());
  offline.tick(1);
  assert(offline.policy.motionHeld() && offline.policy.takeStop() && !offline.policy.driverShutdownRequired());
  offline.send('H', true);
  offline.tick(249);
  assert(offline.policy.motionHeld());
  offline.tick(1);
  assert(offline.policy.motionAllowed());
  offline.stopped = false;
  offline.feedback.hardFault = true;
  offline.send('A', true);
  assert(offline.policy.motionHeld() && offline.reply[0] == '1');
  offline.tick(0);
  offline.send('A', true);
  assert(offline.policy.takeStop() && offline.reply[0] == '1' && !offline.policy.driverShutdownRequired());
  offline.stopped = true;
  offline.tick(1);
  offline.send('A', true);
  assert(offline.reply[0] == '0' && offline.reply[1] == '3' && offline.policy.driverShutdownRequired());
}

int main() {
  startup();
  modeChanges();
  softFault();
  hardFaultAndReset();
  linkLoss();
  persistence();
  missingDriver();
  manualBypass();
  std::puts("brake policy: PASS");
}
