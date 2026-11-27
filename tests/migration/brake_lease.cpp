#include <cassert>
#include <stdint.h>

#include "../../src/lib/axis/motor/stepDir/BrakeLease.h"

int main() {
  StepDirBrakeLease lease;
  uint64_t sent = 0;

  assert(!lease.required());
  assert(!lease.arm(10000000, 10000000));
  lease.setRequired(true);
  assert(!lease.armed() && !lease.allowed(10000000));
  assert(StepDirBrakeLease::anchor(10000999, 9000, sent) && sent == 9000000);
  assert(lease.arm(10000999, sent));
  assert(lease.allowed(12999999));

  // 重复确认不延长最初应答的许可
  assert(lease.renew(11000000, 9000000));
  assert(!lease.allowed(13000000));
  assert(lease.tripped(13000000));
  assert(!lease.renew(13000001, 13000000));
  lease.disarm();
  assert(lease.tripped(13000001));

  // 必须显式复位才能使用新应答
  assert(!lease.arm(17000000, 13000000));
  assert(lease.tripped(17000000));
  assert(lease.arm(17000000, 16999000));
  assert(!lease.tripped(17000000));
  assert(lease.renew(18000000, 17500000));
  assert(!lease.renew(18500000, 17000000));
  assert(lease.allowed(21499999));
  assert(!lease.renew(21500000, 21499000));
  assert(lease.tripped(21500000));

  // 主循环恢复时先检查旧许可 即使期间没有步进回调
  assert(lease.arm(30000000, 30000000));
  assert(!lease.renew(34000000, 33999000));
  assert(lease.tripped(34000000));
  lease.setRequired(false);
  assert(!lease.required() && !lease.tripped(34000000));

  // 32 位毫秒回卷与过期或未来的时间戳
  const uint64_t wrap = (1ULL << 32) * 1000ULL;
  assert(StepDirBrakeLease::anchor(wrap + 1000000, 0xFFFFFF00UL, sent));
  assert(sent == wrap - 256000);
  assert(!StepDirBrakeLease::anchor(wrap + 1000000, 1100, sent));
  assert(!StepDirBrakeLease::anchor(wrap + 4000000, 0, sent));
  assert(!StepDirBrakeLease::anchor(500000, 0xFFFFFFFFUL, sent));
}
