#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <IOKit/pwr_mgt/IOPM.h>
#include "power.h"

static bool lid_sleep(void) {
  static io_service_t root;
  if (!root)
    root = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("IOPMrootDomain"));
  if (!root)
    return false;
  CFTypeRef lid = IORegistryEntryCreateCFProperty(root, CFSTR(kAppleClamshellStateKey), NULL, 0);
  if (!lid)
    return false;
  bool closed = CFEqual(lid, kCFBooleanTrue);
  CFRelease(lid);
  if (!closed)
    return false;

  CFTypeRef sleep = IORegistryEntryCreateCFProperty(root, CFSTR(kAppleClamshellCausesSleepKey), NULL, 0);
  bool causesSleep = sleep && CFEqual(sleep, kCFBooleanTrue);
  if (sleep)
    CFRelease(sleep);
  /* Some Macs expose capabilities during maintenance wakes. Use this extra
     signal only when present, independently of the lid sleep policy. */
  CFTypeRef caps = IORegistryEntryCreateCFProperty(root, CFSTR("System Capabilities"), NULL, 0);
  int flags = 0;
  if (caps && CFGetTypeID(caps) == CFNumberGetTypeID())
    CFNumberGetValue(caps, kCFNumberIntType, &flags);
  if (caps)
    CFRelease(caps);
  bool backgroundWake = (flags & kIOPMSystemCapabilityCPU) && !(flags & kIOPMSystemCapabilityGraphics);
  return sleeping_lid(closed, causesSleep, backgroundWake);
}

Power read_power(void) {
  @autoreleasepool {
    NSProcessInfoThermalState state = NSProcessInfo.processInfo.thermalState;
    enum Thermal thermal = state == NSProcessInfoThermalStateNominal ? NOMINAL
                         : state == NSProcessInfoThermalStateFair ? FAIR
                         : state == NSProcessInfoThermalStateSerious ? SERIOUS
                         : CRITICAL;
    return (Power){thermal, lid_sleep()};
  }
}
