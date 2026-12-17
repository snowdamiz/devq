#ifndef DEVQ_POWER_H
#define DEVQ_POWER_H
#include <stdbool.h>

enum Thermal { NOMINAL, FAIR, SERIOUS, CRITICAL };
typedef struct {
  enum Thermal thermal;
  bool lidSleep;
} Power;

static inline bool sleeping_lid(bool closed, bool causesSleep, bool backgroundWake) {
  /* A closed laptop driving an external display can still be fully awake. */
  return closed && (causesSleep || backgroundWake);
}

Power read_power(void);
#endif
