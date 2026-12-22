// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) The Gravity Linux Contributors
// Copyright (c) 2026 The PureDarwin Project
//! What Gravity's dt.rs hands to the encoders, without the parsing: PDAppleAGX reads the device tree.

/// A short list with no allocator behind it.
#[derive(Copy, Clone)]
pub(crate) struct List<T, const N: usize> {
    items: [T; N],
    count: usize,
}
impl<T: Copy + Default, const N: usize> Default for List<T, N> {
    fn default() -> Self {
        Self { items: [T::default(); N], count: 0 }
    }
}
impl<T: Copy, const N: usize> List<T, N> {
    pub(crate) fn push(&mut self, item: T) -> bool {
        if self.count == N {
            return false;
        }
        self.items[self.count] = item;
        self.count += 1;
        true
    }
}
impl<T, const N: usize> core::ops::Deref for List<T, N> {
    type Target = [T];
    fn deref(&self) -> &[T] {
        &self.items[..self.count]
    }
}

#[derive(Copy, Clone, Default)]
pub(crate) struct CoreOpp {
    pub(crate) freq_hz: u64,
    pub(crate) alternate_freq_hz: Option<u64>,
    pub(crate) core_microvolts: List<u32, 8>,
    pub(crate) sram_microvolts: List<u32, 8>,
    pub(crate) perf_index: Option<[u32; 2]>,
    pub(crate) relative_power: Option<[u32; 2]>,
    pub(crate) power_microwatts: Option<u32>,
}

#[derive(Copy, Clone, Default)]
pub(crate) struct AuxOpp {
    pub(crate) freq_hz: u64,
    pub(crate) microvolts: u32,
}

#[derive(Copy, Clone, Default)]
pub(crate) struct PowerConfig {
    pub(crate) chip_revision: Option<u32>,
    pub(crate) max_power_mw: Option<u32>,
    pub(crate) power_sample_period_ms: Option<u32>,
    pub(crate) power_sample_period_aic_clks: Option<u32>,
    pub(crate) gpc_enabled: bool,
    pub(crate) core_mask: Option<u32>,
    pub(crate) active_mcc_mask: Option<u32>,
    pub(crate) csafr_min_sram_uv: Option<u32>,
    pub(crate) firmware_sw_interrupt: Option<u64>,
    pub(crate) perf_tgt_utilization: Option<u32>,
    pub(crate) perf_base_pstate: Option<u32>,
    pub(crate) turbo_controller_input: Option<u32>,
    pub(crate) fast_die0_release_temp: Option<u32>,
}

#[derive(Default)]
pub(crate) struct DeviceTreeConfig {
    pub(crate) core_opps: List<CoreOpp, 16>,
    pub(crate) cs_opps: List<AuxOpp, 16>,
    pub(crate) power: PowerConfig,
}

impl DeviceTreeConfig {
    pub(crate) fn max_freq_mhz(&self) -> u64 {
        self.core_opps.iter().map(|o| o.freq_hz / 1_000_000).max().unwrap_or(0)
    }
}
