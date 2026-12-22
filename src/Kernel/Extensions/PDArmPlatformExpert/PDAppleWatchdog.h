// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
// Apple SoC watchdog on the M4 MacBook Air (j713, t8132)

#ifndef _PD_APPLE_WATCHDOG_H
#define _PD_APPLE_WATCHDOG_H

// turns off the watchdog the boot chain left running, does nothing on other machines
void PDAppleWatchdog_start(void);
// resets the SoC through the watchdog, returns only if there is none or it did not fire
// true on the j713, where the watchdog is the only reset: m1n1 leaves no PSCI, and its smc would panic
bool PDAppleWatchdog_isOnlyReset(void);
void PDAppleWatchdog_reset(void);

#endif
