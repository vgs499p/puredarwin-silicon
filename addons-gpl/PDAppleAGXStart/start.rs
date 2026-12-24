// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) The Gravity Linux Contributors
// Copyright (c) 2026 The PureDarwin Project
//! Gives the M4 GPU's running firmware its settings: the middle of Gravity's boot/g16g.rs, over
//! PDAppleAGX's services in place of Linux's. It ends once the GPU ran its first command, an empty
//! one. The queues that programs use are in queue.rs.

use core::ffi::{c_int, c_void};
use core::fmt::Write;

use crate::dt::{CoreOpp, DeviceTreeConfig};
use crate::fw::{
    control::{ExpectedOperandReceipt, RxReport},
    hwdata::{encode_bundle_g16g, encode_extra0_g16g, g16g_effective_max_power_mw},
    initdata::{write_region_c, MmioRegionEntry, ResumeTableEntry, StatusControlHeader},
    microseq::{encode_notifier_list, MicroseqBarrierParams, MicroseqOuterSlotParams, MicroseqQueueParams},
    proto::{
        encode_enable_processing, encode_publish_initdata, encode_work_kick, layout, ChannelIndex, QueuePriority,
        RtkitEndpoint, Stage,
    },
    put_u64, WireStruct,
};
use crate::hw::{g16g, regs::sgx, HardwareId, GpuRevision, MmioAccess, MmioKind};

/// `struct PDAGXState` of PDAGXAddOn.h.
#[repr(C)]
pub struct State {
    hz: u64,
    alternate_hz: u64,
    core_uv: u32,
    sram_uv: u32,
    index: [u32; 2],
}

/// `struct PDAGXServices` of PDAGXAddOn.h.
#[repr(C)]
pub struct Services {
    version: u32,
    state_count: u32,
    states: *const State,
    revision: u32,
    pub(crate) core_mask: u32,
    memory_channels: u32,
    random: u32,
    context: *mut c_void,
    map: extern "C" fn(*mut c_void, u32, u64, u64, u64, u32) -> c_int,
    back: extern "C" fn(*mut c_void, u32, u64, u64, u32) -> c_int,
    alias: extern "C" fn(*mut c_void, u32, u64, u64, u64, u32) -> c_int,
    write: extern "C" fn(*mut c_void, u32, u64, *const c_void, u32) -> c_int,
    read: extern "C" fn(*mut c_void, u32, u64, *mut c_void, u32) -> c_int,
    unmap: extern "C" fn(*mut c_void, u32, u64, u64, c_int) -> c_int,
    install: extern "C" fn(*mut c_void, u32) -> c_int,
    release: extern "C" fn(*mut c_void, u32) -> c_int,
    publish: extern "C" fn(*mut c_void),
    send: extern "C" fn(*mut c_void, u32, u64) -> c_int,
    wait: extern "C" fn(*mut c_void) -> c_int,
    read_register: extern "C" fn(*mut c_void, u32) -> u32,
    write_register: extern "C" fn(*mut c_void, u32, u32),
    log: extern "C" fn(*mut c_void, *const u8, u32),
}

pub(crate) const VERSION: u32 = 3;

/* PDAGXSpace's spaces and kinds */
pub(crate) const FIRMWARE: u32 = 0;
pub(crate) const CONTEXT_0: u32 = 1;
const CONTEXT_1: u32 = 2;
pub(crate) const PRIVATE: u32 = 0;
pub(crate) const SHARED: u32 = 1;
const SHARED_READ_ONLY: u32 = 2;
const DEVICE: u32 = 3;
const DEVICE_READ_ONLY: u32 = 4;
pub(crate) const GPU: u32 = 5;
pub(crate) const GPU_READ_ONLY: u32 = 6;

pub(crate) const PAGE: u64 = 0x4000;
const BOOT_QUEUE: u64 = 0xffff_fc20_c000_4980;
const BOOT_POINTERS: u64 = 0xffff_fc20_0001_50c0;
const BOOT_RING: u64 = 0xffff_fc20_c001_50c0;
const BOOT_JOBS: u64 = 0xffff_fc20_0000_0030;
const BOOT_CONTEXT: u64 = 0xffff_fc20_c050_8080;
const BOOT_BARRIER: u64 = 0xffff_fc20_c052_0080;
const BOOT_STAMP: u64 = 0xffff_fc20_0013_8000;
pub(crate) const COMPUTE_STATS: u64 = 0xffff_fc20_c500_8000;
const REGION_A: u64 = 0xffff_fc20_0010_8000;
const REGION_C: u64 = 0xffff_fc20_000f_8000;
const STATUS_A: u64 = 0xffff_fc20_0003_f180;
const STATUS_B: u64 = 0xffff_fc20_0003_0000;
const RUNTIME: u64 = 0xffff_fc20_0003_4f88;
const BARRIER_STATUS: u64 = 0xffff_fc20_0003_f190;
/// Work channel 1 carries the fragment stage at the highest priority.
const BOOT_CHANNEL: usize = 1;
const EVENT_CHANNEL: usize = 13;
const TRACE_CHANNEL: usize = 14;
const EVENT_SLOTS: u32 = 256;
const TRACE_SLOTS: u32 = 512;
const OPENING_BYTES: u32 = 20 * 8;
const OPERANDS: u64 = 0x70_0000_0000;
pub(crate) const TIMEOUT_MS: u32 = 5000;

/// The step that failed.
pub(crate) struct Failed(pub(crate) c_int);
pub(crate) type Result<T = ()> = core::result::Result<T, Failed>;

/// Too big for a kernel stack. `start` runs once, on one thread.
struct Staging {
    bundle: [u8; g16g::BUNDLE_SIZE],
    region_c: [u8; PAGE as usize],
}
struct Once(core::cell::UnsafeCell<Staging>, core::sync::atomic::AtomicBool);
// SAFETY: only whoever sets the flag first touches the buffer.
unsafe impl Sync for Once {}
static STAGING: Once = Once(
    core::cell::UnsafeCell::new(Staging { bundle: [0; g16g::BUNDLE_SIZE], region_c: [0; PAGE as usize] }),
    core::sync::atomic::AtomicBool::new(false),
);

struct Line {
    text: [u8; 180],
    used: usize,
}
impl Write for Line {
    fn write_str(&mut self, s: &str) -> core::fmt::Result {
        for &b in s.as_bytes() {
            if self.used < self.text.len() {
                self.text[self.used] = b;
                self.used += 1;
            }
        }
        Ok(())
    }
}

pub(crate) struct Gpu<'a> {
    pub(crate) s: &'a Services,
    pub(crate) step: c_int,
}

impl Gpu<'_> {
    pub(crate) fn ok(&self, result: c_int) -> Result {
        if result != 0 { Ok(()) } else { Err(Failed(self.step)) }
    }
    pub(crate) fn say(&self, args: core::fmt::Arguments<'_>) {
        let mut line = Line { text: [0; 180], used: 0 };
        let _ = line.write_fmt(args);
        (self.s.log)(self.s.context, line.text.as_ptr(), line.used as u32);
    }
    pub(crate) fn map(&self, va: u64, physical: u64, size: u64, kind: u32) -> Result {
        self.ok((self.s.map)(self.s.context, FIRMWARE, va, physical, size, kind))
    }
    pub(crate) fn back(&self, space: u32, va: u64, size: u64, kind: u32) -> Result {
        self.ok((self.s.back)(self.s.context, space, va, size, kind))
    }
    pub(crate) fn write_in(&self, space: u32, va: u64, data: &[u8]) -> Result {
        self.ok((self.s.write)(self.s.context, space, va, data.as_ptr().cast(), data.len() as u32))
    }
    pub(crate) fn write(&self, va: u64, data: &[u8]) -> Result {
        self.write_in(FIRMWARE, va, data)
    }
    pub(crate) fn read_u32(&self, va: u64) -> Result<u32> {
        let mut raw = [0u8; 4];
        self.ok((self.s.read)(self.s.context, FIRMWARE, va, raw.as_mut_ptr().cast(), 4))?;
        Ok(u32::from_le_bytes(raw))
    }
    pub(crate) fn reg(&self, offset: usize) -> u32 {
        (self.s.read_register)(self.s.context, offset as u32)
    }
    pub(crate) fn set_reg(&self, offset: usize, value: u32) {
        (self.s.write_register)(self.s.context, offset as u32, value)
    }
    pub(crate) fn send(&self, endpoint: RtkitEndpoint, message: u64) -> Result {
        self.ok((self.s.send)(self.s.context, endpoint as u32, message))
    }
    pub(crate) fn encoded<T, E>(&self, result: core::result::Result<T, E>) -> Result<T> {
        result.map_err(|_| Failed(self.step))
    }
    pub(crate) fn unmap(&self, space: u32, va: u64, size: u64, freeing: bool) -> Result {
        self.ok((self.s.unmap)(self.s.context, space, va, size, c_int::from(freeing)))
    }
    pub(crate) fn alias(&self, space: u32, low: u64, high: u64, size: u64, kind: u32) -> Result {
        self.ok((self.s.alias)(self.s.context, space, low, high, size, kind))
    }
    pub(crate) fn install(&self, space: u32) -> Result {
        self.ok((self.s.install)(self.s.context, space))
    }
    pub(crate) fn release(&self, space: u32) -> Result {
        self.ok((self.s.release)(self.s.context, space))
    }
    /// Lets the firmware work for a millisecond. False once it has crashed.
    pub(crate) fn alive(&self) -> bool {
        (self.s.wait)(self.s.context) != 0
    }
    pub(crate) fn publish(&self) {
        (self.s.publish)(self.s.context)
    }
    pub(crate) fn read(&self, va: u64, into: &mut [u8]) -> Result {
        self.ok((self.s.read)(self.s.context, FIRMWARE, va, into.as_mut_ptr().cast(), into.len() as u32))
    }
    /// The control channel's read, done and producer cursors.
    pub(crate) fn control(&self) -> [u32; 3] {
        [
            self.reg(sgx::CHANNEL_CONS_BASE + 0xc0),
            self.reg(sgx::CHANNEL_CONS_BASE + 0xc8),
            self.reg(sgx::CHANNEL_PROD_BASE + 0x60),
        ]
    }

    /// The register windows, one unmapped page apart, and the table that tells the firmware about them.
    fn windows(&self, dt: &DeviceTreeConfig, entries: &mut [(usize, MmioRegionEntry); 19]) -> Result {
        let profile = g16g::CHIP_T8132_G16G.boot_profile;
        let channels = dt.power.active_mcc_mask.unwrap_or(profile.default_active_mcc_mask).max(1);
        let interrupt = profile.firmware_sw_interrupt.unwrap_or(0);
        let mut cursor = g16g::REGISTER_VA_BASE;

        for (spec, entry) in g16g::MMIO_APERTURES.iter().zip(entries.iter_mut()) {
            let (physical, size) = match spec.kind {
                MmioKind::SoftwareInterrupt => (interrupt & !(PAGE - 1), spec.size),
                MmioKind::StridedMcc { stride_shift } => (
                    spec.phys_base + (u64::from(channels.trailing_zeros()) << stride_shift),
                    u64::from(channels.count_ones()) * spec.elem_stride,
                ),
                _ => (spec.phys_base, spec.size),
            };
            let skew = physical & (PAGE - 1);
            let kind = match spec.access {
                MmioAccess::ReadOnly => DEVICE_READ_ONLY,
                MmioAccess::ReadWrite => DEVICE,
            };
            let whole = (skew + size + PAGE - 1) & !(PAGE - 1);

            if cursor + whole + PAGE > g16g::REGISTER_VA_LIMIT || physical < PAGE {
                return Err(Failed(self.step));
            }
            if let MmioKind::StridedMcc { stride_shift } = spec.kind {
                let mut va = cursor + skew;
                for bit in (0..32).filter(|bit| channels & (1 << bit) != 0) {
                    self.map(va, spec.phys_base + (bit << stride_shift), spec.elem_stride, kind)?;
                    va += spec.elem_stride;
                }
            } else {
                self.map(cursor, physical - skew, whole, kind)?;
            }
            *entry = (
                spec.slot,
                MmioRegionEntry::new(physical, cursor + skew, size as u32, spec.elem_stride as u32,
                    spec.sgx_relative, spec.access as u32),
            );
            cursor += whole + PAGE;
        }
        self.map(0xffff_fc20_0002_0000, g16g::SGX_PHYS_BASE + sgx::CHANNEL_PROD_BASE as u64, PAGE, SHARED_READ_ONLY)?;
        self.map(0xffff_fc20_0002_8000, g16g::SGX_PHYS_BASE + sgx::CHANNEL_CONS_BASE as u64, PAGE, SHARED)
    }

    /// The memory the firmware works in.
    fn memory(&self) -> Result {
        for &(va, size) in &g16g::FIRMWARE_HEAPS {
            self.back(FIRMWARE, va, size as u64, PRIVATE)?;
        }
        for &va in &g16g::SHARED_PAGES {
            self.back(FIRMWARE, va, PAGE, SHARED)?;
        }
        self.back(FIRMWARE, 0xffff_fc20_001b_8000, PAGE, SHARED_READ_ONLY)?;
        self.back(FIRMWARE, COMPUTE_STATS, PAGE, PRIVATE)?;
        self.write(0xffff_fc20_001b_0000, &1u32.to_le_bytes())?;
        let resume = ResumeTableEntry::new(0x70_0000_1822);
        for i in 0..96 {
            self.write(0xffff_fc20_001b_8000 + i * ResumeTableEntry::WIRE_SIZE as u64, resume.wire_as_bytes())?;
        }
        for &(va, size) in &[
            (0x70_0000_0000u64, 0x8c000u64),
            (0x70_0009_0000, 0xc0000),
            (0x70_0015_8000, 0x94000),
            (0x70_001f_0000, 0x84000),
        ] {
            self.back(CONTEXT_0, va, size, GPU_READ_ONLY)?;
        }
        for &(low, high) in &[
            (0x70_0027_8000u64, 0xffff_fc20_0012_8000u64),
            (0x70_0028_0000, 0xffff_fc20_0013_0000),
        ] {
            self.alias(CONTEXT_0, low, high, PAGE, GPU)?;
        }
        for &(va, size, kind) in &[
            (0xffff_fc20_c000_0000u64, 0x8000u64, PRIVATE),
            (0xffff_fc20_0001_0000, 0x8000, SHARED),
            (0xffff_fc20_c001_0000, 0x8000, PRIVATE),
            (0xffff_fc20_0000_0000, PAGE, SHARED),
            (0xffff_fc20_c050_8000, PAGE, SHARED),
            (0xffff_fc20_c052_0000, PAGE, PRIVATE),
            (BOOT_STAMP, PAGE, SHARED),
            (g16g::CONTROL_DATA_VA, PAGE, PRIVATE),
            (g16g::CONTROL_AUX_VA, PAGE, SHARED),
            (0xffff_fc21_8100_0000, PAGE, SHARED),
            (0xffff_fc21_8100_8000, PAGE, SHARED),
        ] {
            self.back(FIRMWARE, va, size, kind)?;
        }
        Ok(())
    }

    /// Clocks, power and temperature limits, and the root that points to all of it.
    fn settings(&self, dt: &DeviceTreeConfig, id: &HardwareId, entries: &[(usize, MmioRegionEntry)],
        staging: &mut Staging) -> Result {
        let chip = &g16g::CHIP_T8132_G16G;
        let mut extra = [0u8; g16g::EXTRA0_SIZE];
        let enable = StatusControlHeader { state: 0u32.into(), enable: 1u32.into() };

        self.encoded(encode_bundle_g16g(&mut staging.bundle, chip, dt, id, entries, self.s.random))?;
        self.write(g16g::BUNDLE_ADDRESS, &staging.bundle)?;
        let (limit, release, power) = self.encoded(encode_extra0_g16g(&staging.bundle, &mut extra))?;
        self.write(layout::FW_VA_BASE + g16g::EXTRA0_OFFSET, &extra)?;
        self.say(format_args!("limits: {} mW, slows down at {} C until {} C, {} states up to {} MHz", power,
            limit / 100, release / 100, dt.core_opps.len(), dt.max_freq_mhz()));
        self.encoded(write_region_c(&mut staging.region_c, chip.boot_profile,
            Some(g16g_effective_max_power_mw(chip, dt))))?;
        self.write(REGION_C, &staging.region_c)?;
        self.write(STATUS_A, enable.wire_as_bytes())?;
        self.write(STATUS_B, enable.wire_as_bytes())?;
        self.write(g16g::ROOT_ADDRESS, &g16g::encode_root_pointers_g16g())
    }

    /// The first queue, its barrier, and the buffers the first commands name.
    fn queue(&self) -> Result {
        let codec = g16g::CODEC_G16G;
        let mut queue = [0u8; 0xb0];
        let mut pointers = [0u8; 0x60];
        let mut context = [0u8; 0x40];
        let mut jobs = [0u8; 0x18];
        let mut barrier = [0u8; 0x40];

        self.encoded((codec.encode_ring_state)(0x500, 2, &mut pointers))?;
        self.encoded(encode_notifier_list(BOOT_JOBS, &mut jobs))?;
        self.encoded((codec.encode_context)(&mut context))?;
        self.encoded((codec.encode_queue_info)(
            &MicroseqQueueParams {
                pointers_va: BOOT_POINTERS,
                ring_va: BOOT_RING,
                jobs_va: BOOT_JOBS,
                private_va: BOOT_QUEUE + 0xb0,
                context_va: BOOT_CONTEXT,
                uuid: 1,
                priority: 0,
                is_compute: false,
            },
            &mut queue,
        ))?;
        self.encoded((codec.encode_barrier)(
            &MicroseqBarrierParams {
                wait_stamp_va: BOOT_STAMP,
                wait_value: 0,
                wait_event_slot: 0,
                stamp_self: 1,
                uuid: 1,
                external: false,
                wait_fw_ts: false,
                internal_barrier_type: 0,
            },
            &mut barrier,
        ))?;
        self.write(BOOT_POINTERS, &pointers)?;
        self.write(BOOT_JOBS, &jobs)?;
        self.write(BOOT_CONTEXT, &context)?;
        self.write(BOOT_QUEUE, &queue)?;
        self.write(BOOT_BARRIER, &barrier)?;
        self.write(BOOT_RING, &BOOT_BARRIER.to_le_bytes())?;
        self.write(BOOT_RING + 8, &BOOT_BARRIER.to_le_bytes())?;
        self.write(g16g::CONTROL_DATA_VA, &g16g::encode_opening_flist())?;

        self.back(CONTEXT_1, OPERANDS, 0x40_0000, GPU)?;
        self.back(CONTEXT_1, g16g::OPERAND_TABLE_VA, 0x1_0000, GPU)?;
        for buffer in 0..20 {
            self.back(CONTEXT_1, g16g::opening_operand_page(buffer * 512), 0x20_0000, GPU)?;
        }
        let mut row = [0u8; 256];
        for first in (0..20 * 512).step_by(32) {
            for i in 0..32 {
                put_u64(&mut row, i * 8, g16g::opening_operand_page(first + i));
            }
            self.write_in(CONTEXT_1, OPERANDS + (first * 8) as u64, &row)?;
        }
        self.install(CONTEXT_0)?;
        self.install(CONTEXT_1)
    }

    fn channels(&self) {
        for i in 0..ChannelIndex::WORK_TX_COUNT {
            let (done, produced) = g16g::WORK_STATES[i];
            self.set_reg(sgx::CHANNEL_CONS_BASE + done, 0);
            self.set_reg(sgx::CHANNEL_CONS_BASE + done + 8, 0);
            self.set_reg(sgx::CHANNEL_PROD_BASE + produced, 0);
        }
        self.set_reg(sgx::CHANNEL_CONS_BASE + 0xc0, 0);
        self.set_reg(sgx::CHANNEL_CONS_BASE + 0xc8, 0);
        self.set_reg(sgx::CHANNEL_PROD_BASE + 0x60, 1);
    }

    pub(crate) fn until(&self, mut done: impl FnMut() -> Result<bool>) -> Result {
        for _ in 0..TIMEOUT_MS {
            if done()? {
                return Ok(());
            }
            if !self.alive() {
                self.say(format_args!("the firmware crashed"));
                return Err(Failed(self.step));
            }
        }
        Err(Failed(self.step))
    }

    /// Reads what the firmware reported and hands the space back to it. Returns whether `expected` came.
    pub(crate) fn reports(&self, expected: Option<&ExpectedOperandReceipt>) -> Result<bool> {
        let event = g16g::channel_desc(g16g::BUNDLE_ADDRESS, EVENT_CHANNEL);
        let trace = g16g::channel_desc(g16g::BUNDLE_ADDRESS, TRACE_CHANNEL);
        let produced = layout::RX_STATE_PRODUCER_OFFSET as u64;
        let mut taken = self.read_u32(event.states[0])?;
        let ready = self.read_u32(event.states[0] + produced)?;
        let mut came = false;

        if taken >= EVENT_SLOTS || ready >= EVENT_SLOTS {
            self.say(format_args!("its reports stand at {} of {}, out of range", taken, ready));
            return Err(Failed(self.step));
        }
        while taken != ready {
            let mut raw = [0u8; layout::RX_REPORT_ENTRY_SIZE];
            let at = event.states[1] + u64::from(taken) * raw.len() as u64;

            self.read(at, &mut raw)?;
            taken = (taken + 1) % EVENT_SLOTS;
            self.write(event.states[0], &taken.to_le_bytes())?;
            match self.encoded(RxReport::decode(&raw))? {
                RxReport::Progress { .. } => {}
                RxReport::OperandPoolReceipt(receipt) 
                    if !came && expected.is_some_and(|e| e.matches(&receipt)) => came = true,
                RxReport::TvbGrowth(request) => crate::render::grow(self, &request)?,
                RxReport::TvbOutOfMemory(report) => crate::render::overflowed(self, &report)?,
                other => {
                    let mut words = [0u32; layout::RX_REPORT_ENTRY_SIZE / 4];

                    for (word, bytes) in words.iter_mut().zip(raw.chunks_exact(4)) {
                        *word = u32::from_le_bytes([bytes[0], bytes[1], bytes[2], bytes[3]]);
                    }
                    self.say(format_args!("unexpected report: {:x?}", other));
                    self.say(format_args!("  all of it: {:x?}", words));
                    return Err(Failed(self.step));
                }
            }
        }
        let ready = self.read_u32(trace.states[0] + produced)?;
        if ready >= TRACE_SLOTS {
            self.say(format_args!("its trace stands at {}, out of range", ready));
            return Err(Failed(self.step));
        }
        if self.read_u32(trace.states[0])? != ready {
            self.write(trace.states[0], &ready.to_le_bytes())?;
        }
        Ok(came)
    }

    /// The GPU's first command: two barriers with nothing to wait for. The firmware takes its operand
    /// pages with it, and reports them.
    fn first_command(&mut self) -> Result {
        let (read, produced) = g16g::WORK_STATES[BOOT_CHANNEL];
        let read = sgx::CHANNEL_CONS_BASE + read;
        let mut slot = [0u8; layout::OUTER_TX_ENTRY_SIZE];
        let expected = ExpectedOperandReceipt {
            asid: 1,
            bank_id: 0,
            support_va: g16g::CONTROL_DATA_VA,
            table_va: g16g::OPERAND_TABLE_VA,
            previous_end_va: g16g::OPERAND_TABLE_VA,
            added_bytes: OPENING_BYTES,
        };

        self.write(BARRIER_STATUS, &[0u8; 8])?;
        self.encoded((g16g::CODEC_G16G.encode_outer_slot)(
            &MicroseqOuterSlotParams {
                stage: Stage::Fragment,
                queue_va: BOOT_QUEUE,
                head: 2,
                event_slot: 1,
                is_first: true,
                tag: 1,
            },
            &mut slot,
        ))?;
        self.write(g16g::channel_desc(g16g::BUNDLE_ADDRESS, BOOT_CHANNEL).ring, &slot)?;
        self.publish();
        self.set_reg(sgx::CHANNEL_PROD_BASE + produced, 1);
        self.until(|| {
            Ok(self.read_u32(g16g::CONTROL_DATA_VA + 0x48)? == OPENING_BYTES
                && self.read_u32(g16g::CONTROL_AUX_VA)? <= 1)
        })
        .inspect_err(|_| {
            self.say(format_args!("the firmware did not take its operand pages: {:x?}",
                self.read_u32(g16g::CONTROL_DATA_VA + 0x48).ok()))
        })?;

        self.step = 9;
        self.send(RtkitEndpoint::Doorbell, encode_work_kick(QueuePriority::Realtime, Stage::Fragment))?;
        let mut came = false;
        self.until(|| {
            came |= self.reports(Some(&expected))?;
            Ok(came && self.reg(read) == 1 && self.reg(read + 8) == 1 && self.read_u32(BOOT_POINTERS + 0x30)? == 2)
        })
        .inspect_err(|_| {
            self.say(format_args!("the first command did not finish: read {}, done {}, queue at {:?}, report {}",
                self.reg(read), self.reg(read + 8), self.read_u32(BOOT_POINTERS + 0x30).ok(),
                if came { "came" } else { "missing" }))
        })?;
        self.say(format_args!("the GPU ran its first command"));
        Ok(())
    }

    fn start(&mut self, dt: &DeviceTreeConfig, id: &HardwareId, staging: &mut Staging) -> Result {
        let mut entries = [(0usize, MmioRegionEntry::new(0, 0, 0, 0, 0, 0)); 19];

        self.step = 1;
        self.back(FIRMWARE, g16g::ROOT_ADDRESS, PAGE, SHARED_READ_ONLY)?;
        self.back(FIRMWARE, g16g::BUNDLE_ADDRESS, g16g::BUNDLE_SIZE as u64 + PAGE, PRIVATE)?;
        self.back(FIRMWARE, STATUS_B, 0xc4000, SHARED)?;
        self.back(FIRMWARE, REGION_A, PAGE, SHARED_READ_ONLY)?;
        self.back(FIRMWARE, REGION_C, PAGE, SHARED_READ_ONLY)?;
        self.back(FIRMWARE, 0xffff_fc20_c050_0000, PAGE, PRIVATE)?;
        self.step = 2;
        self.windows(dt, &mut entries)?;
        self.step = 3;
        self.memory()?;
        self.step = 4;
        self.settings(dt, id, &entries, staging)?;
        self.step = 5;
        self.queue()?;
        self.channels();
        self.publish();

        self.step = 6;
        self.send(RtkitEndpoint::Firmware, encode_publish_initdata(g16g::ROOT_ADDRESS))?;
        self.until(|| Ok(self.read_u32(STATUS_A + 0x14)? == 1))?;
        self.say(format_args!("the firmware took its settings"));

        self.step = 7;
        self.write(g16g::BUNDLE_ADDRESS + 0x1df40, &g16g::encode_opening_control())?;
        let before = self.control();
        if before != [1, 1, 1] {
            self.say(format_args!("its command channel stands at {:?}, not at 1", before));
            return Err(Failed(self.step));
        }
        self.set_reg(sgx::CHANNEL_PROD_BASE + 0x60, 3);
        self.write(RUNTIME, &0xffff_fc21_8100_0000u64.to_le_bytes())?;
        self.write(RUNTIME + 8, &0xffff_fc21_8100_8000u64.to_le_bytes())?;
        self.write(RUNTIME + 0x4c, &1u32.to_le_bytes())?;
        self.publish();
        for _ in 0..100 {
            self.ok((self.s.wait)(self.s.context))?;
        }
        self.send(RtkitEndpoint::Doorbell, encode_enable_processing())?;
        self.until(|| Ok(self.control() == [3, 3, 3] && self.read_u32(0xffff_fc20_0003_f19c)? == 1))
            .inspect_err(|_| self.say(format_args!("its command channel stopped at {:?}", self.control())))?;
        self.say(format_args!("the firmware took its first commands"));

        self.step = 8;
        self.first_command()
    }
}

/// `start` of PDAGXAddOn.h.
///
/// # Safety
/// `services` must be what PDAGXAddOn.h says, and stay so until this returns.
pub(crate) unsafe extern "C" fn start(services: *const Services) -> c_int {
    // SAFETY: the caller's promise.
    let s = unsafe { &*services };
    let mut gpu = Gpu { s, step: -1 };

    if s.version != VERSION || s.state_count < 2 || s.state_count > 16 {
        return -1;
    }
    if STAGING.1.swap(true, core::sync::atomic::Ordering::AcqRel) {
        gpu.say(format_args!("the settings were given already"));
        return -1;
    }
    let mut dt = DeviceTreeConfig::default();
    // SAFETY: the caller's promise.
    for state in unsafe { core::slice::from_raw_parts(s.states, s.state_count as usize) } {
        let mut opp = CoreOpp {
            freq_hz: state.hz,
            alternate_freq_hz: (state.alternate_hz != 0).then_some(state.alternate_hz),
            perf_index: Some(state.index),
            ..CoreOpp::default()
        };
        opp.core_microvolts.push(state.core_uv);
        opp.sram_microvolts.push(state.sram_uv);
        dt.core_opps.push(opp);
    }
    dt.power.gpc_enabled = g16g::CHIP_T8132_G16G.boot_profile.default_gpc_enabled;
    dt.power.active_mcc_mask = (s.memory_channels != 0).then_some(s.memory_channels);
    let mut core_masks = [0u32; 8];
    core_masks[0] = s.core_mask;
    let id = HardwareId {
        id_version: 0,
        id_counts_1: 0,
        id_counts_2: 0,
        id_clusters: 0,
        hw_gen: g16g::CHIP_T8132_G16G.expected_hw_gen,
        hw_variant: g16g::CHIP_T8132_G16G.expected_hw_variant,
        raw_revision: s.revision as u8,
        revision: GpuRevision::from_raw(s.revision as u8),
        cores_per_cluster: 10,
        clusters_per_die: 1,
        num_dies: 1,
        core_masks,
    };
    // SAFETY: the flag above makes this the only reference.
    match gpu.start(&dt, &id, unsafe { &mut *STAGING.0.get() }) {
        Ok(()) => 0,
        Err(Failed(step)) => {
            gpu.say(format_args!("stopped at step {}", step));
            step
        }
    }
}
