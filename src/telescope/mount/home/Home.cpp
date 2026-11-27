//--------------------------------------------------------------------------------------------------
// telescope mount control, homing

#include "Home.h"

#ifdef MOUNT_PRESENT

#include "../../../lib/tasks/OnTask.h"
#include "../../../lib/nv/Nv.h"

#include "../../Telescope.h"
#include "../Mount.h"
#include "../brake/Brake.h"
#include "../goto/Goto.h"
#include "../guide/Guide.h"
#include "../limits/Limits.h"
#include "../park/Park.h"
#include "../startupAuthority/StartupAuthority.h"

// init the home position (according to settings and mount type)
void Home::init() {
  nvKey = nv().kv().computeKey("HOME_SETTINGS");
  if (!nv().kv().getOrInit(nvKey, settings)) { DLF("WRN: Nv, init failed for HOME_SETTINGS"); }

  settings.automaticAtBoot = constrain(settings.automaticAtBoot, false, true);
  settings.axis1.senseOffset = constrain(settings.axis1.senseOffset, degToArcsecL(-180L), degToArcsecL(180L)); 
  settings.axis1.senseReverse = constrain(settings.axis1.senseReverse, false, true);
  settings.axis2.senseOffset = constrain(settings.axis2.senseOffset, degToArcsecL(-180L), degToArcsecL(180L));
  settings.axis2.senseReverse = constrain(settings.axis2.senseReverse, false, true);

  #ifndef AXIS1_HOME_DEFAULT
    if (transform.mountType == GEM) position.h = Deg90; else { position.h = 0.0L; position.z = 0.0L; position.aa1 = 0.0L; }
  #else
    if (transform.mountType == ALTAZM) position.z = degToRad(AXIS1_HOME_DEFAULT); else
    if (transform.mountType == ALTALT) position.aa1 = degToRad(AXIS1_HOME_DEFAULT); else position.h = degToRad(AXIS1_HOME_DEFAULT);
  #endif

  #ifndef AXIS2_HOME_DEFAULT
    if (transform.mountType == ALTAZM) position.a = 0.0; else
    if (transform.mountType == ALTALT) position.aa2 = 0.0; else position.d = site.locationEx.latitude.sign*Deg90;
  #else
    if (transform.mountType == ALTAZM) position.a = degToRad(AXIS2_HOME_DEFAULT);
    if (transform.mountType == ALTALT) position.aa2 = degToRad(AXIS2_HOME_DEFAULT); else position.d = degToRad(AXIS2_HOME_DEFAULT);
  #endif

  setReversal();

  position.pierSide = PIER_SIDE_NONE;
}

// move mount to the home position
CommandError Home::request() {
    if (!brake.motionAllowed()) return CE_SLEW_ERR_IN_STANDBY;
    if (state != HS_NONE) { abort(); return CE_SLEW_IN_MOTION; }
    #if GOTO_FEATURE == OFF
      DLF("WRN: Mount, home rejected because goto is disabled");
      return CE_SLEW_ERR_UNSPECIFIED;
    #endif

    if (!axis1.physicalLimitReady() || !axis2.physicalLimitReady()) return CE_SLEW_ERR_OUTSIDE_LIMITS;
    if (mount.motorFault()) return CE_SLEW_ERR_HARDWARE_FAULT;
    if (!startupAuthority.trusted() && !hasSense && !startupAuthority.canReturnHome()) {
      DLF("WRN: Mount, home rejected because startup authority is not trusted and no home switches are present");
      return CE_SLEW_ERR_UNSPECIFIED;
    }
    if (!hasSense && (!site.dateIsReady || !site.timeIsReady)) return CE_SLEW_ERR_IN_STANDBY;
    if (goTo.state != GS_NONE) return CE_SLEW_IN_MOTION;
    if (guide.state != GU_NONE) {
      if (guide.state == GU_HOME_GUIDE) guide.stop();
      return CE_SLEW_IN_MOTION;
    }

    if (park.state == PS_PARKED && !startupAuthority.needsHome()) return CE_SLEW_ERR_IN_PARK;

    // 前置检查只读取状态 拒绝请求时保留坐标与运动状态
    Coordinate homePosition = getPosition(CR_MOUNT_EQU);
    #if AXIS1_SECTOR_GEAR == OFF && AXIS2_TANGENT_ARM == OFF
      if (hasSense && startupAuthority.trusted()) {
        double a1 = axis1.getInstrumentCoordinate() - homePosition.a1;
        double a2 = axis2.getInstrumentCoordinate() - homePosition.a2;
        VF("MSG: Mount, homing from a1="); V(radToDeg(a1)); VF(" degrees a2="); V(radToDeg(a2)); VLF(" degrees");
        if (abs(a1) > degToRad(AXIS1_SENSE_HOME_DIST_LIMIT) - abs(arcsecToRad(settings.axis1.senseOffset))) return CE_SLEW_ERR_OUTSIDE_LIMITS;
        if (abs(a2) > degToRad(AXIS2_SENSE_HOME_DIST_LIMIT) - abs(arcsecToRad(settings.axis2.senseOffset))) return CE_SLEW_ERR_OUTSIDE_LIMITS;
      }
    #endif

    // 检查通过后才进入回零流程 恢复性回零允许退出泊车
    if (park.state == PS_PARKED) park.reset();
    failed = false;

    isRequestWithReset = false;
    wasTracking = mount.isTracking();
    #if AXIS1_SECTOR_GEAR == ON || AXIS2_TANGENT_ARM == OFF
      mount.tracking(false);
    #endif

    // make sure the motors are powered on
    mount.enable(true);
    goTo.firstGoto = false;

    if (hasSense) {
      CommandError e;
      // 传感器回零开始后 暂停普通自动运动
      startupAuthority.requireHome();
      abortPending = false;
      offsetActive = false;

      #if AXIS1_SECTOR_GEAR == OFF && AXIS2_TANGENT_ARM == OFF
        state = HS_HOMING;
        e = reset(false);
        if (e != CE_NONE) { requestAborted(); return e; }
      #endif

      VLF("MSG: Mount, guiding to home");
      state = HS_HOMING;
      isRequestWithReset = false;
      #if MOUNT_COORDS_MEMORY == ON
        mount.saveCoordinateMemory(false);
      #endif
      e = guide.startHome();
      if (e != CE_NONE) {
        abort();
        return e;
      }
    } else {
      #if AXIS1_SECTOR_GEAR == OFF && AXIS2_TANGENT_ARM == OFF
        VLF("MSG: Mount, moving to home");
        state = HS_HOMING;

        CommandError result = goTo.request(homePosition, PSS_EAST_ONLY, false);
        if (result != CE_NONE) {
          DF("WRN: Mount, moving to home goto failed (code "); D(result); DLF(")");
          state = HS_NONE;
        }
        return result;
      #else
        #if AXIS1_SECTOR_GEAR == ON
          VLF("MSG: Mount, moving SG to home");
          axis1.setFrequencySlew(goTo.rate);
          axis1.setTargetCoordinate(axis1.getIndexPosition());
          VLF("Mount, axis1 home target coordinates set");
          axis1.autoGoto(degToRadF((float)(SLEW_ACCELERATION_DIST)));
        #endif
        #if AXIS2_TANGENT_ARM == ON
          VLF("MSG: Mount, moving TA to home");
          axis2.setFrequencySlew(goTo.rate*((float)(AXIS2_SLEW_RATE_PERCENT)/100.0F));
          axis2.setTargetCoordinate(axis2.getIndexPosition());
          VLF("Mount, axis2 home target coordinates set");
          axis2.autoGoto(degToRadF((float)(SLEW_ACCELERATION_DIST)));
        #endif
      #endif
    }
  return CE_NONE;
}

// reset mount, moves to the home position first if home switches are present
CommandError Home::requestWithReset() {
  #if GOTO_FEATURE == OFF
    DLF("WRN: Mount, reset/home rejected because goto is disabled");
    return CE_SLEW_ERR_UNSPECIFIED;
  #endif

  if (!startupAuthority.trusted() && !hasSense) {
    DLF("WRN: Mount, reset/home rejected because startup authority is not trusted and no home switches are present");
    return CE_SLEW_ERR_UNSPECIFIED;
  }
  if (hasSense) {
    CommandError result = request();
    if (result == CE_NONE) isRequestWithReset = true;
    return result;
  } else return reset();
}

// clear home state on abort
void Home::requestAborted() {
  state = HS_NONE;
  failed = true;
  offsetActive = false;
  abortPending = false;
  startupAuthority.requireHome();
  mount.tracking(false);
}

void Home::abort() {
  if (state == HS_NONE) return;
  abortPending = true;
  startupAuthority.requireHome();
  goTo.abort(true);
  guide.abort();
  axis1.autoSlewAbort();
  axis2.autoSlewAbort();
}

// 偏置按目标步数完成 不以运行时间代替实际到位
void Home::poll() {
  if (state != HS_HOMING) return;
  if (offsetActive && (mount.motorFault() || axis1.motionErrorSensed(DIR_BOTH) || axis2.motionErrorSensed(DIR_BOTH) ||
      (long)(millis() - offsetDeadline) >= 0)) abort();
  if (mount.isSlewing()) return;
  if (abortPending) {
    if (guide.state == GU_NONE && goTo.state == GS_NONE) requestAborted();
    return;
  }
  if (!offsetActive) return;
  offsetActive = false;
  if (axis1.gotoFailed() || axis2.gotoFailed() || !axis1.atTarget() || !axis2.atTarget()) { requestAborted(); return; }
  state = HS_NONE;
  CommandError e = reset(isRequestWithReset, true);
  failed = e != CE_NONE || !startupAuthority.trusted();
  if (failed) startupAuthority.requireHome();
  else mount.syncFromOnStepToEncoders = true;
}

// 找到原点开关后按两轴偏置回到零位
void Home::guideDone(bool success) {
  if (!success) {
    requestAborted();
    return;
  }

  #if AXIS1_SECTOR_GEAR == OFF && AXIS2_TANGENT_ARM == OFF
    if (useOffset()) {
      // 先建立传感器坐标 偏置到位后再授予位置可信状态
      CommandError e = reset(false);
      if (e != CE_NONE) {
        state = HS_NONE;
        failed = true;
        DF("WRN: Home::guideDone(), reset after sensed home failed (code "); D(e); DLF(")");
        return;
      }

      #if MOUNT_HOME_AT_OFFSETS == OFF
        VF("MSG: Mount, finishing move to home with goto to (");
        double a1 = axis1.getInstrumentCoordinate() - arcsecToRad(site.locationEx.latitude.sign*settings.axis1.senseOffset);
        double a2 = axis2.getInstrumentCoordinate() - arcsecToRad(settings.axis2.senseOffset);
        V(radToDeg(a1)); VF(","); V(radToDeg(a2)); VLF(")");
        axis1.setTargetCoordinate(a1);
        axis2.setTargetCoordinate(a2);
        offsetActive = true;
        offsetDeadline = millis() + 600000UL;
        const float rate = goTo.getRadsPerSecond();
        e = axis1.autoGoto(rate);
        if (e == CE_NONE) e = axis2.autoGoto(rate);
        if (e != CE_NONE) abort();
        return;
      #endif
      mount.syncFromOnStepToEncoders = true;

      state = HS_NONE;
      e = reset(isRequestWithReset, true);
      failed = e != CE_NONE || !startupAuthority.trusted();
    } else {
      state = HS_NONE;
      CommandError e = reset(isRequestWithReset, true);
      if (e != CE_NONE) {
        failed = true;
        DF("WRN: Home::guideDone(), reset after sensed home failed (code "); D(e); DLF(")");
      } else {
        failed = false;
        mount.syncFromOnStepToEncoders = true;
      }
    }
  #else
    state = HS_NONE;
    failed = false;

    #if AXIS1_SECTOR_GEAR == ON 
      VLF("MSG: Mount, sector gear set origin");
      double h = axis1.getInstrumentCoordinate();
      if (axis1.resetPosition(0.0L) != 0) { DLF("WRN: Home::guideDone(), failed to resetPosition Axis1"); requestAborted(); return; }
      if (limits.setInstrumentCoordinate(1, h, true) != CE_NONE) { DLF("WRN: Home::guideDone(), failed to setInstrumentCoordinate Axis1"); requestAborted(); return; }
    #endif

    #if AXIS2_TANGENT_ARM == ON 
      VLF("MSG: Mount, tangent arm set origin");
      double d = axis2.getInstrumentCoordinate();
      if (axis2.resetPosition(0.0L) != 0) { DLF("WRN: Home::guideDone(), failed to resetPosition Axis2"); requestAborted(); return; }
      if (limits.setInstrumentCoordinate(2, d, true) != CE_NONE) { DLF("WRN: Home::guideDone(), failed to setInstrumentCoordinate Axis2"); requestAborted(); return; }
    #endif

    mount.captureNominalIndexPositions();
    startupAuthority.completeHome();
    failed = !startupAuthority.trusted();
    if (!failed) mount.tracking(wasTracking);
  #endif
}

// once homed mark as done
void Home::requestDone() {
  state = HS_NONE;
  failed = false;
  CommandError e = reset(false, true);
  if (e != CE_NONE) { failed = true; startupAuthority.requireHome(); }
}

// reset mount at home
CommandError Home::reset(bool fullReset, bool authoritative) {
  if (authoritative && (!axis1.physicalLimitReady() || !axis2.physicalLimitReady() || mount.motorFault())) return CE_SLEW_ERR_OUTSIDE_LIMITS;
  if (offsetActive || abortPending) { abort(); return CE_SLEW_IN_MOTION; }
  #if GOTO_FEATURE == ON
    if (goTo.state != GS_NONE) {
      axis1.autoSlewAbort();
      axis2.autoSlewAbort();
      return CE_SLEW_IN_MOTION;
    }
  #endif
  if (guide.state != GU_NONE) {
    if (guide.state == GU_HOME_GUIDE) guide.stop();
    return CE_SLEW_IN_MOTION;
  }

  // refresh the home position
  init();

  // stop tracking and set default rate
  mount.tracking(false);
  mount.trackingRate = hzToSidereal(TRACKING_RATE_DEFAULT_HZ);
  mount.trackingRateOffsetRA = 0.0F;
  mount.trackingRateOffsetDec = 0.0F;
  goTo.firstGoto = true;

  tasks.yieldMicros(10000);

  Coordinate homePosition = getPosition(CR_MOUNT);

  if (!goTo.absoluteEncodersPresent) {
    #if MOUNT_HOME_AT_OFFSETS == OFF
      if (useOffset() && state == HS_HOMING && !fullReset) {
        homePosition.a1 += arcsecToRad(site.locationEx.latitude.sign*settings.axis1.senseOffset);
        homePosition.a2 += arcsecToRad(settings.axis2.senseOffset);
      }
    #endif

    bool bypassCoordinateLimit = authoritative || (hasSense && state == HS_HOMING);
    #if MOUNT_STARTUP_MODE == SA_AUTO && MOUNT_COORDS_MEMORY == OFF
      if (!bypassCoordinateLimit && !axis1.motor->hasAbsoluteEncoder() && !axis2.motor->hasAbsoluteEncoder()) {
        bypassCoordinateLimit = true;
      }
    #endif

    CommandError e = limits.validateInstrumentCoordinate(1, homePosition.a1, bypassCoordinateLimit);
    if (e == CE_NONE) e = limits.validateInstrumentCoordinate(2, homePosition.a2, bypassCoordinateLimit);
    if (e != CE_NONE) {
      DLF("WRN: Home::reset(), coordinate reset rejected by sync threshold");
      if (fullReset) mount.enable(MOUNT_ENABLE_IN_STANDBY == ON);
      return CE_SLEW_ERR_OUTSIDE_LIMITS;
    }

    if (axis1.resetPosition(0.0L) != 0) {
      DLF("WRN: Home::reset(), failed to resetPosition Axis1");
      if (fullReset) mount.enable(MOUNT_ENABLE_IN_STANDBY == ON);
      return CE_SLEW_IN_MOTION;
    }
    if (axis2.resetPosition(0.0L) != 0) {
      DLF("WRN: Home::reset(), failed to resetPosition Axis2");
      if (fullReset) mount.enable(MOUNT_ENABLE_IN_STANDBY == ON);
      return CE_SLEW_IN_MOTION;
    }

    e = limits.setInstrumentCoordinate(1, homePosition.a1, true);
    if (e == CE_NONE) e = limits.setInstrumentCoordinate(2, homePosition.a2, true);
    if (e != CE_NONE) {
      if (fullReset) mount.enable(MOUNT_ENABLE_IN_STANDBY == ON);
      return e;
    }
  }

  mount.captureNominalIndexPositions();

  axis1.setBacklash(mount.settings.backlash.axis1);
  axis2.setBacklash(mount.settings.backlash.axis2);

  axis1.setFrequencySlew(degToRadF(0.1F));
  axis2.setFrequencySlew(degToRadF(0.1F));

  // make sure the motors are powered off
  if (fullReset) {
    mount.enable(MOUNT_ENABLE_IN_STANDBY == ON);

    #if GOTO_FEATURE == ON
      goTo.alignReset();
    #endif

    VF("MSG: Mount, reset at home (");
    V(radToDeg(homePosition.a1)); VF(","); V(radToDeg(homePosition.a2));
    VLF(") and in standby");
  } else {
    VF("MSG: Mount, reset at home (");
    V(radToDeg(homePosition.a1)); VF(","); V(radToDeg(homePosition.a2));
    VLF(")");
  }

  if (authoritative) {
    startupAuthority.completeHome();
    if (!startupAuthority.trusted()) { failed = true; return CE_SLEW_ERR_UNSPECIFIED; }
    failed = false;
  }

  return CE_NONE;
}

// get the home position (Mount coordinate system)
Coordinate Home::getPosition(CoordReturn coordReturn) {
  Coordinate homePosition = position;

  homePosition.pierSide = PIER_SIDE_EAST;

  #if MOUNT_HOME_AT_OFFSETS == ON
    if (useOffset()) {
      if (transform.mountType == ALTAZM) {
          homePosition.z += arcsecToRad(settings.axis1.senseOffset);
          homePosition.a += arcsecToRad(settings.axis2.senseOffset);
      } else
      if (transform.mountType == ALTALT) {
          homePosition.aa1 += arcsecToRad(settings.axis1.senseOffset);
          homePosition.aa2 += arcsecToRad(settings.axis2.senseOffset);
      } else {
        homePosition.h += arcsecToRad(site.locationEx.latitude.sign*settings.axis1.senseOffset);
        homePosition.d += arcsecToRad(settings.axis2.senseOffset);
      }
    }
  #endif

  if (transform.mountType == ALTAZM) {
    homePosition.a1 = homePosition.z;
    homePosition.a2 = homePosition.a;
  } else
  if (transform.mountType == ALTALT) {
    homePosition.a1 = homePosition.aa1;
    homePosition.a2 = homePosition.aa2;
  } else {
    homePosition.a1 = homePosition.h;
    homePosition.a2 = homePosition.d;

    if (site.location.latitude >= 0.0) {
      if (homePosition.d > Deg90) {
        homePosition.pierSide = PIER_SIDE_WEST;
        homePosition.h -= Deg180;
        homePosition.d  = Deg180 - homePosition.d;
      }
    } else {
      if (homePosition.d < -Deg90) {
        homePosition.pierSide = PIER_SIDE_WEST;
        homePosition.h -= Deg180;
        homePosition.d  = (-Deg180) - homePosition.d;
      }
    }
  }

  switch (coordReturn) {
    case CR_MOUNT:
    break;
    case CR_MOUNT_EQU:
      if (transform.mountType == ALTAZM) transform.horToEqu(&homePosition);
      if (transform.mountType == ALTALT) transform.aaToEqu(&homePosition);
      transform.hourAngleToRightAscension(&homePosition, true);
    break;
    case CR_MOUNT_ALT:
    case CR_MOUNT_HOR:
      if (transform.isEquatorial()) transform.equToHor(&homePosition);
      else if (transform.mountType == ALTALT) transform.aaToHor(&homePosition);
    break;
    case CR_MOUNT_ALL:
      if (transform.mountType == ALTAZM) transform.horToEqu(&homePosition); else
      if (transform.mountType == ALTALT) transform.aaToEqu(&homePosition); else transform.equToHor(&homePosition);
      transform.hourAngleToRightAscension(&homePosition, true);
    break;
  }

  return homePosition;
}

bool Home::useOffset() {
  if (hasSense && (settings.axis1.senseOffset != 0 || settings.axis2.senseOffset != 0)) return true; else return false;
}

void Home::setReversal() {
  bool latitudeReversal = transform.isEquatorial() && site.locationEx.latitude.sign < 0.0;
  axis1.setReverse(latitudeReversal);
  if (!settings.axis1.senseReverse) axis1.setHomeReverse(latitudeReversal); else axis1.setHomeReverse(!latitudeReversal);
  axis2.setHomeReverse(settings.axis2.senseReverse);
}

Home home;

#endif
