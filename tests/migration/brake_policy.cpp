#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include "../../src/telescope/mount/brake/BrakePolicy.h"

struct Rig {
  BrakePolicy policy;
  BrakePolicy::Feedback f{true, true, false, false, 1, 0, 0};
  uint32_t now = 0;
  uint8_t ack = 0;
  bool level = false, localStopped = true, driveEnabled = true, enableRequested = false;
  char reply[7]{};

  explicit Rig(bool off = false, bool valid = false) { policy.init(off, valid); }

  void send(char mode, bool resync = false) {
    policy.exchange(mode, level, resync ? 0 : ack, now, reply);
    unsigned token = 0;
    std::sscanf(reply, "%2x", &token);
    ack = static_cast<uint8_t>(token);
    level = reply[2] == '1';
  }

  void step(uint32_t duration, bool save = true) {
    for (uint32_t i = 0; i < duration; i += 100) {
      now += 100;
      if (now % 200 == 0) { ++f.generation; f.sampledAt = now; }
      policy.poll(now, f, localStopped, false, driveEnabled);
      enableRequested |= policy.takeEnable();
      if (save && policy.storageRequest()) policy.storageComplete(policy.storageRequest(), true);
    }
  }

  void autoReady() {
    send('A', true);
    step(1500);
    send('A');
    step(1500);
    send('A');
    step(1500);
    send('A');
    step(500);
    assert(policy.motionAllowed());
    assert(level);
  }
};

int main() {
  // 冷启动驱动不可用时仍可安全保存编译关闭模式
  Rig off;
  off.f.valid = false;
  off.send('X', true);
  off.step(1500);
  assert(!off.policy.motionAllowed());
  off.send('X');
  off.step(1500);
  off.send('X');
  off.step(1500);
  off.send('X');
  off.step(500);
  assert(off.policy.motionAllowed() && off.policy.native() && off.level);
  Rig reboot(true, true);
  assert(reboot.policy.native() && reboot.policy.motionAllowed());

  // A 首次确认前不能松闸 健康和输出确认后才允许运动
  Rig a;
  a.send('A', true);
  a.step(1000);
  assert(!a.level && !a.policy.motionAllowed());
  a.step(500); a.send('A'); a.step(1500); a.send('A');
  assert(a.level && !a.policy.motionAllowed());
  a.step(1500); a.send('A'); a.step(500);
  assert(a.policy.motionAllowed());

  // 单帧停稳反馈重复轮询不能累计出第二帧或连续健康时间
  Rig one;
  one.send('A', true); one.step(100); one.send('A');
  one.f.generation = 1; one.f.sampledAt = one.now;
  for (uint32_t offset : {0U, 250U, 500U, 750U}) {
    one.policy.poll(one.f.sampledAt + offset, one.f, true, false, true);
    assert(!one.policy.storageRequest() && !one.policy.motionAllowed());
  }

  // 驱动关闭时先请求使能 重新积累健康反馈后才能松闸
  Rig drive;
  drive.driveEnabled = false;
  drive.send('A', true); drive.step(1500); drive.send('A'); drive.step(1500); drive.send('A');
  assert(drive.enableRequested && !drive.level && !drive.policy.motionAllowed());
  drive.driveEnabled = true;
  drive.step(200);
  // 即使停稳已确认 同一帧也不能单凭经过 500 毫秒完成健康确认
  drive.now += 500;
  drive.policy.poll(drive.now, drive.f, true, false, true);
  drive.send('A');
  assert(!drive.level);
  drive.step(600); drive.send('A');
  assert(drive.level && !drive.policy.motionAllowed());
  drive.step(1500); drive.send('A'); drive.step(500);
  assert(drive.policy.motionAllowed());

  // 未收到应答时不推进令牌和租约
  char previous[7]; std::strcpy(previous, a.reply);
  uint32_t anchor = 0;
  assert(a.policy.takeAck(anchor));
  a.step(300);
  a.send('A', true);
  assert(std::strcmp(previous, a.reply) == 0);
  assert(!a.policy.takeAck(anchor));

  // 关闭保护先停机 两次新鲜 ST 后才下达锁定
  a.localStopped = false; a.f.standstill = false;
  a.send('D'); a.step(1000);
  assert(!a.policy.motionAllowed());
  a.send('D');
  assert(a.level);
  a.localStopped = true; a.f.standstill = true;
  a.step(500); a.send('D');
  assert(!a.level);
  a.step(1500); a.send('D'); a.step(500);
  assert(!a.policy.motionAllowed() && !a.level);

  // 持续预警不能阻止停稳判定 但恢复需要重新确认
  Rig soft; soft.autoReady();
  soft.localStopped = false; soft.f.standstill = false; soft.f.softFault = true;
  soft.step(100); soft.send('A');
  assert(soft.level && !soft.policy.motionAllowed());
  soft.localStopped = true; soft.f.standstill = true;
  soft.step(500); soft.send('A');
  assert(!soft.level);
  soft.step(1500); soft.send('A'); soft.step(500);
  assert(soft.policy.softLockComplete(soft.now));
  assert(!soft.policy.motionAllowed());
  soft.send('R'); soft.step(500);
  assert(!soft.policy.motionAllowed() && !soft.level);

  // 单向断链按被确认帧发送时刻失效 重连不能直接恢复运动
  Rig link; link.autoReady();
  uint32_t confirmed = 0;
  assert(link.policy.takeAck(confirmed));
  link.step(4000);
  assert(!link.policy.motionAllowed() && !link.policy.driverShutdownRequired());
  link.step(7000);
  link.send('A', true);
  assert(link.reply[2] == '0' && link.reply[3] == '4');
  link.step(500); link.send('A'); link.step(500);
  link.send('R'); link.step(500);
  link.send('A'); link.step(1500); link.send('A'); link.step(1500);
  link.send('A'); link.step(500);
  assert(link.policy.motionAllowed());

  // 硬故障立即请求锁定并阻止动作
  Rig hard; hard.autoReady();
  hard.localStopped = false; hard.f.standstill = false; hard.f.hardFault = true;
  hard.step(100); hard.send('A', true);
  assert(!hard.level && !hard.policy.motionAllowed() && hard.policy.driverShutdownRequired());

  // 读失败保留同一代快照 750 毫秒仍可用 超过后必须跳闸
  Rig recovered; recovered.autoReady(); recovered.send('A');
  recovered.now = recovered.f.sampledAt + 500;
  recovered.policy.poll(recovered.now, recovered.f, true, false, true);
  recovered.step(600);
  assert(recovered.policy.motionAllowed() && !recovered.policy.driverShutdownRequired());

  Rig age; age.autoReady(); age.send('A');
  const uint32_t sampled = age.f.sampledAt;
  for (uint32_t offset : {250U, 500U, 750U, 751U}) {
    age.policy.poll(sampled + offset, age.f, true, false, true);
    assert(age.policy.driverShutdownRequired() == (offset > 750));
    assert(age.policy.motionAllowed() == (offset <= 750));
  }

  // 曾经运动后不能因反馈超龄就把超时当作停稳切换 OFF
  Rig invalid; invalid.autoReady();
  invalid.localStopped = false; invalid.f.standstill = false;
  assert(!invalid.policy.driverShutdownRequired());
  invalid.send('X');
  invalid.now = invalid.f.sampledAt + 751;
  invalid.policy.poll(invalid.now, invalid.f, false, false, true);
  assert(invalid.policy.driverShutdownRequired());
  invalid.step(1400); invalid.send('X'); invalid.step(1000);
  assert(!invalid.policy.native() && !invalid.policy.motionAllowed());

  std::puts("brake policy: PASS");
}
