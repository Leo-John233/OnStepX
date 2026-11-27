#pragma once

#include "../../../Common.h"

#if defined(MOUNT_PRESENT) && PINMAP == MaxESP4 && (AXIS1_DRIVER_MODEL == TMC5160 || AXIS1_DRIVER_MODEL == TMC2209)
  #define RA_BRAKE_CONTROL_PRESENT
  #include "BrakePolicy.h"

  class Brake {
    public:
      void init();
      void begin();
      void poll();
      bool command(char* reply, const char* parameter);
      bool motionAllowed() const { return policy.motionAllowed(); }

    private:
      BrakePolicy policy;
      bool required = false, armed = false, feedbackEnabled = false;
      bool saving = false, poweredDown = false;
      uint8_t savingMode = 0;
  };
#else
  class Brake {
    public:
      void init() {}
      void begin() {}
      bool motionAllowed() const { return true; }
  };
#endif

extern Brake brake;
