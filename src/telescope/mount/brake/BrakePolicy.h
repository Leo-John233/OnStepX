#pragma once

#include <stdint.h>

// 纯状态机只使用传入快照 不访问串口和硬件
class BrakePolicy {
  public:
    struct Feedback {
      bool valid, standstill, hardFault, softFault;
      uint8_t flags;
      uint32_t generation, sampledAt;
    };

    void init(bool storedOff, bool storedValid) {
      saved = storedOff ? 2 : (storedValid ? 1 : 0);
      mode = requested = storedOff ? 'X' : '?';
      state = storedOff ? 5 : 0;
      target = storedOff;
      coldGuarded = !storedOff;
    }

    // 未确认的应答保持不变 00 只建立同步 不续期
    void exchange(char command, bool level, uint8_t ack, uint32_t now, char* reply) {
      if (ack == 0) {
        if (wireValid && age(now, sentAt) >= leaseMs) {
          if (!native() && linkSeen) latch(4, true);
          makeReply(now);
        }
        synced = true;
        if (command != 'R') request(command);
        if (!wireValid) makeReply(now);
      } else if (synced && wireValid && ack == token && age(now, sentAt) < leaseMs) {
        lastAck = sentAt;
        linkSeen = true;
        ackPending = true;
        if (level == wireTarget) {
          if (!outputConfirmed || outputLevel != level) outputSince = now;
          outputLevel = level;
          outputConfirmed = true;
        } else {
          outputConfirmed = false;
          if (state == 1) latch(3, true);
        }
        if (command == 'R') resetPending = true;
        else request(command);
        confirmedMode = true;
        token = token == 255 ? 1 : token + 1;
        makeReply(now);
      }
      if (wireUnsent) { sentAt = now; wireUnsent = false; }
      if (!wireValid) {
        reply[0] = '0'; reply[1] = '0'; reply[2] = '0';
        reply[3] = '0'; reply[4] = 'F'; reply[5] = 'F'; reply[6] = 0;
        return;
      }
      reply[0] = hex(token >> 4); reply[1] = hex(token & 15);
      reply[2] = wireTarget ? '1' : '0'; reply[3] = '0' + wireState;
      reply[4] = hex(wireFlags >> 4); reply[5] = hex(wireFlags & 15); reply[6] = 0;
    }

    void poll(uint32_t now, const Feedback& f, bool localStopped, bool leaseTripped, bool driveEnabled) {
      const bool fresh = f.valid && age(now, f.sampledAt) <= feedbackMs;
      flags = fresh ? f.flags : 0xFF;
      if (fresh) feedbackSeen = true;
      if (f.generation != lastGeneration) {
        lastGeneration = f.generation;
        if (fresh && f.standstill && localStopped) {
          if (!stopSeen) { stopSeen = true; stopSince = f.sampledAt; }
          else if (age(f.sampledAt, stopSince) >= stopMs) stopped = true;
        } else clearStopped();
        if (fresh && !f.hardFault && !f.softFault) {
          if (!healthySeen) { healthySeen = true; healthySince = f.sampledAt; }
          else if (age(f.sampledAt, healthySince) >= healthyMs) healthy = true;
        } else clearHealthy();
      }
      if (!fresh || !f.standstill || !localStopped) clearStopped();
      if (!fresh || f.hardFault || f.softFault) clearHealthy();

      if (requested != mode) {
        mode = requested;
        if (!(mode == 'X' && saved == 2)) {
          state = 2;
          stopPending = true;
          clearStopped();
          outputConfirmed = false;
        }
      }

      if (!native()) {
        if (leaseTripped || (linkSeen && age(now, lastAck) >= leaseMs)) latch(4, true);
        if ((fresh && f.hardFault) || (feedbackSeen && !fresh)) {
          driveTrip = true;
          latch(3, true);
        }
        else if (fresh && f.softFault) latch(3, false);
      }

      if (resetPending) {
        resetPending = false;
        if (fault && healthy && stopped && outputConfirmed && !outputLevel &&
            age(now, outputSince) >= stopMs) {
          fault = 0; hard = false; driveTrip = false;
          mode = requested = 'A';
          state = 2; target = false;
          outputConfirmed = false;
        }
      }

      // 冷启动时步进许可从未开启 可在无 SPI 反馈下确认未运动
      const bool stoppedForOff = stopped || (coldGuarded && localStopped);
      if (mode == 'X' && confirmedMode && stoppedForOff) {
        target = true;
        if (saved != 2) { saveRequest = 2; state = 2; return; }
        if (outputConfirmed && outputLevel && age(now, outputSince) >= stopMs) {
          fault = 0; hard = false; driveTrip = false; state = 5;
        }
        return;
      }

      if (fault) {
        if (hard || stopped) target = false;
        if (mode == 'H' && stopped) target = true;
        state = (!hard && !stopped) ? 2 : fault;
        if (wireValid && wireTarget && !target) forceLockReply();
        return;
      }
      if (mode == 'X' && saved == 2) { target = true; state = 5; return; }
      if (mode == '?') { target = false; state = 0; return; }

      if (state == 2) {
        if (!stopped || !confirmedMode) return;
        if (mode == 'X') return;
        if (saved != 1) { saveRequest = 1; return; }
        if (mode == 'A' && !driveEnabled) { enablePending = true; clearHealthy(); return; }
        if (mode == 'A' && !healthy) return;
        const bool nextTarget = mode != 'D';
        if (target != nextTarget) { target = nextTarget; outputConfirmed = false; }
        if (mode == 'A') {
          state = 0;
        } else if (outputConfirmed && outputLevel == target && age(now, outputSince) >= stopMs) {
          state = 0;
        }
      }
      if (mode == 'A' && state == 0 && healthy && confirmedMode && linkSeen &&
          outputConfirmed && outputLevel && age(now, outputSince) >= stopMs) {
        state = 1;
        coldGuarded = false;
      }
    }

    bool motionAllowed() const { return native() || (state == 1 && requested == 'A' && !fault); }
    bool native() const { return mode == 'X' && requested == 'X' && saved == 2 && state == 5; }
    bool stopping() const { return state == 2; }
    bool hardStop() const { return fault && hard; }
    bool driverShutdownRequired() const { return driveTrip; }
    bool faulted() const { return fault != 0; }
    bool softLockComplete(uint32_t now) const {
      return fault && !hard && !target && outputConfirmed && !outputLevel && age(now, outputSince) >= stopMs;
    }
    bool takeStop() { bool result = stopPending; stopPending = false; return result; }
    bool takeEnable() { bool result = enablePending; enablePending = false; return result; }
    bool takeAck(uint32_t& sent) { if (!ackPending) return false; sent = lastAck; ackPending = false; return true; }
    uint32_t leaseAnchor() const { return lastAck; }
    uint8_t storageRequest() const { return saveRequest; }
    void storageComplete(uint8_t value, bool ok) {
      saveRequest = 0;
      if (ok) saved = value; else latch(3, true);
    }
    void leaseFailure() { latch(4, true); }

  private:
    static constexpr uint32_t leaseMs = 4000, feedbackMs = 750, stopMs = 250, healthyMs = 500;
    static uint32_t age(uint32_t now, uint32_t then) { return now - then; }
    static char hex(uint8_t n) { return n < 10 ? '0' + n : 'A' + n - 10; }
    void request(char value) {
      if (value != 'A' && value != 'D' && value != 'H' && value != 'X') return;
      if (requested != value) { requested = value; confirmedMode = false; }
    }
    void clearStopped() { stopSeen = false; stopped = false; }
    void clearHealthy() { healthySeen = false; healthy = false; }
    void latch(uint8_t reason, bool immediate) {
      if (!fault) { fault = reason; stopPending = true; clearStopped(); }
      if (immediate && !hard) { hard = true; stopPending = true; }
      if (hard) { target = false; state = fault; }
    }
    void forceLockReply() {
      // 故障时先覆盖旧的松闸应答 不在后台伪造发送时间
      wireTarget = false; wireState = state; wireFlags = flags;
      wireUnsent = true;
    }
    void makeReply(uint32_t now) {
      wireTarget = target;
      wireState = requested == mode ? state : 2;
      wireFlags = flags;
      sentAt = now;
      wireValid = true; wireUnsent = false;
    }

    char mode = '?', requested = '?';
    uint8_t saved = 0, saveRequest = 0, state = 0, fault = 0, flags = 0xFF;
    bool target = false, stopPending = false, enablePending = false, confirmedMode = false, hard = false;
    bool driveTrip = false;
    bool coldGuarded = false, feedbackSeen = false, stopSeen = false, stopped = false;
    bool healthySeen = false, healthy = false;
    uint32_t stopSince = 0, healthySince = 0, lastGeneration = 0;
    bool outputConfirmed = false, outputLevel = false;
    uint32_t outputSince = 0;
    bool synced = false, wireValid = false, wireUnsent = false, wireTarget = false;
    uint8_t token = 1, wireState = 0, wireFlags = 0xFF;
    uint32_t sentAt = 0;
    bool linkSeen = false, ackPending = false, resetPending = false;
    uint32_t lastAck = 0;
};
