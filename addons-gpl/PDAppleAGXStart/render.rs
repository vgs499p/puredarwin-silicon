// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) The Gravity Linux Contributors
// Copyright (c) 2026 The PureDarwin Project
//! Drawing jobs: the M4's part of Gravity's pool/tvb.rs, pool/scratch.rs and transport/microseq.rs. A
//! drawing is two jobs, one that sorts the triangles into tiles and one that colors the tiles. What the
//! first hands to the second goes into a heap, one for every program, which the firmware asks us to grow.

use core::cell::UnsafeCell;

use crate::fw::{
    control::{TvbGrowthReply, TvbGrowthRequest, TvbOomReport},
    initdata::AuxFbHeader,
    microseq::{MicroseqInitBmParams, MicroseqRenderParams},
    proto::{layout, Stage},
    put_u32, put_u64,
    render::{
        ParameterBufferParams, ParameterDescriptor, ParameterManager, ParameterManagerGeometry, RenderGeometry, SceneRecord,
        TvbBlockControl, TVB_CONTEXT_BASE,
    },
    WireStruct,
};
use crate::hw::{g16g, CompactScratchSpec, CompactTvbSpec, ScratchSpec, TvbSpec};
use crate::linux::uapi::drm_asahi_cmd_render;
use crate::queue::{
    back_all, free_all, post, support, Piece, Queue, ARENA, BUSY, GUARD, KERNEL_SIZE, NO_MEMORY, PROGRAMS, PROGRAM_SPAN, QUEUES,
    QUEUE_KERNEL_SPAN, REFUSED,
};
use crate::start::{Failed, Gpu, Result, CONTEXT_0, FIRMWARE, GPU, PAGE, PRIVATE, SHARED};

const WINDOW: u64 = TVB_CONTEXT_BASE;
const TVB: CompactTvbSpec = match g16g::TVB_SPEC_G16G {
    TvbSpec::Compact(c) => c,
    _ => panic!(),
};
const FIXED: CompactScratchSpec = match g16g::SCRATCH_SPEC_G16G {
    ScratchSpec::Compact(c) => c,
    _ => panic!(),
};

/* A heap's part of the firmware's space. It stays when its program closes: the firmware ties a heap to
 * a context's number for good, so the next program with that number gets the same one. */
const HEAPS: u64 = ARENA + 0x2000_0000;
const HEAP_SPAN: u64 = 0x8_0000;
const MANAGER: u64 = 0;
const BLOCK_CONTROL: u64 = 0x8000;
const COUNTER: u64 = 0x1_0000;
const BOOK: u64 = 0x1_8000;
const SCENES: u64 = 0x2_0000;
const EMPTY_SCENE: u64 = SCENES + 0x2800;
const SCENE_LIST: u64 = 0x2_8000;
const PAGE_LIST: u64 = 0x3_0000;
const BLOCK_LIST: u64 = 0x5_0000;
const PAGE_LIST_SIZE: u64 = TVB.page_list_size as u64;
const SCENE_COUNT: u32 = TVB.scene_table_slots as u32;

/* in a program's kernel range, between what programs share and what queues need: blocks, then areas */
const GROWN: u64 = 0x400_0000;
const AREAS: u64 = 0x4500_0000;
const AREA_SPAN: u64 = 0x150_0000;
const AREA_COUNT: usize = 8;
/// The firmware runs in circles once a heap has as many blocks as it allows.
const MOST_BLOCKS: u32 = TVB.max_blocks - 1;
const _: () = assert!(PROGRAMS + 64 * PROGRAM_SPAN <= HEAPS && BLOCK_LIST + TVB.block_list_size as u64 + GUARD <= HEAP_SPAN);
const _: () = assert!(GROWN + (MOST_BLOCKS - TVB.init_blocks) as u64 * TVB.block_stride <= AREAS);
const _: () = assert!(AREAS + AREA_COUNT as u64 * AREA_SPAN <= KERNEL_SIZE - QUEUES as u64 * QUEUE_KERNEL_SPAN);
const _: () = assert!(MOST_BLOCKS as usize * 8 <= TVB.block_list_size && SCENE_COUNT <= 96);

/* in a job's slot, where compute jobs have theirs elsewhere */
const TILING: u64 = 0;
const TILING_PROGRAM: u64 = 0x1000;
const FRAGMENT: u64 = 0x4000;
const FRAGMENT_PROGRAM: u64 = 0x5000;
pub(crate) const NOTIFIER: u64 = 0xc400;
const THRESHOLD: u64 = 0x1_0500;
pub(crate) const TIMES: u64 = 0x1_0600;

/// Memory a drawing sorts its triangles in.
#[repr(C)]
#[derive(Copy, Clone, Default)]
struct Area {
    backed: u64,
    /// The sizes it was last used with.
    meta: u64,
    tiles: u64,
}

/// What we know about a heap. It is in a page of its own that the firmware is not told of.
#[repr(C)]
#[derive(Copy, Clone, Default)]
struct Book {
    made: u32,
    attached: u32,
    blocks: u32,
    /// The firmware hears of the heap with the first drawing: 1 while that runs, then 2.
    known: u32,
    kernel: u64,
    submissions: u32,
    next_scene: u32,
    scenes: [u32; 3],
    areas_used: u32,
    areas: [Area; AREA_COUNT],
}

/// Too big for a kernel stack. PDAppleAGX makes one call at a time.
struct Staging(UnsafeCell<[u8; PAGE as usize]>);
// SAFETY: see above.
unsafe impl Sync for Staging {}
static STAGING: Staging = Staging(UnsafeCell::new([0; PAGE as usize]));
static ZERO: [u8; PAGE as usize] = [0; PAGE as usize];

const fn heap(space: u32) -> u64 {
    HEAPS + (space - CONTEXT_0) as u64 * HEAP_SPAN
}
const fn block(kernel: u64, i: u32) -> u64 {
    if i < TVB.init_blocks {
        WINDOW + (TVB.initial_block_id + i * (TVB.pages_per_block + 1)) as u64 * TVB.page_size
    } else {
        kernel + GROWN + (i - TVB.init_blocks) as u64 * TVB.block_stride
    }
}
const fn block_id(kernel: u64, i: u32) -> u32 {
    ((block(kernel, i) - WINDOW) / TVB.page_size) as u32
}

impl Book {
    fn read(gpu: &Gpu<'_>, space: u32) -> Option<Self> {
        let mut raw = [0u8; core::mem::size_of::<Self>()];
        gpu.read(heap(space) + BOOK, &mut raw).ok()?;
        // SAFETY: plain integers, and `raw` is as long.
        Some(unsafe { core::ptr::read_unaligned(raw.as_ptr().cast()) })
    }
    fn write(&self, gpu: &Gpu<'_>, space: u32) -> Result {
        // SAFETY: plain integers without gaps.
        let raw = unsafe { core::slice::from_raw_parts(core::ptr::from_ref(self).cast(), core::mem::size_of::<Self>()) };
        gpu.write(heap(space) + BOOK, raw)
    }
}

/// The firmware's side of a heap.
fn own_pieces(space: u32) -> impl Iterator<Item = Piece> + Clone {
    let at = heap(space);
    [
        (FIRMWARE, at + BOOK, PAGE, SHARED),
        (FIRMWARE, at + MANAGER, PAGE, PRIVATE),
        (FIRMWARE, at + BLOCK_CONTROL, PAGE, SHARED),
        (FIRMWARE, at + COUNTER, PAGE, SHARED),
        (FIRMWARE, at + SCENES, PAGE, PRIVATE),
        (FIRMWARE, at + SCENE_LIST, PAGE, SHARED),
        (FIRMWARE, at + PAGE_LIST, PAGE_LIST_SIZE, SHARED),
        (FIRMWARE, at + BLOCK_LIST, TVB.block_list_size as u64, SHARED),
    ]
    .into_iter()
}

/// The program's side: the blocks, and what every drawing of the program shares.
fn program_pieces(space: u32, kernel: u64, blocks: u32) -> impl Iterator<Item = Piece> + Clone {
    [
        (space, TVB.gpu_aux_va, TVB.gpu_aux_size as u64, GPU),
        (space, TVB.gpu_scene_base_va, TVB.gpu_scene_base_size as u64, GPU),
        (space, FIXED.deflake_va, FIXED.deflake_size as u64, GPU),
        (space, FIXED.ta_status_va, PAGE, GPU),
        (space, FIXED.fr_status_va, PAGE, GPU),
        (space, FIXED.aux_fb_va, FIXED.aux_fb_size as u64, GPU),
    ]
    .into_iter()
    .chain((0..blocks).map(move |i| (space, block(kernel, i), TVB.block_size, GPU)))
}

/// The two lists of the firmware's that the GPU writes too: where each has them, and how long they are.
const fn shown(space: u32) -> [(u64, u64, u64); 2] {
    [
        (TVB.gpu_page_list_va, heap(space) + PAGE_LIST, PAGE_LIST_SIZE),
        (TVB.gpu_scene_slots_va, heap(space) + SCENE_LIST, PAGE),
    ]
}

fn no_memory(_: Failed) -> Failed {
    Failed(NO_MEMORY)
}

/// The heap of a program, which is made for its first drawing.
fn heap_of(gpu: &Gpu<'_>, space: u32, kernel: u64) -> Result<Book> {
    let mut book = Book::read(gpu, space).unwrap_or_default();

    if book.made == 0 {
        back_all(gpu, own_pieces(space)).map_err(no_memory)?;
        book = Book { made: 1, blocks: TVB.init_blocks, kernel, ..Book::default() };
        let filled = fill(gpu, space, &book).and_then(|()| book.write(gpu, space));
        if filled.is_err() {
            let _ = free_all(gpu, own_pieces(space));
            filled?;
        }
    }
    if book.attached == 0 {
        /* the firmware knows the later blocks by their addresses, which come with the kernel range */
        if book.kernel != kernel && book.blocks > TVB.init_blocks {
            gpu.say(format_args!("context {} drew with its kernel range at {:#x} before", space - CONTEXT_0, book.kernel));
            return Err(Failed(REFUSED));
        }
        attach(gpu, space, kernel, book.blocks)?;
        book.attached = 1;
        book.kernel = kernel;
        book.areas = Default::default();
        book.write(gpu, space)?;
    }
    Ok(book)
}

fn attach(gpu: &Gpu<'_>, space: u32, kernel: u64, blocks: u32) -> Result {
    back_all(gpu, program_pieces(space, kernel, blocks)).map_err(no_memory)?;
    for (i, &(va, from, size)) in shown(space).iter().enumerate() {
        if gpu.alias(space, va, from, size, GPU).is_err() {
            for &(va, _, size) in &shown(space)[..i] {
                let _ = gpu.unmap(space, va, size, false);
            }
            let _ = free_all(gpu, program_pieces(space, kernel, blocks));
            return Err(Failed(NO_MEMORY));
        }
    }
    if let Some((offset, low, high)) = FIXED.aux_fb_seed {
        let header = AuxFbHeader { descriptor_lo: low.into(), descriptor_hi: high.into() };
        gpu.write_in(space, FIXED.aux_fb_va + offset as u64, header.wire_as_bytes())?;
    }
    gpu.publish();
    Ok(())
}

/// Before a program closes, with the firmware's cache flushed.
pub(crate) fn detach(gpu: &Gpu<'_>, space: u32) -> Result {
    let Some(mut book) = Book::read(gpu, space).filter(|b| b.attached != 0) else {
        return Ok(());
    };
    let mut result = Ok(());
    for (va, _, size) in shown(space) {
        result = gpu.unmap(space, va, size, false).and(result);
    }
    for (i, area) in book.areas.iter().enumerate().filter(|(_, a)| a.backed != 0) {
        result = gpu.unmap(space, book.kernel + AREAS + i as u64 * AREA_SPAN, area.backed, true).and(result);
    }
    result = free_all(gpu, program_pieces(space, book.kernel, book.blocks)).and(result);
    book.attached = 0;
    book.write(gpu, space).and(result)
}

/// A new heap's lists and records, as the firmware expects them.
fn fill(gpu: &Gpu<'_>, space: u32, book: &Book) -> Result {
    let at = heap(space);
    let slot = space - CONTEXT_0;

    for i in 0..book.blocks {
        let id = block_id(book.kernel, i);
        let mut pages = [0u8; 4 * TVB.pages_per_block as usize];
        for page in 0..TVB.pages_per_block {
            put_u32(&mut pages, page as usize * 4, id + page);
        }
        gpu.write(at + PAGE_LIST + u64::from(i) * pages.len() as u64, &pages)?;
        gpu.write(at + BLOCK_LIST + u64::from(i) * 8, &u64::from(id).to_le_bytes())?;
    }
    gpu.write(at + BLOCK_CONTROL, TvbBlockControl::new(book.blocks).wire_as_bytes())?;
    gpu.write(at + COUNTER, &1u32.to_le_bytes())?;
    for i in 0..u64::from(SCENE_COUNT) {
        let mut scene = SceneRecord::new(
            TVB.gpu_scene_slots_va + i * TVB.scene_slot_stride,
            at + SCENE_LIST + i * TVB.scene_slot_stride,
            TVB.cycle_base + i * TVB.cycle_stride,
            at + BLOCK_CONTROL + 0x40,
        );
        scene.active = 1u32.into();
        gpu.write(at + SCENES + i * SceneRecord::SIZE as u64, scene.as_bytes())?;
    }
    // SAFETY: nobody else has it during this call, and nothing below calls back.
    let manager = unsafe { &mut *STAGING.0.get() };
    gpu.encoded(ParameterManager::encode_with_geometry(
        manager,
        &ParameterBufferParams {
            slot,
            blocks: book.blocks,
            page_list_va: at + PAGE_LIST,
            block_list_va: at + BLOCK_LIST,
            block_control_va: at + BLOCK_CONTROL,
            counter_va: at + COUNTER,
        },
        &ParameterManagerGeometry::from_spec(&TVB),
    ))?;
    gpu.write(at + MANAGER, manager)?;
    let entry = gpu.encoded(ParameterDescriptor::new_with_upper(TVB.gpu_page_list_va, book.blocks * TVB.pages_per_block, false))?;
    gpu.write(layout::FW_VA_BASE + g16g::PB_TABLE_OFFSET + u64::from(slot) * 16, entry.as_bytes())
}

/// The firmware ran out of blocks in the middle of a drawing, which waits for our answer.
pub(crate) fn grow(gpu: &Gpu<'_>, request: &TvbGrowthRequest) -> Result {
    let space = CONTEXT_0 + request.asid;
    let Some(mut book) = Book::read(gpu, space).filter(|b| b.attached != 0 && request.pb_slot == request.asid) else {
        gpu.say(format_args!("a heap that is not there wants to grow: {:x?}", request));
        return Err(Failed(gpu.step));
    };
    let list = heap(space) + BLOCK_LIST;
    let before = book.blocks;
    let wanted = before.saturating_mul(3).min(MOST_BLOCKS);

    while book.blocks < wanted && gpu.back(space, block(book.kernel, book.blocks), TVB.block_size, GPU).is_ok() {
        let id = block_id(book.kernel, book.blocks);
        gpu.write(list + u64::from(book.blocks) * 8, &u64::from(id).to_le_bytes())?;
        book.blocks += 1;
    }
    let grew = book.blocks != before;
    if grew {
        /* the GPU sees the blocks before the firmware hears how many there are */
        gpu.publish();
        gpu.write(heap(space) + BLOCK_CONTROL, &(u64::from(book.blocks) << 32 | u64::from(book.blocks)).to_le_bytes())?;
        book.write(gpu, space)?;
    }
    gpu.say(format_args!("context {}'s drawing heap: {} blocks, now {}", request.asid, before, book.blocks));
    post(gpu, TvbGrowthReply::new_with_halt(request, grew, TVB.reply_echoes_halt_count).as_bytes()).map(|_| ())
}

/// The firmware gave up on growing and drew only part of a picture.
pub(crate) fn overflowed(gpu: &Gpu<'_>, report: &TvbOomReport) -> Result {
    gpu.say(format_args!("a drawing of context {} did not fit into its heap", report.asid));
    let reply = gpu.encoded(report.build_reply())?;
    post(gpu, reply.as_bytes()).map(|_| ())
}

fn zero(gpu: &Gpu<'_>, space: u32, mut va: u64, end: u64) -> Result {
    while va < end {
        let size = (end - va).min(PAGE - va % PAGE);
        gpu.write_in(space, va, &ZERO[..size as usize])?;
        va += size;
    }
    Ok(())
}

struct Sorting {
    index: usize,
    at: u64,
    heap_meta: u64,
    layer_meta: u64,
    tiles: u64,
}

/// A free area that is big enough and clean.
fn area(gpu: &Gpu<'_>, space: u32, book: &mut Book, g: &RenderGeometry) -> Result<Sorting> {
    let meta = g.heap_offset as u64;
    let layered = if g.layers > 1 { FIXED.layered_heapmeta_offset } else { 0 };
    let used = (g.scratch_stride as u64 + layered + 0x1ff) & !0x1ff;
    let tiles = (used + PAGE - 1) & !(PAGE - 1);
    let size = tiles + ((g.tpc_bytes as u64 + PAGE - 1) & !(PAGE - 1));
    if size > AREA_SPAN - GUARD {
        gpu.say(format_args!("no room to draw {}x{} with {} layers", g.width_px, g.height_px, g.layers));
        return Err(Failed(NO_MEMORY));
    }
    let free = |i: &usize| book.areas_used >> i & 1 == 0;
    let same = |i: &usize| (book.areas[*i].meta, book.areas[*i].tiles) == (meta, tiles);
    let index = (0..AREA_COUNT)
        .filter(free)
        .find(|i| same(i))
        .or_else(|| (0..AREA_COUNT).filter(free).min_by_key(|&i| (book.areas[i].backed < size, book.areas[i].backed == 0)))
        .ok_or(Failed(BUSY))?;
    let at = book.kernel + AREAS + index as u64 * AREA_SPAN;
    let old = book.areas[index];

    if old.backed < size {
        gpu.back(space, at + old.backed, size - old.backed, GPU).map_err(no_memory)?;
        gpu.publish();
    }
    book.areas[index] = Area { backed: old.backed.max(size), meta, tiles };
    book.write(gpu, space)?;
    if (old.meta, old.tiles) == (meta, tiles) && old.backed >= size {
        zero(gpu, space, at + meta, at + used)?;
    } else {
        zero(gpu, space, at, at + size.min(old.backed))?;
    }
    Ok(Sorting { index, at, heap_meta: at + meta + layered, layer_meta: at + meta, tiles: at + tiles })
}

/// Where a drawing's number, scene and area go once it is done.
pub(crate) fn finished(gpu: &Gpu<'_>, space: u32, scene: u8, area: u8) -> Result {
    let mut book = Book::read(gpu, space).ok_or(Failed(gpu.step))?;
    book.known = 2;
    book.scenes[usize::from(scene) / 32] &= !(1 << (scene % 32));
    book.areas_used &= !(1 << area);
    book.write(gpu, space)
}

impl Queue {
    /// `after` names jobs of this queue that must be done first: a drawing and a compute job, or 0.
    pub(crate) fn render(&mut self, gpu: &mut Gpu<'_>, cmd: &drm_asahi_cmd_render, after: [u64; 2]) -> Result {
        let codec = g16g::CODEC_G16G;
        let stats = g16g::BUNDLE_ADDRESS;

        gpu.step = 45;
        /* a drawing reaches all it needs through 32-bit offsets into this window */
        if self.kernel < WINDOW + GROWN || self.kernel + KERNEL_SIZE > WINDOW + (1 << 32) {
            return Err(Failed(REFUSED));
        }
        let geometry = RenderGeometry::from_cmd(cmd, false, 9).map_err(|_| Failed(REFUSED))?;
        let after = self.checked(after)?;
        let tiling_channel = self.channel(gpu, Stage::Tiling)?;
        let fragment_channel = self.channel(gpu, Stage::Fragment)?;
        let mut book = heap_of(gpu, self.space, self.kernel)?;
        /* nothing else may run on the queue that tells the firmware of the heap */
        if book.known == 1 || (book.known == 0 && !self.idle()) {
            return Err(Failed(BUSY));
        }
        let scene = (0..SCENE_COUNT)
            .map(|i| (book.next_scene + i) % SCENE_COUNT)
            .find(|s| book.scenes[*s as usize / 32] >> (s % 32) & 1 == 0)
            .ok_or(Failed(BUSY))?;
        let sorting = area(gpu, self.space, &mut book, &geometry)?;
        let index = self.take_slot(gpu)?;

        gpu.step = 46;
        let slot = self.slot(index);
        let own = heap(self.space);
        let (tiling, fragment) = (self.lane(Stage::Tiling), self.lane(Stage::Fragment));
        let (tiled, colored) = (self.count(Stage::Tiling) + 1, self.count(Stage::Fragment) + 1);
        let uuid = self.uuid().wrapping_add(tiled.wrapping_mul(2));
        let (tiling_stamp, fragment_stamp) = (tiled.wrapping_mul(0x100), colored.wrapping_mul(0x100));
        let asid = self.space - CONTEXT_0;
        let params = MicroseqRenderParams {
            cmd,
            usc_exec_base: layout::USC_EXEC_BASE,
            asid,
            ta_counter: u64::from(tiled),
            fr_counter: u64::from(colored),
            ta_uuid: uuid,
            fr_uuid: uuid.wrapping_add(1),
            ta_event_slot: self.event(Stage::Tiling),
            fr_event_slot: self.event(Stage::Fragment),
            ta_event_gen: tiled,
            fr_event_gen: colored,
            ta_stamp: tiling_stamp,
            fr_stamp: fragment_stamp,
            ta_work_va: slot + TILING,
            ta_register_alias_va: Self::seen(slot) + TILING + 0x40,
            ta_microseq_va: slot + TILING_PROGRAM,
            ta_queue_va: tiling,
            ta_stats_va: stats + 0x2684,
            fr_work_va: slot + FRAGMENT,
            fr_register_alias_va: Self::seen(slot) + FRAGMENT + 0x80,
            fr_microseq_va: slot + FRAGMENT_PROGRAM,
            fr_queue_va: fragment,
            fr_stats_va: stats + 0x32c8,
            notifier_va: slot + NOTIFIER,
            support_va: support(self.space),
            shared_tail_ta_va: self.tail(Stage::Tiling),
            shared_tail_fr_va: self.tail(Stage::Fragment),
            ta_driver_stamp_va: self.driver_stamp(Stage::Tiling),
            ta_fw_stamp_va: self.stamp(Stage::Tiling),
            fr_driver_stamp_va: self.driver_stamp(Stage::Fragment),
            fr_fw_stamp_va: self.stamp(Stage::Fragment),
            ta_ts_start_va: slot + TIMES,
            ta_ts_end_va: slot + TIMES + 8,
            fr_ts_start_va: slot + TIMES + 0x10,
            fr_ts_end_va: slot + TIMES + 0x18,
            user_ts_vtx_start_va: 0,
            user_ts_vtx_end_va: 0,
            user_ts_frag_start_va: 0,
            user_ts_frag_end_va: 0,
            pb_slot: asid,
            manager_va: own + MANAGER,
            scene_va: own + SCENES + u64::from(scene) * SceneRecord::SIZE as u64,
            empty_buffer_va: own + EMPTY_SCENE,
            scene_slot: u64::from(scene),
            cycle: TVB.cycle_base + u64::from(scene) * TVB.cycle_stride,
            tilemap_va: sorting.at,
            heapmeta_va: sorting.heap_meta,
            layermeta_va: sorting.layer_meta,
            tpc_va: sorting.tiles,
            tpc_size: geometry.tpc_bytes as u64,
            deflake_1_va: FIXED.deflake_va + FIXED.deflake_offsets[0],
            deflake_2_va: FIXED.deflake_va + FIXED.deflake_offsets[1],
            deflake_3_va: FIXED.deflake_va + FIXED.deflake_offsets[2],
            ta_status_va: FIXED.ta_status_va,
            fr_status_va: FIXED.fr_status_va,
            aux_fb_va: FIXED.aux_fb_va,
            vtx_attachments: &[],
            frag_attachments: &[],
            core_mask: u64::from(gpu.s.core_mask),
            tiling_control: g16g::MICROSEQ_PROFILE_G16G.tiling_control,
            mesh_payload_va: None,
        };
        {
            // SAFETY: nobody else has it during this call, and nothing in this block calls back.
            let staging = unsafe { &mut *STAGING.0.get() };
            staging.fill(0);
            let (work, rest) = staging.split_at_mut(0x1000);
            let (program, rest) = rest.split_at_mut(0x1000);
            let (work2, program2) = rest.split_at_mut(0x1000);
            /* refused commands stop here, with nothing written that matters */
            let parts = [
                (slot + TILING, (codec.encode_tiling_work)(&params, work), &*work),
                (slot + TILING_PROGRAM, (codec.encode_tiling_microseq)(&params, program), &*program),
                (slot + FRAGMENT, (codec.encode_fragment_work)(&params, work2), &*work2),
                (slot + FRAGMENT_PROGRAM, (codec.encode_fragment_microseq)(&params, program2), &*program2),
            ];
            if parts.iter().any(|(_, used, _)| used.is_err()) {
                return Err(Failed(REFUSED));
            }
            for (to, used, from) in parts {
                gpu.write(to, &from[..gpu.encoded(used)?])?;
            }
        }
        let mut notifier = [0u8; 0x100];
        gpu.write(slot + THRESHOLD, &2u64.to_le_bytes())?;
        gpu.read(slot + NOTIFIER, &mut notifier)?;      /* the firmware's links in it stay */
        if let Some(header) = codec.write_notifier_header {
            gpu.encoded(header(slot + THRESHOLD, fragment_stamp, asid, &mut notifier))?;
        }
        gpu.write(slot + NOTIFIER, &notifier)?;
        gpu.write(slot + TIMES, &[0; 32])?;
        let jobs = support(self.space) + GUARD;
        gpu.write(jobs, &gpu.read_u32(jobs)?.wrapping_add(2).to_le_bytes())?;

        /* tiling: the heap if it is new, what to wait for, the job */
        let mut items = slot + crate::queue::ITEMS;
        if book.known == 0 {
            let mut first = [0u8; 0x40];
            let used = gpu.encoded((codec.encode_init_bm)(
                &MicroseqInitBmParams {
                    asid, pb_slot: asid, block_count: book.blocks, manager_va: own + MANAGER, stamp_value: tiling_stamp,
                },
                &mut first,
            ))?;
            gpu.write(items, &first[..used])?;
            self.push(gpu, Stage::Tiling, items)?;
            items += 0x40;
            book.known = 1;
        }
        for (stage, stamp) in after.into_iter().flatten() {
            self.push_wait(gpu, Stage::Tiling, items, (stage, stamp), tiling_stamp, uuid)?;
            items += 0x40;
        }
        self.push(gpu, Stage::Tiling, slot + TILING)?;
        self.push_wait(gpu, Stage::Fragment, items, (Stage::Tiling, tiling_stamp), fragment_stamp, uuid.wrapping_add(1))?;
        self.push(gpu, Stage::Fragment, slot + FRAGMENT)?;

        book.submissions = book.submissions.wrapping_add(1);
        gpu.write(own + COUNTER, &book.submissions.to_le_bytes())?;
        book.next_scene = (scene + 1) % SCENE_COUNT;
        book.scenes[scene as usize / 32] |= 1 << (scene % 32);
        book.areas_used |= 1 << sorting.index;
        book.write(gpu, self.space)?;
        self.sent(index, Some((scene as u8, sorting.index as u8)), fragment_stamp, tiling_stamp);
        /* the firmware must find the second half waiting once the first is done */
        self.commit(gpu, &[(Stage::Fragment, fragment_channel), (Stage::Tiling, tiling_channel)])
    }
}
