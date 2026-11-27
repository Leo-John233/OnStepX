#pragma once

#include <stdint.h>

// 调用方需同步主循环和步进中断
class StepDirBrakeLease {
  public:
    static const uint64_t timeoutUs = 4000000ULL;

    // 内联到调用处 中断路径使用所在函数的指令内存
    __attribute__((always_inline)) bool required() const { return required_; }
    __attribute__((always_inline)) bool armed() const { return armed_; }

    static bool anchor(uint64_t now, uint32_t sentAtMs, uint64_t &sentAt) {
      const uint64_t rounded = now - now % 1000ULL;
      const uint32_t ageMs = (uint32_t)(rounded / 1000ULL) - sentAtMs;
      const uint64_t ageUs = (uint64_t)ageMs * 1000ULL;
      if (ageUs >= timeoutUs || ageUs > rounded) return false;
      sentAt = rounded - ageUs;
      return true;
    }

    void setRequired(bool required) {
      if (required_ == required) return;
      armed_ = false;
      tripped_ = false;
      required_ = required;
    }

    bool arm(uint64_t now, uint64_t sentAt) {
      if (!required_ || armed_ || sentAt > now || now - sentAt >= timeoutUs) return false;
      renewedAt_ = sentAt;
      tripped_ = false;
      armed_ = true;
      return true;
    }

    void disarm() { armed_ = false; }

    bool renew(uint64_t now, uint64_t sentAt) {
      if (!required_ || !allowed(now)) return false;
      if (sentAt > now || now - sentAt >= timeoutUs || sentAt < renewedAt_) return false;
      renewedAt_ = sentAt;
      return true;
    }

    __attribute__((always_inline)) bool allowed(uint64_t now) {
      if (!armed_) return false;
      if (now - renewedAt_ >= timeoutUs) {
        armed_ = false;
        tripped_ = true;
        return false;
      }
      return true;
    }

    bool tripped(uint64_t now) {
      if (armed_) allowed(now);
      return tripped_;
    }

  private:
    volatile uint64_t renewedAt_ = 0;
    volatile bool required_ = false;
    volatile bool armed_ = false;
    volatile bool tripped_ = false;
};
