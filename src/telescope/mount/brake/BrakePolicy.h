#pragma once

#include <stdint.h>

// 串口只交换模式、电平和缓存 应用层定期提交驱动及运动状态
class BrakePolicy {
  public:
    struct Feedback {
      bool valid, standstill, hardFault, softFault;
      uint8_t flags;
      uint32_t generation, sampledAt;
    };

    void init(bool storedOff, bool storedValid) {
      saved = storedValid ? (storedOff ? savedOff : savedOn) : 0;
      if (saved == savedOff) enterNative();
    }

    void exchange(char command, bool level, uint32_t now, char* reply) {
      if (command == 'H') {
        if (native()) writeReply(reply, true, Native, 0xFF);
        else exchangeManual(level, now, reply);
        return;
      }
      if (mode == 'H') {
        if (command == 'R') {
          writeReply(reply, true, state, 0xFF);
          return;
        }
        returningFromManual = true;
        feedbackSeen = detectStarted = false;
        clearStopped();
        clearHealthy();
        clearConfirmation();
      }
      if (state == DriverUnknown && command != 'X') {
        writeReply(reply, false, DriverUnknown, 0xFF);
        return;
      }
      // 两次轮询之间也可能断链后重连 先记下已发生的超时再刷新时钟
      if (!native() && feedbackSeen && linkSeen && now - lastLinkMs >= linkMs) {
        linkFaultPending = true;
        clearConfirmation();
      }
      if (state == Ready && !level) linkFaultPending = true;
      linkSeen = true;
      lastLinkMs = now;
      if (command == 'R') {
        if (faulted()) resetPending = true;
      } else if (command != mode) {
        mode = command;
        modeChanged = true;
        resetPending = false;
      }

      // 本次请求中的 P 只可能对应此前已下发的目标
      if (targetSent && level == target) {
        if (!levelConfirmed) levelSince = now;
        levelConfirmed = true;
      } else levelConfirmed = false;

      // 等待停机或自动准入时不能用上一模式的 HIGH 重新松闸
      const bool keepLevel = modeChanged || linkFaultPending || (state == Stopping && (mode == 'A' || mode == 'D'));
      const bool replyTarget = target && (!keepLevel || level);
      State replyState = modeChanged && !faulted() ? Stopping : state;
      if (state == DriverUnknown) replyState = Stopping;
      if (linkFaultPending && state != Faulted && state != Offline) replyState = Stopping;
      writeReply(reply, replyTarget, replyState, flags);
      targetSent = replyTarget == target;
    }

    void poll(uint32_t now, const Feedback& f, bool localStopped, bool driveEnabled) {
      if (native()) return;
      if (mode == 'H') {
        pollManual(now, driveEnabled);
        return;
      }
      const bool driverUnknown = state == DriverUnknown;
      if (driverUnknown && mode != 'X') return;
      if (modeChanged) {
        modeChanged = false;
        if (!driverUnknown) {
          stopPending = true;
          state = Stopping;
        }
        clearStopped();
        clearConfirmation();
      }

      const bool fresh = f.valid && now - f.sampledAt <= feedbackMs;
      if (!driverUnknown) updateFeedback(f, fresh, localStopped);
      // 退出手动时先保持松闸 等两轴停机后再由自动保护接管
      if (returningFromManual && !localStopped) return;
      if (mode != 'X') returningFromManual = false;
      if (!feedbackSeen && !driverUnknown && mode != 'X' && !faulted()) {
        if (!detectStarted) {
          detectStarted = true;
          detectSince = now;
        }
        if (now - detectSince >= driverDetectMs) {
          state = DriverUnknown;
          setTarget(false);
          clearConfirmation();
          flags = 0xFF;
          return;
        }
      }
      const bool online = linkSeen && now - lastLinkMs < linkMs;
      if (linkFaultPending || (feedbackSeen && linkSeen && !online)) latch(LinkLoss);
      linkFaultPending = false;
      if (!online) clearConfirmation();
      if (!driverUnknown) {
        if ((fresh && f.hardFault) || (feedbackSeen && !fresh)) latch(Driver);
        else if (fresh && f.softFault) latch(Warning);
      }

      if (resetPending) {
        resetPending = false;
        if (faulted() && online && healthy && stopped && !target && confirmed(now)) {
          fault = None;
          mode = 'A';
          state = Stopping;
          clearConfirmation();
          clearHealthy();
        }
      }

      // 冷启动从未放开轴层运动时 本地停稳也可用于同步编译关闭模式
      if (mode == 'X' && online &&
          (stopped || (localStopped && (coldGuarded || (returningFromManual && !feedbackSeen))))) {
        setTarget(true);
        if (!driverUnknown) state = Stopping;
        if (confirmed(now)) {
          if (saved != savedOff) requestSave(savedOff);
          else enterNative();
        }
        return;
      }
      if (driverUnknown) {
        setTarget(false);
        return;
      }

      if (faulted()) {
        if (hardStop()) {
          setTarget(false);
          state = fault == LinkLoss ? Offline : Faulted;
        } else if (stopped && state != Faulted) {
          setTarget(false);
          clearConfirmation();
          state = Faulted;
        }
        return;
      }
      if (mode == '?' || mode == 'X') return;
      if (mode == 'A' && !driveEnabled && state != Ready) {
        clearHealthy();
        if (state == Waiting) { setTarget(false); state = Stopping; }
      }
      if (state == Stopping && stopped) {
        if (saved != savedOn) { requestSave(savedOn); return; }
        if (mode == 'A') {
          if (!driveEnabled) { enablePending = true; clearHealthy(); return; }
          if (!healthy) return;
          setTarget(true);
          clearConfirmation();
          state = Waiting;
        } else {
          setTarget(false);
          if (confirmed(now)) state = Waiting;
        }
      }
      if (mode == 'A' && state == Waiting && driveEnabled && healthy && stopped && online && confirmed(now)) {
        state = Ready;
        coldGuarded = false;
      }
    }

    bool motionAllowed() const { return native() || (state == Ready && !modeChanged && !linkFaultPending); }
    bool native() const { return state == Native && !modeChanged; }
    bool feedbackNeeded() const { return mode != 'H' && !native() && state != DriverUnknown; }
    bool motionHeld() const { return !motionAllowed(); }
    bool hardStop() const { return fault != None && fault != Warning; }
    bool driverShutdownRequired() const { return fault == Driver; }
    bool faulted() const { return fault != None; }
    bool softLockComplete(uint32_t now) const {
      return fault == Warning && state == Faulted && !target && confirmed(now);
    }
    bool takeStop() { bool result = stopPending; stopPending = false; return result; }
    bool takeEnable() { bool result = enablePending; enablePending = false; return result; }
    uint8_t storageRequest() const { return saveRequest; }
    void storageComplete(uint8_t value, bool ok) {
      if (value != saveRequest) return;
      saveRequest = 0;
      if (ok) saved = value;
      else {
        if (state != DriverUnknown) latch(Storage);
        clearConfirmation();
      }
    }
    void supervisionFailed() { latch(LinkLoss); }

  private:
    enum State : uint8_t { Waiting, Ready, Stopping, Faulted, Offline, Native, DriverUnknown };
    // 故障可升级 硬驱动故障始终优先于链路故障
    enum Fault : uint8_t { None, Warning, LinkLoss, Storage, Driver };
    static constexpr uint8_t savedOn = 1, savedOff = 2;
    static constexpr uint32_t linkMs = 3000, feedbackMs = 750, stopMs = 250, healthyMs = 500;
    static constexpr uint32_t driverDetectMs = 2000;

    static char hex(uint8_t n) { return n < 10 ? '0' + n : 'A' + n - 10; }
    static void writeReply(char *reply, bool level, State state, uint8_t flags) {
      reply[0] = level ? '1' : '0';
      reply[1] = '0' + state;
      reply[2] = hex(flags >> 4);
      reply[3] = hex(flags & 15);
      reply[4] = 0;
    }
    void exchangeManual(bool level, uint32_t now, char *reply) {
      if (mode != 'H') {
        mode = 'H';
        state = Stopping;
        fault = None;
        modeChanged = returningFromManual = linkFaultPending = false;
        resetPending = enablePending = false;
        stopPending = true;
        saveRequest = 0;
        flags = 0xFF;
        setTarget(true);
        clearConfirmation();
      } else if (!level || now - lastLinkMs >= linkMs) {
        if (state == Ready) stopPending = true;
        state = Stopping;
        clearConfirmation();
      }
      linkSeen = true;
      lastLinkMs = now;
      // 手动模式由 SWS 先松闸 H1 即为引脚回读
      if (level) {
        if (!levelConfirmed) levelSince = now;
        levelConfirmed = true;
      }
      writeReply(reply, true, state, 0xFF);
    }
    void pollManual(uint32_t now, bool driveEnabled) {
      if (now - lastLinkMs >= linkMs) {
        if (state == Ready) stopPending = true;
        state = Stopping;
        clearConfirmation();
        return;
      }
      if (state == Stopping && !stopPending && confirmed(now)) {
        state = Ready;
        coldGuarded = false;
        enablePending = !driveEnabled;
      }
    }
    bool confirmed(uint32_t now) const { return levelConfirmed && now - levelSince >= stopMs; }
    void clearConfirmation() { targetSent = false; levelConfirmed = false; }
    void setTarget(bool level) {
      if (target != level) { target = level; clearConfirmation(); }
    }
    void clearStopped() { stopSeen = false; stopped = false; }
    void clearHealthy() { healthySeen = false; healthy = false; }
    void requestSave(uint8_t value) { if (!saveRequest) saveRequest = value; }

    void updateFeedback(const Feedback& f, bool fresh, bool localStopped) {
      flags = fresh ? f.flags : 0xFF;
      const bool newFrame = fresh && (!feedbackSeen || f.generation != lastGeneration);
      if (!fresh || !f.standstill || !localStopped) clearStopped();
      if (!fresh || f.hardFault || f.softFault) clearHealthy();
      if (!newFrame) return;
      if (feedbackSeen && f.sampledAt - lastSampleMs > feedbackMs) {
        clearStopped();
        clearHealthy();
      }
      feedbackSeen = true;
      lastGeneration = f.generation;
      lastSampleMs = f.sampledAt;
      if (f.standstill && localStopped) {
        if (!stopSeen) { stopSeen = true; stopSince = f.sampledAt; }
        else if (f.sampledAt - stopSince >= stopMs) stopped = true;
      }
      if (!f.hardFault && !f.softFault) {
        if (!healthySeen) { healthySeen = true; healthySince = f.sampledAt; }
        else if (f.sampledAt - healthySince >= healthyMs) healthy = true;
      }
    }

    void latch(Fault cause) {
      if (cause <= fault) return;
      fault = cause;
      stopPending = true;
      resetPending = false;
      clearStopped();
      clearConfirmation();
      if (hardStop()) {
        setTarget(false);
        state = cause == LinkLoss ? Offline : Faulted;
      } else state = Stopping;
    }

    void enterNative() {
      mode = 'X';
      state = Native;
      fault = None;
      coldGuarded = false;
      returningFromManual = false;
      target = true;
      clearConfirmation();
      feedbackSeen = false;
      detectStarted = false;
      clearStopped();
      clearHealthy();
      flags = 0xFF;
    }

    char mode = '?';
    State state = Waiting;
    Fault fault = None;
    uint8_t saved = 0, saveRequest = 0, flags = 0xFF;
    bool modeChanged = false, coldGuarded = true;
    bool stopPending = false, enablePending = false, resetPending = false;
    bool target = false, targetSent = false, levelConfirmed = false;
    bool linkSeen = false, linkFaultPending = false;
    bool feedbackSeen = false, stopSeen = false, stopped = false, healthySeen = false, healthy = false;
    bool detectStarted = false;
    bool returningFromManual = false;
    uint32_t detectSince = 0;
    uint32_t lastLinkMs = 0, levelSince = 0, lastGeneration = 0, lastSampleMs = 0, stopSince = 0, healthySince = 0;
};
