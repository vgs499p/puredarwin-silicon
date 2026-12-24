// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
#ifndef PD_APPLE_CPU_SPEED_H
#define PD_APPLE_CPU_SPEED_H

class IOCPU;

// the M4 MacBook Air's core clusters: fast while a core is busy, back to the boot loader's speed when idle.
// cpus is indexed by xnu's logical cpu number. does nothing on another board or without pdcpufreq=1
void PDAppleCPUSpeed_start(IOCPU *const *cpus, unsigned int count);

#endif
