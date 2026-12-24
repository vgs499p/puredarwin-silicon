// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) The Gravity Linux Contributors
// Copyright (c) 2026 The PureDarwin Project
//! Programs, their queues, and compute jobs (drawing is in render.rs): Gravity's transport/microseq.rs and the M4's part of its
//! transport/scheduled_compute.rs, over PDAppleAGX's services. Every queue and program has a place of
//! its own in the firmware's space, so nothing here hands out addresses.

use core::ffi::{c_int, c_void};

use crate::fw::{
    control::CloseContextMsg,
    microseq::{encode_notifier_list, MicroseqAttachment, MicroseqBarrierParams, MicroseqComputeParams, MicroseqOuterSlotParams, MicroseqQueueParams,
        MICROSEQ_MAX_ATTACHMENTS},
    proto::{encode_enable_processing, encode_work_kick, layout, ChannelIndex, QueuePriority, RtkitEndpoint, Stage},
    put_u32, put_u64,
    render::{OperandSupportDirectFList, OperandTableEntry, OPERAND_TABLE_SIZE},
    FwPtr, WireStruct,
};
use crate::hw::{g16g, regs::sgx, OperandPoolSpec, OperandStageSpec};
use crate::linux::uapi::{drm_asahi_attachment, drm_asahi_cmd_compute, drm_asahi_cmd_render};
use crate::render;
use crate::start::{
    self, Failed, Gpu, Result, Services, COMPUTE_STATS, CONTEXT_0, FIRMWARE, GPU, GPU_READ_ONLY, PAGE, PRIVATE, SHARED,
};

pub(crate) const BUSY: c_int = -2;
pub(crate) const REFUSED: c_int = -3;
pub(crate) const NO_MEMORY: c_int = -4;
/// A program's space is its context's number and this. The first ones are the firmware's.
const FIRST_PROGRAM: u32 = CONTEXT_0 + 4;
const LAST_PROGRAM: u32 = CONTEXT_0 + 63;

/* the firmware's space: a piece for every queue, then one for every program */
pub(crate) const ARENA: u64 = 0xffff_fc22_0000_0000;
const QUEUE_SPAN: u64 = 0x80_0000;
pub(crate) const QUEUES: u32 = 32;
pub(crate) const PROGRAMS: u64 = ARENA + QUEUES as u64 * QUEUE_SPAN;
pub(crate) const PROGRAM_SPAN: u64 = 0x1_0000;

/* in a queue's piece. An unmapped page follows each part */
const JOBS: u64 = 0;
const CONTEXT: u64 = 0x8000;
const TAILS: u64 = 0x1_0000;
const LANES: u64 = 0x2_0000;
const LANE_SPAN: u64 = 0x2_0000;
const POINTERS: u64 = 0x8000;
const RING: u64 = 0x1_0000;
const STAMPS: u64 = 0x1_8000;
const DRIVER_STAMP: u64 = 0x80;
const SLOTS: u64 = 0x10_0000;
const SLOT_SPAN: u64 = 0x1_8000;
const SLOT_COUNT: usize = 32;

/* in a job's slot: three pages the GPU reads too, one we read, one for the firmware */
const SEEN: u64 = 3 * PAGE;
const WORK: u64 = 0x8000;
const PROGRAM: u64 = 0x9000;
const NOTIFIER: u64 = 0xc000;
const THRESHOLD: u64 = 0x1_0100;
const TIME_START: u64 = 0x1_0200;
const TIME_END: u64 = 0x1_0208;
pub(crate) const ITEMS: u64 = 0x1_1000;

/* in a program's kernel range: what its jobs share at the start, what each queue needs at the end */
pub(crate) const KERNEL_SIZE: u64 = 0x5000_0000;
pub(crate) const GUARD: u64 = 2 * PAGE;
const STATE_SPAN: u64 = 0x2_0000;
pub(crate) const QUEUE_KERNEL_SPAN: u64 = 0x4_0000;
const SCRATCH: u64 = 0x8000;
const SCRATCH_SIZE: u64 = 0x2_0000;
const MARKER: u64 = 0x3_0000;
const TRAMPOLINES: u64 = 0x3_8000;

const RING_ENTRIES: u32 = 256;
const CONTROL_RING: usize = 12;

const POOL: OperandStageSpec = match g16g::OPERAND_SPEC_G16G {
    OperandPoolSpec::DirectFList { compute, .. } => compute,
    _ => panic!(),
};
const FIRST_POOL: u32 = 3;
const POOL_BUFFERS: u64 = POOL.alloc_buffers as u64;
const TABLE: u64 = POOL.directory_size as u64 + GUARD;
const STATE: u64 = TABLE + OPERAND_TABLE_SIZE + GUARD;
const BUFFERS: u64 = STATE + STATE_SPAN;

#[repr(C)]
#[derive(Copy, Clone, Default)]
struct Slot {
    /// 0 not made yet, 1 ready, 2 in use, 3 finished but maybe still in the firmware's cache
    state: u8,
    /// For a drawing, 1 and what it has of its program's heap.
    drawing: u8,
    scene: u8,
    area: u8,
    /// What the job's last lane writes when it is done, and for a drawing also its first.
    stamp: u32,
    tiled: u32,
}

#[repr(C)]
#[derive(Copy, Clone, Default)]
struct Lane {
    written: u32,
    jobs: u32,
}

/// One queue. PDAppleAGX keeps it for us, zeroed at first.
#[repr(C)]
pub(crate) struct Queue {
    pub(crate) space: u32,
    number: u32,
    pub(crate) kernel: u64,
    lanes: [Lane; 3],
    jobs: u32,
    finished: u64,
    /// The slots of the jobs that are running, oldest first: `finished` to `jobs`.
    order: [u8; SLOT_COUNT],
    slots: [Slot; SLOT_COUNT],
}

pub(crate) type Piece = (u32, u64, u64, u32);

/// Backs all of the pieces or none.
pub(crate) fn back_all(gpu: &Gpu<'_>, pieces: impl Iterator<Item = Piece> + Clone) -> Result {
    for (i, (space, va, size, kind)) in pieces.clone().enumerate() {
        if let Err(e) = gpu.back(space, va, size, kind) {
            let _ = free_all(gpu, pieces.take(i));
            return Err(e);
        }
    }
    Ok(())
}

pub(crate) fn free_all(gpu: &Gpu<'_>, pieces: impl Iterator<Item = Piece>) -> Result {
    let mut result = Ok(());
    for (space, va, size, _) in pieces {
        result = gpu.unmap(space, va, size, true).and(result);
    }
    result
}

fn program_pieces(space: u32, kernel: u64) -> impl Iterator<Item = Piece> + Clone {
    let support = support(space);
    [
        (space, kernel, POOL.directory_size as u64, GPU),
        (space, kernel + TABLE, OPERAND_TABLE_SIZE, GPU),
        (space, kernel + STATE, g16g::CHIP_T8132_G16G.boot_profile.operand_state_bytes, GPU),
        (FIRMWARE, support, PAGE, SHARED),
        (FIRMWARE, support + GUARD, PAGE, SHARED),
    ]
    .into_iter()
    .chain((0..POOL_BUFFERS).map(move |i| (space, buffer(kernel, i), POOL.buffer_size as u64, GPU)))
}

pub(crate) const fn support(space: u32) -> u64 {
    PROGRAMS + (space - CONTEXT_0) as u64 * PROGRAM_SPAN
}
const fn buffer(kernel: u64, i: u64) -> u64 {
    kernel + BUFFERS + i * POOL.buffer_stride
}

/// The memory a program's shaders keep their operands in: free pages, and a list of them.
fn open_program(gpu: &mut Gpu<'_>, space: u32, kernel: u64) -> Result {
    gpu.step = 20;
    if !(FIRST_PROGRAM..=LAST_PROGRAM).contains(&space) || kernel % POOL.directory_size as u64 != 0 {
        return Err(Failed(gpu.step));
    }
    back_all(gpu, program_pieces(space, kernel))?;
    let filled = fill_program(gpu, space, kernel);
    if filled.is_err() {
        let _ = close_program(gpu, space, kernel);
    }
    filled
}

fn fill_program(gpu: &Gpu<'_>, space: u32, kernel: u64) -> Result {
    let pages = POOL.buffer_size as u64 / 0x1000;
    let capacity = POOL.directory_size as u64 / 8;
    let mut row = [0u8; 256];

    /* the list goes round: it is written over and over until the directory is full */
    for first in (0..capacity).step_by(32) {
        for i in 0..32 {
            let page = (first + i) % (POOL_BUFFERS * pages);
            put_u64(&mut row, i as usize * 8, buffer(kernel, page / pages) + page % pages * 0x1000);
        }
        gpu.write_in(space, kernel + first * 8, &row)?;
    }
    for i in 0..POOL_BUFFERS {
        let entry = OperandTableEntry::new(buffer(kernel, i) | POOL.table_flag);
        gpu.write_in(space, kernel + TABLE + i * 0x40, entry.wire_as_bytes())?;
    }
    let pool = FIRST_POOL + (space - FIRST_PROGRAM);
    let total = (POOL_BUFFERS * pages) as u32;
    let at = support(space);
    let mut s = OperandSupportDirectFList::default();
    s.slot_hi = u64::from(pool).into();
    s.slot = pool.into();
    s.directory = kernel.into();
    s.dir_capacity = (capacity as u32).into();
    s.registered_pages = (total % capacity as u32).into();
    s.total_pages = total.into();
    s.auxiliary = FwPtr::from_va(at + GUARD);
    gpu.write(at, s.wire_as_bytes())?;
    gpu.install(space)
}

fn close_program(gpu: &mut Gpu<'_>, space: u32, kernel: u64) -> Result {
    gpu.step = 21;
    if !(FIRST_PROGRAM..=LAST_PROGRAM).contains(&space) {
        return Err(Failed(gpu.step));
    }
    flush(gpu)?;
    let drawing = render::detach(gpu, space);
    free_all(gpu, program_pieces(space, kernel)).and(drawing).and(gpu.release(space))
}

/// Sends one message over the control channel. Returns where the channel stands behind it.
pub(crate) fn post(gpu: &Gpu<'_>, message: &[u8; layout::CONTROL_ENTRY_SIZE]) -> Result<u32> {
    let ring = g16g::channel_desc(g16g::BUNDLE_ADDRESS, CONTROL_RING).ring;
    let [_, done, producer] = gpu.control();
    let next = (producer + 1) % RING_ENTRIES;

    if done >= RING_ENTRIES || producer >= RING_ENTRIES || next == done {
        gpu.say(format_args!("its command channel stands at {:?}", gpu.control()));
        return Err(Failed(gpu.step));
    }
    gpu.write(ring + u64::from(producer) * message.len() as u64, message)?;
    gpu.publish();
    gpu.set_reg(sgx::CHANNEL_PROD_BASE + 0x60, next);
    gpu.send(RtkitEndpoint::Doorbell, encode_enable_processing())?;
    Ok(next)
}

/// Sends one and waits until the firmware is done with it. It may ask for something else meanwhile.
fn control(gpu: &Gpu<'_>, message: &CloseContextMsg) -> Result {
    let next = post(gpu, message.as_bytes())?;
    gpu.until(|| {
        gpu.reports(None)?;
        let [read, done, _] = gpu.control();
        Ok([read, done].iter().all(|at| at.wrapping_sub(next) % RING_ENTRIES < RING_ENTRIES / 2))
    })
}

/// The firmware caches what is private to it. This makes it write that back and forget it.
fn flush(gpu: &Gpu<'_>) -> Result {
    control(gpu, &CloseContextMsg::cache_flush())
}

impl Queue {
    fn base(&self) -> u64 {
        ARENA + u64::from(self.number) * QUEUE_SPAN
    }
    pub(crate) fn lane(&self, stage: Stage) -> u64 {
        self.base() + LANES + stage as u64 * LANE_SPAN
    }
    /// The lanes' numbers for events: three in a row for every queue, after the firmware's own 32.
    pub(crate) fn event(&self, stage: Stage) -> u32 {
        let first = g16g::MICROSEQ_PROFILE_G16G.first_event_slot + self.number * 3;
        first + stage as u32
    }
    pub(crate) fn uuid(&self) -> u32 {
        0x200 + self.event(Stage::Tiling)
    }
    pub(crate) fn slot(&self, i: usize) -> u64 {
        self.base() + SLOTS + i as u64 * SLOT_SPAN
    }
    /// Where the GPU itself sees a slot's first three pages, in context 0 and in the program's.
    pub(crate) fn seen(slot: u64) -> u64 {
        0x70_0000_0000 + (slot - 0xffff_fc20_c001_8000)
    }
    /// What the firmware writes when a lane's job is done, and what we watch.
    pub(crate) fn stamp(&self, stage: Stage) -> u64 {
        self.lane(stage) + STAMPS
    }
    pub(crate) fn driver_stamp(&self, stage: Stage) -> u64 {
        self.lane(stage) + STAMPS + DRIVER_STAMP
    }
    pub(crate) fn count(&self, stage: Stage) -> u32 {
        self.lanes[stage as usize].jobs
    }
    pub(crate) fn idle(&self) -> bool {
        self.finished == u64::from(self.jobs)
    }
    /// A page that all drawings of the queue share, for each of their halves.
    pub(crate) fn tail(&self, stage: Stage) -> u64 {
        self.base() + TAILS + stage as u64 * 0x8000
    }
    fn own(&self) -> u64 {
        self.kernel + KERNEL_SIZE - (u64::from(self.number) + 1) * QUEUE_KERNEL_SPAN
    }

    fn pieces(&self) -> impl Iterator<Item = Piece> + Clone {
        let (base, own, space) = (self.base(), self.own(), self.space);
        [
            (FIRMWARE, base + JOBS, PAGE, PRIVATE),
            (FIRMWARE, base + CONTEXT, PAGE, PRIVATE),
            (FIRMWARE, base + TAILS, PAGE, SHARED),
            (FIRMWARE, base + TAILS + 0x8000, PAGE, SHARED),
            (space, own, PAGE, GPU),
            (space, own + SCRATCH, SCRATCH_SIZE, GPU),
            (space, own + MARKER, PAGE, GPU),
            (space, own + TRAMPOLINES, PAGE, GPU),
        ]
        .into_iter()
        .chain((0..3).flat_map(move |i| {
            let lane = base + LANES + i * LANE_SPAN;
            [
                (FIRMWARE, lane, PAGE, PRIVATE),
                (FIRMWARE, lane + POINTERS, PAGE, SHARED),
                (FIRMWARE, lane + RING, PAGE, SHARED),
                (FIRMWARE, lane + STAMPS, PAGE, SHARED),
            ]
        }))
    }

    fn open(&mut self, gpu: &mut Gpu<'_>) -> Result {
        gpu.step = 30;
        if self.number >= QUEUES || !(FIRST_PROGRAM..=LAST_PROGRAM).contains(&self.space) {
            return Err(Failed(gpu.step));
        }
        back_all(gpu, self.pieces())?;
        let filled = self.fill(gpu);
        if filled.is_err() {
            let _ = free_all(gpu, self.pieces());
        }
        filled
    }

    fn fill(&self, gpu: &Gpu<'_>) -> Result {
        let codec = g16g::CODEC_G16G;
        let mut context = [0u8; 0x40];
        let mut jobs = [0u8; 0x18];

        let used = gpu.encoded((codec.encode_context)(&mut context))?;
        gpu.write(self.base() + CONTEXT, &context[..used])?;
        gpu.encoded(encode_notifier_list(self.base() + JOBS, &mut jobs))?;
        gpu.write(self.base() + JOBS, &jobs)?;
        for (stage, i) in [(Stage::Compute, 0), (Stage::Tiling, 1), (Stage::Fragment, 2)] {
            let lane = self.lane(stage);
            let mut queue = [0u8; 0xc0];
            let mut pointers = [0u8; 0x80];

            let used = gpu.encoded((codec.encode_queue_info)(
                &MicroseqQueueParams {
                    pointers_va: lane + POINTERS,
                    ring_va: lane + RING,
                    jobs_va: self.base() + JOBS,
                    private_va: lane + 0x100,
                    context_va: self.base() + CONTEXT,
                    uuid: self.uuid() + i,
                    priority: QueuePriority::Normal as u32,
                    is_compute: matches!(stage, Stage::Compute),
                },
                &mut queue,
            ))?;
            gpu.write(lane, &queue[..used])?;
            let used = gpu.encoded((codec.encode_ring_state)(codec.ring_capacity, 0, &mut pointers))?;
            gpu.write(lane + POINTERS, &pointers[..used])?;
        }
        gpu.publish();
        Ok(())
    }

    fn close(&mut self, gpu: &mut Gpu<'_>) -> Result {
        gpu.step = 31;
        if !self.idle() {
            return Err(Failed(BUSY));
        }
        if self.jobs != 0 {
            /* the firmware wrote its own numbers for this context into it, and wants them back */
            let mut context = [0u8; 0x40];
            flush(gpu)?;
            gpu.read(self.base() + CONTEXT, &mut context)?;
            if context[0] != u8::MAX && context[1] != u8::MAX {
                control(gpu, &gpu.encoded(CloseContextMsg::new_raw(self.base() + CONTEXT,
                    [context[0x26], context[0], context[1], context[4]]))?)?;
                flush(gpu)?;
            }
        }
        let mut result = Ok(());
        for i in (0..SLOT_COUNT).filter(|&i| self.slots[i].state != 0) {
            let slot = self.slot(i);
            for space in [CONTEXT_0, self.space] {
                result = gpu.unmap(space, Self::seen(slot), SEEN, false).and(result);
            }
            result = gpu.unmap(FIRMWARE, slot, 5 * PAGE, true).and(result);
        }
        free_all(gpu, self.pieces()).and(result)
    }

    fn make_slot(&self, gpu: &Gpu<'_>, i: usize) -> Result {
        let slot = self.slot(i);
        let seen = Self::seen(slot);
        let pieces = [
            (FIRMWARE, slot, SEEN, PRIVATE),
            (FIRMWARE, slot + NOTIFIER, PAGE, SHARED),
            (FIRMWARE, slot + NOTIFIER + PAGE, PAGE, PRIVATE),
        ];

        back_all(gpu, pieces.into_iter())?;
        let mut aliased = gpu.alias(CONTEXT_0, seen, slot, SEEN, GPU_READ_ONLY);
        if aliased.is_ok() {
            aliased = gpu.alias(self.space, seen, slot, SEEN, GPU_READ_ONLY);
            if aliased.is_err() {
                let _ = gpu.unmap(CONTEXT_0, seen, SEEN, false);
            }
        }
        if aliased.is_err() {
            let _ = free_all(gpu, pieces.into_iter());
        }
        aliased
    }

    /// A slot the firmware has nothing old of in its cache.
    pub(crate) fn take_slot(&mut self, gpu: &Gpu<'_>) -> Result<usize> {
        if let Some(i) = self.slots.iter().position(|s| s.state == 1) {
            return Ok(i);
        }
        if let Some(i) = self.slots.iter().position(|s| s.state == 0) {
            if self.make_slot(gpu, i).is_ok() {
                self.slots[i].state = 1;
                return Ok(i);
            }
            if self.slots.iter().all(|s| s.state != 3) {
                return Err(Failed(NO_MEMORY));
            }
        }
        if self.slots.iter().all(|s| s.state == 2) {
            return Err(Failed(BUSY));
        }
        flush(gpu)?;
        for slot in self.slots.iter_mut().filter(|s| s.state == 3) {
            slot.state = 1;
        }
        self.take_slot(gpu)
    }

    /// The jobs in `after` that are not done yet, as the lane that ends each and what it writes then.
    pub(crate) fn checked(&self, after: [u64; 2]) -> Result<[Option<(Stage, u32)>; 2]> {
        if after.iter().any(|&job| job > u64::from(self.jobs)) || self.jobs == u32::MAX {
            return Err(Failed(REFUSED));
        }
        Ok(after.map(|job| {
            (job > self.finished).then(|| {
                let slot = &self.slots[usize::from(self.order[(job - 1) as usize % SLOT_COUNT])];
                (if slot.drawing != 0 { Stage::Fragment } else { Stage::Compute }, slot.stamp)
            })
        }))
    }

    /// Where the next entry of a stage's channel goes, which every queue shares.
    pub(crate) fn channel(&self, gpu: &Gpu<'_>, stage: Stage) -> Result<u32> {
        let (read, produced) = g16g::WORK_STATES[ChannelIndex::for_work(QueuePriority::Normal, stage)];
        let producer = gpu.reg(sgx::CHANNEL_PROD_BASE + produced);
        let done = gpu.reg(sgx::CHANNEL_CONS_BASE + read + 8);

        if producer >= RING_ENTRIES || done >= RING_ENTRIES {
            gpu.say(format_args!("channel {} stands at {} of {}", stage as u32, done, producer));
            return Err(Failed(gpu.step));
        }
        if (producer + 1) % RING_ENTRIES == done { Err(Failed(BUSY)) } else { Ok(producer) }
    }

    /// Adds to a lane's list, which the firmware does not see before `commit`.
    pub(crate) fn push(&mut self, gpu: &Gpu<'_>, stage: Stage, item: u64) -> Result {
        let ring = self.lane(stage) + RING;
        let lane = &mut self.lanes[stage as usize];

        gpu.write(ring + u64::from(lane.written) * 8, &item.to_le_bytes())?;
        lane.written = (lane.written + 1) % g16g::CODEC_G16G.ring_capacity;
        Ok(())
    }

    /// Makes a lane wait until another has written `on`'s stamp.
    pub(crate) fn push_wait(&mut self, gpu: &Gpu<'_>, stage: Stage, item: u64, on: (Stage, u32), stamp: u32, uuid: u32) -> Result {
        let mut barrier = [0u8; 0x40];
        let used = gpu.encoded((g16g::CODEC_G16G.encode_barrier)(
            &MicroseqBarrierParams {
                wait_stamp_va: self.stamp(on.0),
                wait_value: on.1,
                wait_event_slot: self.event(on.0),
                stamp_self: stamp,
                uuid,
                external: false,
                wait_fw_ts: false,
                internal_barrier_type: 0,
            },
            &mut barrier,
        ))?;
        gpu.write(item, &barrier[..used])?;
        self.push(gpu, stage, item)
    }

    /// Writes down a job that is about to go.
    pub(crate) fn sent(&mut self, index: usize, drawing: Option<(u8, u8)>, stamp: u32, tiled: u32) {
        let (scene, area) = drawing.unwrap_or_default();

        self.order[self.jobs as usize % SLOT_COUNT] = index as u8;
        self.slots[index] = Slot { state: 2, drawing: u8::from(drawing.is_some()), scene, area, stamp, tiled };
        self.jobs += 1;
    }

    /// Shows the firmware one more job in each of these lanes, then tells it to look.
    pub(crate) fn commit(&mut self, gpu: &Gpu<'_>, lanes: &[(Stage, u32)]) -> Result {
        gpu.publish();
        for &(stage, _) in lanes {
            gpu.write(self.lane(stage) + POINTERS + 0x40, &self.lanes[stage as usize].written.to_le_bytes())?;
        }
        gpu.publish();
        for &(stage, producer) in lanes {
            let channel = ChannelIndex::for_work(QueuePriority::Normal, stage);
            let lane = self.lanes[stage as usize];
            let mut outer = [0u8; layout::OUTER_TX_ENTRY_SIZE];
            gpu.encoded((g16g::CODEC_G16G.encode_outer_slot)(
                &MicroseqOuterSlotParams {
                    stage,
                    queue_va: self.lane(stage),
                    head: lane.written as u16,
                    event_slot: self.event(stage),
                    is_first: lane.jobs == 0,
                    tag: u64::from(lane.jobs + 1),
                },
                &mut outer,
            ))?;
            let ring = g16g::channel_desc(g16g::BUNDLE_ADDRESS, channel).ring;
            gpu.write(ring + u64::from(producer) * outer.len() as u64, &outer)?;
            gpu.publish();
            gpu.set_reg(sgx::CHANNEL_PROD_BASE + g16g::WORK_STATES[channel].1, (producer + 1) % RING_ENTRIES);
            self.lanes[stage as usize].jobs += 1;
        }
        /* a drawing's two halves have one doorbell */
        match lanes.last() {
            Some(&(stage, _)) => gpu.send(RtkitEndpoint::Doorbell, encode_work_kick(QueuePriority::Normal, stage)),
            None => Ok(()),
        }
    }

    /// `after` names jobs of this queue that must be done first: a drawing and a compute job, or 0.
    fn compute(&mut self, gpu: &mut Gpu<'_>, cmd: &drm_asahi_cmd_compute, attached: &[drm_asahi_attachment], after: [u64; 2]) -> Result {
        let codec = g16g::CODEC_G16G;

        gpu.step = 40;
        let mut attachments = [MicroseqAttachment::default(); MICROSEQ_MAX_ATTACHMENTS];
        if attached.len() > attachments.len() || attached.iter().any(|a| a.pad != 0 || a.flags != 0) {
            return Err(Failed(REFUSED));
        }
        for (to, from) in attachments.iter_mut().zip(attached) {
            *to = MicroseqAttachment {
                pointer: from.pointer, size: from.size.min(u64::from(u32::MAX)) as u32, order: 0x17, flags: 0x0e,
            };
        }
        let after = self.checked(after)?;
        let channel = self.channel(gpu, Stage::Compute)?;
        let index = self.take_slot(gpu)?;

        gpu.step = 41;
        let lane = self.lane(Stage::Compute);
        let slot = self.slot(index);
        let own = self.own();
        let entry = own + TRAMPOLINES + index as u64 * 0x40;
        let job = self.count(Stage::Compute) + 1;
        let stamp = job.wrapping_mul(0x100);
        let mut start = [0u8; 12];
        let mut notifier = [0u8; 0x100];
        let mut work = [0u8; 0x8c0];
        let mut program = [0u8; 0x300];
        let params = MicroseqComputeParams {
            cmd,
            usc_exec_base: layout::USC_EXEC_BASE,
            asid: self.space - CONTEXT_0,
            counter: u64::from(job),
            ordinal: job,
            uuid: self.uuid().wrapping_add(job),
            event_slot: self.event(Stage::Compute),
            event_generation: job,
            stamp_value: stamp,
            work_va: slot + WORK,
            register_alias_va: Self::seen(slot) + WORK + 0x20,
            microseq_va: slot + PROGRAM,
            queue_va: lane,
            stats_va: COMPUTE_STATS,
            notifier_va: slot + NOTIFIER,
            support_va: support(self.space),
            driver_stamp_va: self.driver_stamp(Stage::Compute),
            fw_stamp_va: self.stamp(Stage::Compute),
            ts_start_va: slot + TIME_START,
            ts_end_va: slot + TIME_END,
            user_ts_start_va: 0,
            user_ts_end_va: 0,
            save_area_va: own,
            scratch_va: own + SCRATCH,
            marker_va: own + MARKER,
            cdm_entry_va: Some(entry),
            attachments: &attachments[..attached.len()],
        };
        /* refused commands stop here, with nothing written that matters */
        (codec.encode_compute_work)(&params, &mut work).map_err(|_| Failed(REFUSED))?;
        (codec.encode_compute_microseq)(&params, &mut program).map_err(|_| Failed(REFUSED))?;
        if let Some(encode) = codec.encode_cdm_trampoline {
            encode(cmd.cdm_ctrl_stream_base, &mut start);
        }
        gpu.write_in(self.space, entry, &start)?;
        gpu.write(slot + THRESHOLD, &1u64.to_le_bytes())?;
        gpu.read(slot + NOTIFIER, &mut notifier)?;      /* the firmware's links in it stay */
        if let Some(header) = codec.write_notifier_header {
            gpu.encoded(header(slot + THRESHOLD, job, params.asid, &mut notifier))?;
        }
        gpu.write(slot + NOTIFIER, &notifier)?;
        gpu.write(slot + TIME_START, &[0; 16])?;
        gpu.write(slot + WORK, &work)?;
        gpu.write(slot + PROGRAM, &program)?;
        let jobs = support(self.space) + GUARD;
        gpu.write(jobs, &gpu.read_u32(jobs)?.wrapping_add(1).to_le_bytes())?;

        let mut item = slot + ITEMS;
        for (stage, on) in after.into_iter().flatten().filter(|(stage, _)| !matches!(stage, Stage::Compute)) {
            self.push_wait(gpu, Stage::Compute, item, (stage, on), stamp, params.uuid)?;
            item += 0x40;
        }
        self.push(gpu, Stage::Compute, slot + WORK)?;
        self.sent(index, None, stamp, 0);
        self.commit(gpu, &[(Stage::Compute, channel)])
    }

    /// Finds out which jobs are done: the GPU wrote the job's stamp, and the firmware let go of it.
    fn progress(&mut self, gpu: &mut Gpu<'_>) -> Result {
        gpu.step = 50;
        gpu.reports(None)?;
        while !self.idle() {
            let index = usize::from(self.order[self.finished as usize % SLOT_COUNT]);
            let job = self.slots[index];
            let at = self.slot(index);
            let reached = |stage, stamp: u32| Ok((gpu.read_u32(self.driver_stamp(stage))?.wrapping_sub(stamp) as i32) >= 0);
            let done = if job.drawing != 0 {
                reached(Stage::Fragment, job.stamp)? && reached(Stage::Tiling, job.tiled)?
                    && gpu.read_u32(at + render::NOTIFIER + 0x94)? == 0
            } else {
                reached(Stage::Compute, job.stamp)? && gpu.read_u32(at + NOTIFIER + 0x94)? == 0
            };
            if !done {
                break;
            }
            if job.drawing != 0 {
                render::finished(gpu, self.space, job.scene, job.area)?;
            }
            self.slots[index].state = 3;
            self.finished += 1;
        }
        Ok(())
    }

    /// When the newest job, which must be done, started and ended, by the 24 MHz counter; 0 where the firmware
    /// did not say. A drawing's two halves, or a compute job and two zeroes.
    fn times(&self, gpu: &Gpu<'_>, job: u64) -> Result<[u64; 4]> {
        if job == 0 || job != u64::from(self.jobs) || !self.idle() {
            return Err(Failed(REFUSED));
        }
        let index = usize::from(self.order[(job - 1) as usize % SLOT_COUNT]);
        let (at, count) = if self.slots[index].drawing != 0 { (render::TIMES, 4) } else { (TIME_START, 2) };
        let mut times = [0; 4];
        for (i, time) in times.iter_mut().enumerate().take(count) {
            let from = self.slot(index) + at + i as u64 * 8;
            *time = u64::from(gpu.read_u32(from)?) | u64::from(gpu.read_u32(from + 4)?) << 32;
        }
        Ok(times)
    }

    fn finish(&mut self, gpu: &mut Gpu<'_>) -> Result {
        for _ in 0..start::TIMEOUT_MS {
            self.progress(gpu)?;
            if self.idle() {
                return Ok(());
            }
            if !gpu.alive() {
                break;
            }
        }
        gpu.say(format_args!("{} of {} jobs finished; stamps {:x?}", self.finished, self.jobs,
            [Stage::Tiling, Stage::Fragment, Stage::Compute].map(|stage| gpu.read_u32(self.driver_stamp(stage)).ok())));
        Err(Failed(gpu.step))
    }
}

/// An empty job, then one that starts a single thread whose program ends at once.
/// With `draw`, also a drawing without any triangles.
fn test(gpu: &mut Gpu<'_>, queue: &mut Queue, draw: bool) -> Result {
    /// Where Mesa puts it.
    const KERNEL: u64 = 0x10_afc0_0000;
    const STREAM: u64 = 0x10_1000_0000;
    const EMPTY: u64 = 0x40;
    const DRAWING: u64 = 0x80;
    /// The start of the 4 GB that programs run from, laid out as Mesa does on the M4: a table, the program
    /// that ends at once after its own small one, then what starts it. The M5's form of this hangs an M4.
    const CODE_PAGE: u64 = layout::USC_EXEC_BASE;
    const BLOCK: usize = 0x340;
    const CODE: usize = BLOCK + 0x80;
    const LAUNCH: u64 = CODE_PAGE + 0x1000;
    /// Mesa's agx_apple9_launch_build() for one buffer at 0: six constants, no thread memory, where the
    /// program is, an empty frame, the four argument words, and the end.
    const START: [u8; 96] = [
        0x2c, 0x80, 0x02, 0, 0, 0, 0, 0, 0x3c, 0x80, 0x02, 0, 0, 0, 0, 0,
        0x2c, 0x80, 0x42, 0, 0, 0, 0, 0, 0x3c, 0x80, 0x42, 0, 0, 0, 0, 0,
        0x4c, 0x80, 0x42, 0, 0, 0, 0, 0, 0x5c, 0x80, 0x42, 0, 0, 0, 0, 0,
        0x77, 0, 0x2a, 0x41, 0, 0, 0, 0, 0x77, 0x01, ENTRY as u8, (ENTRY >> 8) as u8, (ENTRY >> 16) as u8, 0, 0, 0x02,
        0x80, 0, 0xf7, 0, 0x2a, 0, 0, 0, 0, 0, 0, 0, 0x0b, 0x24, 0x09, 0x04,
        0x1b, 0x26, 0x09, 0x04, 0x2b, 0x28, 0x09, 0x04, 0x3b, 0x2a, 0x09, 0x04, 0x0e, 0, 0, 0,
    ];
    const ENTRY: u32 = 2 * CODE as u32 + 0x2a;

    let packets: [u32; 13] = [
        0x0088_0000, 0x0100_0040, (LAUNCH >> 6) as u32, 0x4000_0000 | (LAUNCH >> 40) as u32,
        1, 1, 1, 1, 1, 1,
        0x600f_ffff, 0x4000_0000, 0,
    ];
    let mut stream = [0u8; 0xa0];
    let mut program = [0u8; 0x400];
    for (i, word) in packets.into_iter().enumerate() {
        put_u32(&mut stream, i * 4, word);
    }
    put_u32(&mut stream, EMPTY as usize, 0x4000_0000);
    put_u32(&mut stream, DRAWING as usize, 0xc000_0000);
    put_u32(&mut program, 0, BLOCK as u32);
    for at in (0x40..BLOCK).step_by(2) {
        program[at] = 6;
    }
    for table in [0x100, 0x200] {
        for i in 0..10 {
            program[table + i * 16..][..16].copy_from_slice(&[0x0f, 0, 0x54, (10 - i as u8) * 16, 0, 0, 0, 0, 0, 0, 6, 0, 6, 0, 6, 0]);
        }
        for i in 10..12 {
            program[table + i * 16..][..16].copy_from_slice(&[0xf7, 3, 0xaa, 0, 0x8f, 2, 0x54, 1, 6, 0, 6, 0, 6, 0, 6, 0]);
        }
    }
    put_u32(&mut program, BLOCK, 0xc0);
    put_u32(&mut program, BLOCK + 0x40, 0x0e);
    for at in (BLOCK + 0x44..CODE).step_by(2) {
        program[at] = 6;
    }
    put_u32(&mut program, CODE, 0x0e);

    let space = FIRST_PROGRAM;
    let own = [(space, STREAM, PAGE, GPU), (space, CODE_PAGE, PAGE, GPU_READ_ONLY)];
    gpu.step = 60;
    back_all(gpu, own.into_iter())?;
    gpu.write_in(space, STREAM, &stream)?;
    gpu.write_in(space, CODE_PAGE, &program)?;
    gpu.write_in(space, LAUNCH, &START)?;
    open_program(gpu, space, KERNEL)?;
    *queue = Queue { space, kernel: KERNEL, ..Queue::new() };
    queue.open(gpu)?;
    for (name, start, end) in [("an empty job", STREAM + EMPTY, STREAM + EMPTY + 8), ("a program", STREAM, STREAM + 52)] {
        let cmd = drm_asahi_cmd_compute { cdm_ctrl_stream_base: start, cdm_ctrl_stream_end: end, ..Default::default() };
        queue.compute(gpu, &cmd, &[], [0; 2])?;
        queue.finish(gpu).inspect_err(|_| gpu.say(format_args!("{} did not finish", name)))?;
        gpu.say(format_args!("the GPU ran {}", name));
    }
    if draw {
        let cmd = drm_asahi_cmd_render {
            vdm_ctrl_stream_base: STREAM + DRAWING, width_px: 64, height_px: 64, layers: 1, samples: 1, sample_size_B: 4,
            utile_width_px: 32, utile_height_px: 32,
            /* what Mesa always sets: how points are clipped, one sample in the middle, and the size less one */
            ppp_ctrl: 0x202, ppp_multisamplectl: 0x88, isp_zls_pixels: 63 << 15 | 63, ..Default::default()
        };
        let before = drm_asahi_cmd_compute {
            cdm_ctrl_stream_base: STREAM + EMPTY, cdm_ctrl_stream_end: STREAM + EMPTY + 8, ..Default::default()
        };
        /* the first tells the firmware of the heap, the second waits for the job before it */
        queue.render(gpu, &cmd, [0; 2])?;
        queue.finish(gpu).inspect_err(|_| gpu.say(format_args!("an empty drawing did not finish")))?;
        queue.compute(gpu, &before, &[], [0; 2])?;
        queue.render(gpu, &cmd, [0, 4])?;
        queue.finish(gpu).inspect_err(|_| gpu.say(format_args!("a drawing after a job did not finish")))?;
        gpu.say(format_args!("the GPU ran two empty drawings"));
    }
    queue.close(gpu)?;
    gpu.step = 61;
    free_all(gpu, own.into_iter())?;
    close_program(gpu, space, KERNEL)?;
    gpu.say(format_args!("all jobs finished, and their memory is free again"));
    Ok(())
}

impl Queue {
    const fn new() -> Self {
        Self { space: 0, number: 0, kernel: 0, lanes: [Lane { written: 0, jobs: 0 }; 3], jobs: 0, finished: 0, order: [0; SLOT_COUNT],
            slots: [Slot { state: 0, drawing: 0, scene: 0, area: 0, stamp: 0, tiled: 0 }; SLOT_COUNT] }
    }
}

/// Runs one of the functions above for PDAppleAGX.
///
/// # Safety
/// `services` must be what PDAGXAddOn.h says.
unsafe fn call(services: *const Services, what: impl FnOnce(&mut Gpu<'_>) -> Result) -> c_int {
    // SAFETY: the caller's promise.
    let mut gpu = Gpu { s: unsafe { &*services }, step: -1 };
    match what(&mut gpu) {
        Ok(()) => 0,
        Err(Failed(result @ (BUSY | REFUSED | NO_MEMORY))) => result,
        Err(Failed(step)) => {
            gpu.say(format_args!("stopped at step {}", step));
            step
        }
    }
}

/* PDAppleAGX promises that `queue` is `queueBytes` of its memory, and calls one function at a time */
unsafe extern "C" fn c_open_program(s: *const Services, space: u32, kernel: u64) -> c_int {
    unsafe { call(s, |gpu| open_program(gpu, space, kernel)) }
}
unsafe extern "C" fn c_close_program(s: *const Services, space: u32, kernel: u64) -> c_int {
    unsafe { call(s, |gpu| close_program(gpu, space, kernel)) }
}
unsafe extern "C" fn c_open_queue(s: *const Services, queue: *mut Queue, number: u32, space: u32, kernel: u64) -> c_int {
    unsafe {
        *queue = Queue { space, number, kernel, ..Queue::new() };
        call(s, |gpu| (*queue).open(gpu))
    }
}
unsafe extern "C" fn c_close_queue(s: *const Services, queue: *mut Queue) -> c_int {
    unsafe { call(s, |gpu| (*queue).close(gpu)) }
}
unsafe extern "C" fn c_compute(
    s: *const Services, queue: *mut Queue, command: *const drm_asahi_cmd_compute, attached: *const drm_asahi_attachment,
    count: u32, after: *const [u64; 2],
) -> c_int {
    let attached = if count == 0 { &[][..] } else { unsafe { core::slice::from_raw_parts(attached, count as usize) } };
    unsafe { call(s, |gpu| (*queue).compute(gpu, &*command, attached, *after)) }
}
unsafe extern "C" fn c_render(s: *const Services, queue: *mut Queue, command: *const drm_asahi_cmd_render, after: *const [u64; 2]) -> c_int {
    unsafe { call(s, |gpu| (*queue).render(gpu, &*command, *after)) }
}
unsafe extern "C" fn c_progress(s: *const Services, queue: *mut Queue, finished: *mut u64) -> c_int {
    unsafe {
        let result = call(s, |gpu| (*queue).progress(gpu));
        *finished = (*queue).finished;
        result
    }
}
unsafe extern "C" fn c_times(s: *const Services, queue: *const Queue, job: u64, times: *mut [u64; 4]) -> c_int {
    unsafe {
        call(s, |gpu| {
            *times = (*queue).times(gpu, job)?;
            Ok(())
        })
    }
}
unsafe extern "C" fn c_test(s: *const Services, queue: *mut Queue, draw: c_int) -> c_int {
    unsafe { call(s, |gpu| test(gpu, &mut *queue, draw != 0)) }
}

/// `struct PDAGXAddOn` of PDAGXAddOn.h.
#[repr(C)]
pub struct AddOn {
    version: u32,
    queue_bytes: u32,
    start: unsafe extern "C" fn(*const Services) -> c_int,
    open_program: unsafe extern "C" fn(*const Services, u32, u64) -> c_int,
    close_program: unsafe extern "C" fn(*const Services, u32, u64) -> c_int,
    open_queue: unsafe extern "C" fn(*const Services, *mut Queue, u32, u32, u64) -> c_int,
    close_queue: unsafe extern "C" fn(*const Services, *mut Queue) -> c_int,
    compute: unsafe extern "C" fn(
        *const Services, *mut Queue, *const drm_asahi_cmd_compute, *const drm_asahi_attachment, u32, *const [u64; 2],
    ) -> c_int,
    render: unsafe extern "C" fn(*const Services, *mut Queue, *const drm_asahi_cmd_render, *const [u64; 2]) -> c_int,
    progress: unsafe extern "C" fn(*const Services, *mut Queue, *mut u64) -> c_int,
    times: unsafe extern "C" fn(*const Services, *const Queue, u64, *mut [u64; 4]) -> c_int,
    test: unsafe extern "C" fn(*const Services, *mut Queue, c_int) -> c_int,
}

#[no_mangle]
pub static pd_agx_g16g: AddOn = AddOn {
    version: start::VERSION,
    queue_bytes: core::mem::size_of::<Queue>() as u32,
    start: start::start,
    open_program: c_open_program,
    close_program: c_close_program,
    open_queue: c_open_queue,
    close_queue: c_close_queue,
    compute: c_compute,
    render: c_render,
    progress: c_progress,
    times: c_times,
    test: c_test,
};
