// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 The PureDarwin Project
/* The add-on over PDAppleAGX's own address-space code and a firmware that follows every pointer it is given.
 * tools: ./test.sh */
#include "PDAGXClient.h"
#include "../../src/Kernel/Extensions/PDDRMasahi/tests/fake.h"
#include <errno.h>
#include <unistd.h>
#include "asahi_drm.h"
#include "../../src/Kernel/Extensions/PDDRMasahi/include/uapi/drm/pd_asahi_drm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <set>
#include <string>
#include <new>
#include <vector>

#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n%s", __LINE__, #x, gText.c_str()); exit(1); } } while (0)
static std::string gText;
extern "C" const PDAGXAddOn pd_agx_g16g;
/* the ready-made `core` was built to unwind; the kernel build makes its own that does not */
extern "C" void rust_eh_personality(void) { abort(); }

static const uint64_t kTTB = 0x10100000000, kPT = 0x10100004000, kNew = 0x10200000000, kFw = 0xfffffc2000000000;
static const uint64_t kMask = 0x3ffffffc000;

struct Model : AGXBus, AGXMemory {
    AGXHandoff h = {};
    std::map<uint64_t, std::vector<uint64_t>> ram;
    std::map<uint32_t, uint32_t> regs;
    uint32_t given = 0, limit = 1u << 30;
    uint32_t next = 0;
    bool published = false, mute = false, stuck = false, refused = false, dead = false, live = false, ran = false;
    bool unread = false, unfinished = false, wrong = false, fault = false, silent = false;
    uint64_t root = 0;
    int sent = 0;

    Model()
    {
        h.regions[AGXHandoff::kTTBs].base = kTTB; h.regions[AGXHandoff::kTTBs].size = 0x4000;
        h.regions[AGXHandoff::kPageTables].base = kPT; h.regions[AGXHandoff::kPageTables].size = 0x20000;
        for (uint64_t p = kTTB; p < kPT + 0x20000; p += 0x4000) ram[p].resize(2048);
        h.stateCount = 10;
        for (uint32_t i = 0; i < 10; i++) h.states[i] = { 338000000ull + i * 120000000, 300000000ull + i * 110000000, 600000 + i * 40000, 700000 + i * 30000, { i, i } };
        h.memoryChannels = 3;
        regs[0xd60068] = 0xdead;
    }
    std::vector<uint64_t> *last[64] = {}; uint64_t lastAt[64] = {};     /* the pages used lately; a map is slow */
    uint64_t &at(uint64_t a)
    {
        const uint64_t p = a & ~0x3fffull; const int i = p >> 14 & 63;
        if (lastAt[i] != p || !last[i]) { auto f = ram.find(p); CHECK(f != ram.end()); last[i] = &f->second; lastAt[i] = p; }
        CHECK((a & 7) == 0);
        return (*last[i])[(a & 0x3fff) / 8];
    }
    uint64_t read64(uint64_t a) override { return at(a); }
    void write64(uint64_t a, uint64_t v) override { at(a) = v; published = false; }
    void publish(void) override { published = true; }
    void barrier(void) override {}
    bool newPage(uint64_t *a) override { if (given == limit) return false;
        given++;
        if (!freed.empty()) { *a = freed.back(); freed.pop_back(); } else *a = kNew + 0x4000ull * next++;
        ram[*a].assign(2048, 0); return true; }
    std::vector<uint64_t> freed;
    /* the firmware writes its cache back into memory at some point; into someone else's if we gave it away */
    void freePage(uint64_t p) override { CHECK(p >= kNew && ram.count(p) && !cache.count(p)); ram.erase(p); last[p >> 14 & 63] = nullptr; freed.push_back(p); given--; }
    bool reaches(uint64_t p) override { return ram.count(p) != 0; }
    uint64_t walk(uint64_t t, uint64_t va)
    {
        uint32_t x[3] = { (uint32_t)(va >> 36) & 63, (uint32_t)(va >> 25) & 2047, (uint32_t)(va >> 14) & 2047 };
        for (int l = 0; l < 2; l++) { uint64_t e = at(t + x[l] * 8); if ((e & 3) != 3) return 0; t = e & kMask; }
        return at(t + x[2] * 8);
    }
    uint64_t entry(uint64_t va) { return walk(kPT, va); }
    uint64_t load(uint64_t va, int bytes = 8)
    {
        uint64_t v = 0;
        for (int i = 0; i < bytes; i++) { uint64_t e = entry(va + i); CHECK(e & 1); uint64_t p = (e & kMask) | ((va + i) & 0x3fff); v |= (at(p & ~7ull) >> ((p & 7) * 8) & 0xff) << (i * 8); }
        return v;
    }
    void store32(uint64_t va, uint32_t v) { uint64_t p = (entry(va) & kMask) | (va & 0x3fff); uint64_t &w = at(p & ~7ull); int s = (p & 7) * 8; w = (w & ~(0xffffffffull << s)) | (uint64_t)v << s; }
    /* what the firmware does with the first command: follows it from the ring to the barriers */
    void takePages(void)
    {
        const uint64_t data = kFw + 0xc04d8000 + 0x16240;
        CHECK(live && published && load(data) == 1 && load(data + 16, 4) == 1 && load(data + 20, 4) == 0x01010002);
        CHECK(!load(kFw + 0x3f190));
        if (!unread) store32(control + 0x48, 160);
    }
    void report(const std::vector<uint32_t> &words)
    {
        uint32_t at = (uint32_t)load(kFw + 0x3f1e0, 4);
        for (size_t i = 0; i < 18; i++) store32(kFw + 0x3f440 + at * 0x48 + i * 4, i < words.size() ? words[i] : 0);
        store32(kFw + 0x3f1e0, (at + 1) & 255);
    }
    void runFirst(void)
    {
        const uint64_t queue = load(kFw + 0xc04d8000 + 0x16240 + 8), ring = kFw + 0xc00150c0;
        CHECK(queue == kFw + 0xc0004980 && load(control + 0x48, 4) == 160);
        bool points = false;
        for (int i = 0; i < 0xb0; i += 4) points |= load(queue + i) == ring;
        CHECK(points);
        for (int i = 0; i < 2; i++) { uint64_t b = load(ring + i * 8); CHECK(load(b, 4) == 4 && load(b + 4) == kFw + 0x138000 && load(b + 20, 4) == 0); }
        if (fault) { report({ 4, 1, 0, 1, 0x77 }); return; }
        report({ 1, 2, 3, 4 });
        std::vector<uint32_t> w = { 13, 1, 0 };
        for (uint64_t v : { control, table, table }) { w.push_back((uint32_t)v); w.push_back((uint32_t)(v >> 32)); }
        w.push_back(wrong ? 152 : 160);
        if (!silent) report(w);
        store32(kFw + 0x3f3e0, 37);
        regs[0xd64040] = 1;
        if (unfinished) return;
        regs[0xd64048] = 1; store32(kFw + 0x150c0 + 0x30, 2); ran = true;
    }
    uint64_t control = 0, table = 0;

    /* ---- queues and jobs, from the doorbell down to what the GPU itself reads ---- */
    std::map<uint64_t, std::vector<uint64_t>> cache;    /* pages private to the firmware, as it last saw them */
    std::map<uint64_t, uint32_t> heads;                 /* by queue */
    std::set<uint64_t> attached;                        /* contexts it numbered */
    uint32_t controlAt = 3, jobs = 0, launches = 0, lateJobs = 0;
    bool hang = false, lost = false, keep = false;
    std::vector<uint64_t> held;

    void cached(uint64_t va)
    {
        uint64_t e = entry(va), p = e & kMask;
        CHECK((e & 1) && (e >> 6 & 3) == 1);            /* the firmware's */
        if (e >> 2 & 7) return;
        std::vector<uint64_t> &now = ram[p], &old = cache.emplace(p, now).first->second;
        const size_t line = (va & 0x3fc0) / 8;
        CHECK(!memcmp(&old[line], &now[line], 64));     /* else it would act on something old */
    }
    uint64_t firm(uint64_t va, int bytes = 8) { cached(va); cached(va + bytes - 1); return load(va, bytes); }
    void firmStore(uint64_t va, uint32_t v) { cached(va); store32(va, v); uint64_t p = entry(va) & kMask; if (cache.count(p)) cache[p] = ram[p]; }
    uint64_t gpuEntry(uint32_t context, uint64_t va)
    {
        uint64_t t = at(kTTB + context * 16);
        CHECK((t & 1) && t >> 48 == context && (at(kTTB + context * 16 + 8) & 1) && va < 1ull << 42);
        uint64_t e = walk(t & kMask, va);
        if (!((e & 1) && (e >> 6 & 3) == 2)) printf("context %u cannot reach 0x%llx\n", context, (unsigned long long)va);
        CHECK((e & 1) && (e >> 6 & 3) == 2);
        return e;
    }
    uint32_t gpu(uint32_t context, uint64_t va, bool program = false)
    {
        uint64_t e = gpuEntry(context, va), p = (e & kMask) | (va & 0x3fff);
        if (program) CHECK(!(e >> 54 & 1));
        return (uint32_t)(at(p & ~7ull) >> ((p & 4) * 8));
    }
    uint64_t gpu64(uint32_t context, uint64_t va) { return gpu(context, va) | (uint64_t)gpu(context, va + 4) << 32; }
    void writable(uint32_t context, uint64_t va, uint64_t size) { for (uint64_t o = 0; o < size; o += 0x4000) CHECK(gpuEntry(context, va + o) >> 54 & 1); }

    void runStream(uint32_t context, uint64_t at, uint64_t end)
    {
        for (int i = 0; ; i++) {
            CHECK(i < 100);
            uint32_t w = gpu(context, at);
            if (w >> 29 == 3) { at += 4; continue; }                                        /* a barrier */
            if (w >> 29 == 2) { CHECK(at + 8 == end); return; }                             /* the end */
            if (w >> 29 == 1) { at = (uint64_t)(w & 0x3ff) << 32 | gpu(context, at + 4); continue; }    /* a jump */
            CHECK(w == 0x00880000 && gpu(context, at + 4) == 0x01000040);                   /* the M4's form, not the M5's */
            uint64_t launch = (uint64_t)gpu(context, at + 8) << 6 | (uint64_t)(gpu(context, at + 12) & 0xff) << 40;
            for (int k = 0; k < 6; k++) CHECK(gpu(context, at + 16 + k * 4) == 1);
            CHECK(gpu(context, launch + 0x30, true) == 0x412a0077 && gpu(context, launch + 0x5c, true) == 0x0e);
            uint32_t a = gpu(context, launch + 0x38, true), b = gpu(context, launch + 0x3c, true);
            CHECK((a & 0xffff) == 0x177 && b >> 8 == 0x020000 && gpu(context, launch + 0x40, true) == 0x00f70080);
            uint64_t entry = a >> 16 | (b & 0xff) << 16;
            CHECK(entry > 0x2a && gpu(context, (launch & ~0xffffffffull) + (entry - 0x2a) / 2, true) == 0x0e);
            launches++; at += 40;
        }
    }
    struct Lane { uint32_t stage, event, target; };
    std::map<uint64_t, Lane> lanes;                     /* by queue */
    uint32_t taken[3] = {}, seed = 1;
    bool lazy = false;                                  /* runs only what `work` is asked to, in any order */
    /* the outer channels: which queue has how much more to do. Stages: 0 tiling, 1 fragment, 2 compute */
    void take(uint32_t stage)
    {
        static const uint32_t producer[3] = { 0xd60010, 0xd60030, 0xd60050 }, consumer[3] = { 0xd64020, 0xd64060, 0xd640a0 }, rings[3] = { 0xd240, 0x13240, 0x19240 };
        for (uint32_t &at = taken[stage]; at != regs[producer[stage]]; at = (at + 1) % 256) {
            const uint64_t outer = kFw + 0xc04d8000 + rings[stage] + at * 0x18;
            const uint64_t queue = load(outer + 8);
            const uint32_t word = (uint32_t)load(outer + 20, 4), event = word >> 16 & 0xff;
            CHECK(published && load(outer + 16, 4) == stage && event >= 32 && event < 128 && (event - 32) % 3 == stage);
            CHECK(word >> 24 == (heads.count(queue) ? 0 : 1));
            uint64_t pointers = 0, ring = 0, context = 0;
            for (int i = 0; i < 0x30; i += 8) { uint64_t v = firm(queue + i); if (v == queue + 0x8000) pointers = v; if (v == queue + 0x10000) ring = v; }
            for (int i = 0; i < 0xb0; i += 4) if (firm(queue + i) == (queue & ~0x7fffffull) + 0x8000) context = queue - queue % 0x800000 + 0x8000;
            CHECK(pointers && ring && context && firm(pointers + 0x40, 4) == (word & 0xffff));
            CHECK(firm(context - 0x8000 + 8) == context - 0x8000);                                          /* its list of jobs */
            if (!attached.count(context)) { CHECK(firm(context, 1) == 0xff); firmStore(context, 0x00ff0705); attached.insert(context); }
            heads[queue]; lanes[queue] = { stage, event, word & 0xffff };
            regs[consumer[stage]] = regs[consumer[stage] + 8] = (at + 1) % 256;
        }
    }
    void settle(void) { if (!lazy) while (work()) {} }
    /* one item of one lane that can go on. False when there is none */
    bool work(void)
    {
        std::vector<uint64_t> ready;
        for (auto &l : lanes) if (heads[l.first] != l.second.target && able(l.first, l.second)) ready.push_back(l.first);
        if (ready.empty()) return false;
        seed = seed * 1103515245 + 12345;
        const uint64_t queue = ready[(seed >> 16) % ready.size()]; const Lane l = lanes[queue];
        const uint64_t item = firm(firm(queue + 0) ? queue + 0x10000 + heads[queue] * 8 : 0);
        bool done = true;
        switch (firm(item, 4)) {
        case 0: CHECK(l.stage == 0); done = runTiling(queue, item, l.event); break;
        case 1: CHECK(l.stage == 1); runFragment(queue, item, l.event); break;
        case 3: CHECK(l.stage == 2); runJob(queue, item, l.event); break;
        case 4: waits++; break;
        case 6: CHECK(l.stage == 0); newHeap(item); break;
        default: CHECK(!"item");
        }
        if (done) heads[queue] = (heads[queue] + 1) % 0x500;
        return done || !lazy;
    }
    bool able(uint64_t queue, const Lane &l)
    {
        const uint64_t item = firm(queue + 0x10000 + heads[queue] * 8), on = firm(item + 4);
        if (halted.count(queue)) return false;
        if (firm(item, 4) != 4) return true;
        CHECK(on == firm(item + 12) && on % 0x8000 == 0 && lanes.count(on - 0x18000) && lanes[on - 0x18000].event == firm(item + 0x20, 4) && on - 0x18000 != queue);
        CHECK(on / 0x800000 == queue / 0x800000 && firm(item + 0x24, 4) && (firm(item + 0x24, 4) & 0xff) == 0);
        return (int32_t)((uint32_t)load(on, 4) - (uint32_t)firm(item + 0x14, 4)) >= 0;
    }

    /* ---- drawing ---- */
    struct Heap { uint64_t manager; uint32_t blocks; };
    std::map<uint32_t, Heap> heaps;                     /* by context, and for good: the real one panics otherwise */
    std::map<uint64_t, uint64_t> halted;                /* queues whose drawing waits for a bigger heap, and what they were promised */
    std::set<uint64_t> busy;                            /* scenes and sorting memory of drawings between their two halves */
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> ran_;  /* when each lane, by event, came to each stamp */
    void did(uint32_t event, uint32_t stamp) { const uint32_t n = (uint32_t)ran_.size(); CHECK(ran_.insert({ { event, stamp }, n }).second); }
    uint32_t drawings = 0, waits = 0, hungry = 0, grown = 0, refusedGrowth = 0;
    static const uint64_t kWindow = 0x1000000000;

    void blocks(uint32_t context, uint32_t from, uint32_t to)
    {
        const uint64_t manager = heaps[context].manager, pages = firm(manager + 0x20), list = firm(manager + 0x44);
        for (uint32_t i = from; i < to; i++) {
            const uint32_t id = (uint32_t)firm(list + i * 8);
            CHECK(firm(list + i * 8) >> 32 == 0);
            writable(context, kWindow + id * 0x8000ull, 0x20000);
            for (uint32_t k = 0; k < 4; k++) if (from) store32(pages + (i * 4 + k) * 4, id + k); else CHECK(firm(pages + (i * 4 + k) * 4, 4) == id + k);
            /* the GPU has the same list */
            CHECK(gpu(context, kWindow + 0x258000 + i * 16) == id);
        }
    }
    void newHeap(uint64_t item)
    {
        const uint32_t context = (uint32_t)firm(item + 4, 4), count = (uint32_t)firm(item + 0x10, 4); const uint64_t manager = firm(item + 0x14);
        CHECK(context >= 4 && context < 64 && firm(item + 8, 4) == context && !heaps.count(context) && count == 11);
        CHECK(firm(manager + 0xc, 4) == context && firm(manager + 0x3c, 4) == count && firm(manager + 0x38, 4) == 6579 && firm(manager + 0x34, 4) == count * 4 && firm(manager + 0x54, 4) == count * 4 - 1);
        CHECK(firm(manager + 0x28, 4) == 0x258000 && firm(manager + 0x84, 4) == 0x248000);
        CHECK(firm(firm(manager + 0x4c)) == (count | (uint64_t)count << 32) && firm(firm(manager + 0x4c) + 0x60, 4) == 1);
        CHECK(load(kFw + 0x128000 + context * 16) == ((uint32_t)((kWindow + 0x258000) >> 4) | (uint64_t)(count * 4) << 32));
        heaps[context] = { manager, count };
        blocks(context, 0, count); writable(context, kWindow + 0x248000, 0x4000); writable(context, kWindow + 0x240000, 0x4000);
    }
    /* what both halves say of the heap and the memory they sort in */
    std::map<uint32_t, uint64_t> half(uint64_t work, uint32_t context, uint64_t manager, uint64_t scene, uint64_t empty, uint64_t alias, uint32_t count, uint64_t own)
    {
        CHECK(context >= 4 && context < 64 && heaps.count(context) && heaps[context].manager == manager);
        const uint64_t scenes = empty - 0x2800, n = (scene - scenes) / 0x80;
        CHECK(n < 80 && (scene - scenes) % 0x80 == 0 && firm(scene + 0x28) == 0x240000 + n * 0x30 && firm(scene + 0x4c, 4) == 1 && firm(scene) == kWindow + 0x80000 + n * 4);
        CHECK(firm(empty + 0x28) == 0 && firm(scene + 0x40) == firm(manager + 0x4c) + 0x40);
        CHECK((gpuEntry(context, firm(scene)) & kMask) == (entry(firm(scene + 8)) & kMask) && gpuEntry(context, firm(scene)) >> 54 & 1);
        std::map<uint32_t, uint64_t> r;
        for (uint32_t i = 0; i < count; i++) {
            uint64_t a = alias + i * 12;
            CHECK((gpuEntry(context, a) & kMask) == (entry(own + i * 12) & kMask) && (gpuEntry(0, a) & kMask) == (entry(own + i * 12) & kMask) && a % 0x4000 == (own + i * 12) % 0x4000);
            r[gpu(context, a)] = gpu(context, a + 4) | (uint64_t)gpu(context, a + 8) << 32;
        }
        return r;
    }
    bool runTiling(uint64_t queue, uint64_t work, uint32_t event)
    {
        const uint32_t context = (uint32_t)firm(work + 0xc, 4), stamp = (uint32_t)firm(work + 0x888, 4);
        const uint64_t notifier = firm(work + 0x10), manager = firm(work + 0x20), scene = firm(work + 0x28), program = firm(work + 0x770);
        std::map<uint32_t, uint64_t> r = half(work, context, manager, scene, firm(work + 0x30), firm(work + 0x740), 65 + 6, work + 0x40);
        CHECK(firm(work + 0x748, 4) == (65 | 65 * 12 << 16) && firm(work + 0x18) == context && firm(work + 0x88c, 4) == event);
        CHECK(firm(firm(notifier)) == 2 && firm(notifier + 0x24, 4) == context && firm(notifier + 8, 4) == firm(work + 0x780, 4));
        CHECK(firm(work + 0x778, 4) == 0x300 && firm(program, 4) == 5 && firm(program + 0x14) == work + 0x40 && firm(program + 0x1c) == manager && firm(program + 0x24) == scene && firm(program + 0x34) == queue);
        CHECK(firm(program + 0x2b0) == firm(work + 0x880) && firm(program + 0x2fc, 4) == 0x40000002 && firm(program + 0x268, 4) == 6 && (entry(firm(program + 0x2c)) & 1));
        CHECK(firm(work + 0x8ff) == (firm(program + 0x190) >> 8 | 1ull << 56));
        CHECK(entry(firm(work + 0x910) << 8 | 0xff00000000000000) & 1);
        writable(context, firm(program + 0x1a8), 0x4000);
        /* the memory to sort in: writable, and what the GPU keeps its place in is zero at the start */
        const uint64_t map = kWindow + r[0x1c039], tiles = kWindow + r[0x1c0a1], meta = kWindow + (r[0x1c031] & ~(1ull << 63)), size1 = r[0x1c0b1], layers = firm(work + 0x8a0) + 1;
        writable(context, map, size1 * 64 * layers); writable(context, tiles, firm(work + 0x768)); writable(context, meta & ~0x3fffull, 0x4000);
        CHECK(firm(work + 0x768) == r[0x1c0a9] * 64 * layers && tiles % 0x4000 == 0 && tiles >= meta + 0x200 && meta >= map + size1 * 64 * layers);
        for (uint64_t o = meta & ~0xfffull; o < meta + 0x200; o += 8) CHECK(gpu64(context, o) == 0);
        for (uint64_t o = 0; o < size1 * 64 * layers; o += 0x1000) CHECK(gpu64(context, map + o) == 0 || gpu64(context, map + o) == size1);
        for (uint64_t o = 0; o < firm(work + 0x768); o += 0x1000) CHECK(gpu64(context, tiles + o) == 0 || gpu64(context, tiles + o) == ~size1);
        for (uint32_t reg : { 0x10111u, 0x10119u }) writable(context, kWindow + (r[reg] & ~0x3fffull), 0x4000);
        writable(context, kWindow + (r[0x1c950] & 0xffffc000), 0x4000); writable(context, r[0x14318] & ~0x3fffull, 0x4000);
        if (!halted.count(queue) && !waitingGrowth.erase(queue)) { CHECK(busy.insert(scene).second && busy.insert((uint64_t)context << 48 | map).second); }
        if (fault) { report({ 4, context, 0, event, stamp }); halted[queue] = 0; return false; }
        if (hungry) {
            hungry--; halted[queue] = context; waitingGrowth.insert(queue);
            report({ 6, context, context, 0x70 + hungry, 0x55, 9, 0 }); return false;
        }
        CHECK(gpu(context, kWindow + r[0x1c880]) == 0xc0000000);
        for (uint64_t o = 0; o < size1 * 64 * layers; o += 0x1000) gpuStore(context, map + o, size1);
        for (uint64_t o = 0; o < firm(work + 0x768); o += 0x1000) gpuStore(context, tiles + o, ~size1);
        gpuStore(context, meta, 0x1234);
        if (lazy) did(event, stamp);
        timed(firm(work + 0x8c8), firm(work + 0x8d0));
        store32(firm(work + 0x880), stamp); store32(firm(work + 0x878), stamp);
        report({ 1, 0, 0, 0 });
        return true;
    }
    std::set<uint64_t> waitingGrowth;
    uint64_t clock = 1000;                              /* 24 MHz */
    bool untimed = false;
    void timed(uint64_t start, uint64_t end) { CHECK(!firm(start) && !firm(end)); if (untimed) return; firmStore64(start, clock += 7); firmStore64(end, clock += 5); }
    void firmStore64(uint64_t va, uint64_t v) { firmStore(va, (uint32_t)v); firmStore(va + 4, (uint32_t)(v >> 32)); }
    void gpuStore(uint32_t context, uint64_t va, uint64_t v) { uint64_t e = gpuEntry(context, va); CHECK(e >> 54 & 1); at((e & kMask) | (va & 0x3ff8)) = v; }
    void runFragment(uint64_t queue, uint64_t work, uint32_t event)
    {
        const uint32_t context = (uint32_t)firm(work + 0xc, 4), stamp = (uint32_t)firm(work + 0xbd0, 4);
        const uint64_t notifier = firm(work + 0x20), manager = firm(work + 0x28), scene = firm(work + 0x30), program = firm(work + 0x14), map = firm(work + 0x40);
        std::map<uint32_t, uint64_t> r = half(work, context, manager, scene, firm(work + 0x38), firm(work + 0x780), 81 + 6, work + 0x80);
        CHECK(firm(work + 0x788, 4) == (81 | 81 * 12 << 16) && firm(work + 0xbd4, 4) == event && r[0x16429] == map && r[0x1c838] == context && r[0x1ca28] == firm(scene + 0x28));
        CHECK(firm(work + 0x1c, 4) == 0x380 && firm(program, 4) == 7 && firm(program + 0x14) == work + 0x80 && firm(program + 0x1c) == scene && firm(program + 0x4c) == queue && firm(program + 0x54) == work);
        CHECK(firm(program + 0x294) == firm(work + 0xbc8) && firm(program + 0x344, 4) == 0x40000002 && (entry(firm(program + 0x24)) & 1));
        CHECK(firm(work + 0xb70) == 0 && gpu(context, r[0x16461] + 0x600) == 0x60000000 && gpu(context, r[0x16461] + 0x604) == 0x35b);
        writable(context, r[0x16461], 0x4000); writable(context, r[0x14080] & ~0x3fffull, 0x4000); writable(context, firm(program + 0x1c8), 0x4000);
        CHECK(gpu64(context, r[0x16098]) == 0x1234);    /* left by the first half */
        CHECK(busy.erase(scene) && busy.erase((uint64_t)context << 48 | map));
        if (lazy) did(event, stamp); drawings++;
        timed(firm(work + 0xc10), firm(work + 0xc18));
        firmStore(notifier + 0xc, 2);
        if (keep) { firmStore(notifier + 0x94, 1); held.push_back(notifier); }
        store32(firm(work + 0xbc8), stamp); store32(firm(work + 0xbc0), stamp);
        report({ 1, 0, 0, 0 });
    }
    /* the driver's answers in the middle of a drawing */
    void answer(uint64_t m)
    {
        if (load(m, 4) == 9) { CHECK(load(m + 4, 4) == 1 && load(m + 8) == 0xfffffc2212340000 && load(m + 16, 4) == 0x500); overflows++; halted.clear(); settle(); return; }
        const uint32_t context = (uint32_t)load(m + 12, 4); Heap &h = heaps[context];
        CHECK(load(m, 4) == 8 && load(m + 8, 4) == context && load(m + 16, 4) == 0x70 + hungry && load(m + 20, 4) == 0x55 && load(m + 24) == 9);
        const uint64_t both = firm(firm(h.manager + 0x4c));
        CHECK((uint32_t)both == both >> 32 && (load(m + 4, 4) == 1) == ((uint32_t)both > h.blocks) && (uint32_t)both <= 6578);
        if (load(m + 4, 4)) { blocks(context, h.blocks, (uint32_t)both); h.blocks = (uint32_t)both; grown++; }
        else { refusedGrowth++; report({ 7, 0, 1, 0, 0x500, 0, context, 0, 0, 0, 0, 0, 0, 0, 0x12340000, 0xfffffc22 }); return; }
        for (auto q = halted.begin(); q != halted.end();) if (q->second == context) q = halted.erase(q); else ++q;
        settle();
    }
    uint32_t overflows = 0;
    void runJob(uint64_t queue, uint64_t work, uint32_t event)
    {
        const uint32_t context = (uint32_t)firm(work + 0xc, 4), job = (uint32_t)firm(work + 4);
        const uint64_t notifier = firm(work + 0x10), program = firm(work + 0x760), alias = firm(work + 0x720);
        CHECK(firm(work, 4) == 3 && context >= 4 && context < 64);
        CHECK(firm(firm(notifier)) == 1 && /* a job */ firm(notifier + 8, 4) == job && firm(notifier + 0xc, 4) == 0 && firm(notifier + 0x24, 4) == context);
        /* the registers, as the GPU loads them: the same page through three address spaces */
        CHECK(firm(work + 0x728, 4) == (24 | 24 * 12 << 16));
        std::map<uint32_t, uint64_t> r;
        for (int i = 0; i < 24; i++) {
            uint64_t a = alias + i * 12;
            CHECK((gpuEntry(context, a) & kMask) == (entry(work) & kMask) && (gpuEntry(0, a) & kMask) == (entry(work) & kMask));
            CHECK(!(gpuEntry(context, a) >> 54 & 1));
            r[gpu(context, a)] = gpu(context, a + 4) | (uint64_t)gpu(context, a + 8) << 32;
        }
        writable(context, r[0x1a510], 0x2000);
        CHECK(r[0x1a540] == ((uint64_t)context << 32 | 1));
        /* the firmware's little program */
        CHECK(firm(work + 0x768, 4) == 0x300 && firm(program, 4) == 0xb && firm(program + 0x14) == work + 0x20 && firm(program + 0x24) == queue);
        CHECK(firm(program + 0x2c, 4) == context && firm(program + 0x2d4, 4) == 0x40000002);
        CHECK(entry(firm(program + 0x1c)) & 1);
        writable(context, firm(program + 0x188), 0x20000); writable(context, firm(program + 0x178), 0x4000);
        /* the shaders' memory: every page in the list is there and in no other place of it */
        const uint64_t support = firm(program + 0x160);
        CHECK(support == firm(work + 0x86a) && firm(support, 4) == context - 1 && firm(support + 8, 4) == context - 1);
        const uint64_t directory = firm(support + 0x14); const uint32_t capacity = (uint32_t)firm(support + 0x1c, 4), total = (uint32_t)firm(support + 0x2c, 4);
        CHECK(capacity == 0x80000 && total == 8192 && firm(support + 0x24, 4) == 8192 && firm(firm(support + 0x4c), 4) >= job);
        if (job == 1) {
            std::set<uint64_t> seen;
            for (uint32_t i = 0; i < total; i++) { uint64_t p = gpu64(context, directory + i * 8); CHECK(gpu64(context, directory + (capacity - total + i) * 8ull) == p); if (i % 4 == 0) writable(context, p, 0x4000); CHECK(seen.insert(p).second); }
        }
        const uint64_t stamps = firm(work + 0x808);
        CHECK(firm(work + 0x800) == stamps + 0x80 && firm(program + 0x284) == stamps && firm(work + 0x814, 4) == event);
        if (hang) return;
        if (fault) { report({ 4, context, 0, event, (uint32_t)firm(work + 0x810, 4) }); return; }
        runStream(context, r[0x1a420], firm(work + 0x7a0) + 4);
        jobs++; if (lazy) did(event, (uint32_t)firm(work + 0x810, 4));
        timed(firm(work + 0x834), firm(work + 0x83c)); CHECK(!firm(work + 0x844) && !firm(work + 0x84c));
        firmStore(notifier + 0xc, 1);
        if (keep) { firmStore(notifier + 0x94, 1); held.push_back(notifier); }
        store32(stamps, (uint32_t)firm(work + 0x810, 4)); store32(stamps + 0x80, (uint32_t)firm(work + 0x810, 4));
        report({ 1, job, 0, 0 });
    }
    void runControl(void)
    {
        for (; controlAt != regs[0xd60060]; controlAt = (controlAt + 1) % 256) {
            const uint64_t m = kFw + 0xc04d8000 + 0x1df00 + controlAt * 0x40;
            CHECK(published);
            if (load(m, 4) != 0x14) { regs[0xd640c0] = regs[0xd640c8] = (controlAt + 1) % 256; answer(m); continue; }
            const uint32_t fields = (uint32_t)load(m + 8, 4); const uint64_t context = load(m + 0xc);
            if (fields == 0x00ffff00) { CHECK(context == 0); if (!lost) cache.clear(); }
            else { CHECK(attached.count(context) && (fields >> 8 & 0xffff) == 0x0705); CHECK((firm(context, 4) & 0xffffff) == 0xff0705); firmStore(context, 0xffffffff); attached.erase(context); for (int i = 0; i < 3; i++) { heads.erase(context - 0x8000 + 0x20000 + i * 0x20000); lanes.erase(context - 0x8000 + 0x20000 + i * 0x20000); } }
            regs[0xd640c0] = regs[0xd640c8] = (controlAt + 1) % 256;
        }
    }

    void message(uint8_t ep, uint64_t m)
    {
        sent++;
        if (mute) return;
        if (ep == 0x20) {
            CHECK(published && m >> 48 == 0x81 && !root);
            root = (m & ((1ull << 44) - 1)) | 0xfffff00000000000;
            CHECK(root == kFw + 0x100000 && regs[0xd60060] == 1);
            uint64_t p[7];
            for (int i = 0; i < 7; i++) p[i] = load(root + 0x10 + i * 8);
            (void)p;
            regs[0xd640c0] = regs[0xd640c8] = stuck ? 0 : 1;
            store32(kFw + 0x3f180 + 0x14, 1);
        } else if (m == 0x008300000000000a) {
            CHECK(ep == 0x21 && ran);
            take(2); settle();
        } else if (m == 0x0083000000000008) {
            CHECK(ep == 0x21 && ran);
            take(1); take(0); settle();
        } else if (m >> 48 == 0x84 && ran) {
            CHECK(ep == 0x21 && m == 0x0084000000000011);
            runControl();
        } else if (m >> 48 == 0x83) {
            CHECK(ep == 0x21 && m == 0x0083000000000001 && regs[0xd60020] == 1);
            runFirst();
        } else {
            CHECK(ep == 0x21 && published && regs[0xd60060] == 3 && load(kFw + 0x34f88) == kFw + 0x181000000 && load(kFw + 0x34fd4, 4) == 1);
            CHECK(load(kFw + 0xc04d8000 + 0x1df40, 4) == 0x16);
            if (refused) return;
            control = load(kFw + 0xc04d8000 + 0x1df40 + 0x54); table = load(kFw + 0xc04d8000 + 0x1df40 + 0x5c);
            regs[0xd640c0] = regs[0xd640c8] = 3; store32(kFw + 0x3f19c, 1); live = true;
        }
    }
    uint32_t read32(Region r, uint32_t o) override { CHECK(AGXWindowHas(r, o, 4) && o >= 0xd60000 && o < 0xd68000); return regs[o]; }
    void write32(Region r, uint32_t o, uint32_t v) override { CHECK(AGXWindowHas(r, o, 4) && o >= 0xd60000 && o < 0xd68000); regs[o] = v; if (o == 0xd60020 && v == 1) takePages(); }
    uint64_t read64(Region, uint32_t) override { CHECK(!"register"); }
    void write64(Region, uint32_t, uint64_t) override { CHECK(!"register"); }
    void delayUS(uint32_t) override {}
    void log(const char *t) override { gText += std::string("  ") + t + "\n"; }
};

static Model *gModel;
bool PDAGXFirmware::send(uint8_t ep, uint64_t m) { gModel->message(ep, m); return true; }
void PDAGXFirmware::poll(void) { if (gModel->dead) fDead = true; }
bool PDAGXFirmware::start(AGXBus *b, AGXMemory *, const AGXHandoff *) { *this = PDAGXFirmware(); fBus = b; fStarted = true; return true; }

struct Rig {
    PDAGXSpace s; PDAGXFirmware f; AGXIdentity id = { 0x0a021100, 0, 0, 0, 0x3ff };
    PDAGXRunner r; PDAGXState states[AGXHandoff::kMaxStates]; PDAGXServices services;
    const PDAGXAddOn &a = pd_agx_g16g;

    Rig(Model &m) : r { &m, &m, &f, &s, &m.h, &id }
    {
        gModel = &m; gText.clear();
        CHECK(PDAGXRunner::fits(&a));
        f.start(&m, &m, &m.h);
        r.offer(&services, states, 0x12345678);
    }
    int start(Model &m) { return s.open(&m, &m, &m.h) && s.check() ? a.start(&services) : -2; }
};
static int go(Model &m) { Rig rig(m); return rig.start(m); }

typedef std::vector<uint64_t> Memory;
static const uint64_t none[2] = {};
static drm_asahi_cmd_compute command(uint64_t at, uint64_t size) { drm_asahi_cmd_compute c = {}; c.cdm_ctrl_stream_base = at; c.cdm_ctrl_stream_end = at + size; return c; }

/* two programs with the same addresses and three queues between them, for longer than any ring or pool */
static void share(Model &m, Rig &g)
{
    const uint32_t A = PDAGXSpace::kProgram0, B = 64, end[2] = { 0x40000000, 0 };
    const uint64_t kernel = 0x5000000000;
    std::vector<Memory> q(3, Memory(g.a.queueBytes / 8 + 1));
    uint32_t space[3] = { A, A, B }, number[3] = { 0, 31, 7 };
    uint64_t finished = 0, sent[3] = {};

    for (uint32_t s : { A, B }) CHECK(g.s.back((PDAGXSpace::Space)s, 0x4000, 0x4000, PDAGXSpace::kGPU) && g.s.write((PDAGXSpace::Space)s, 0x4000, end, 8) && !g.a.openProgram(&g.services, s, kernel));
    for (int i = 0; i < 3; i++) CHECK(!g.a.openQueue(&g.services, q[i].data(), number[i], space[i], kernel));
    drm_asahi_cmd_compute c = command(0x4000, 8);
    for (int n = 0; n < 1700; n++) {        /* the first one goes round its own ring, all three round the channel's */
        int i = n % 9 < 7 ? 0 : n % 9 - 6, r = g.a.compute(&g.services, q[i].data(), &c, nullptr, 0, none);
        if (r == kPDAGXBusy) { CHECK(sent[i] % 32 == 0); CHECK(!g.a.progress(&g.services, q[i].data(), &finished) && finished == sent[i]); r = g.a.compute(&g.services, q[i].data(), &c, nullptr, 0, none); }
        CHECK(r == 0); sent[i]++;
    }
    CHECK(m.jobs == 1700 && g.a.closeQueue(&g.services, q[0].data()) == kPDAGXBusy);
    /* done, but the firmware still holds on to them */
    for (int i = 0; i < 3; i++) CHECK(!g.a.progress(&g.services, q[i].data(), &finished) && finished == sent[i]);
    m.keep = true;
    CHECK(!g.a.compute(&g.services, q[2].data(), &c, nullptr, 0, none) && !g.a.progress(&g.services, q[2].data(), &finished) && finished == sent[2]);
    m.keep = false;
    for (uint64_t n : m.held) m.firmStore(n + 0x94, 0);
    CHECK(!g.a.progress(&g.services, q[2].data(), &finished) && finished == sent[2] + 1);
    /* commands that lead nowhere are refused before the firmware hears of them */
    int before = m.sent;
    for (drm_asahi_cmd_compute bad : { command(0, 8), command(0x4000, 0), command(0x4002, 8), command(0x4000, -4) }) CHECK(g.a.compute(&g.services, q[1].data(), &bad, nullptr, 0, none) == kPDAGXRefused);
    CHECK(m.sent == before && !g.a.compute(&g.services, q[1].data(), &c, nullptr, 0, none) && !g.a.progress(&g.services, q[1].data(), &finished) && finished == sent[1] + 1);
    CHECK(g.a.openQueue(&g.services, Memory(q[0].size()).data(), 32, A, kernel) == 30 && g.a.openProgram(&g.services, 4, kernel) == 20);
    for (int i = 0; i < 3; i++) CHECK(!g.a.closeQueue(&g.services, q[i].data()));
    for (uint32_t s : { A, B }) CHECK(!g.a.closeProgram(&g.services, s, kernel) && g.s.unmap((PDAGXSpace::Space)s, 0x4000, 0x4000, true) == false);
    CHECK(m.attached.empty());
    printf("  %u jobs from 3 queues of 2 programs\n", m.jobs);
}

/* the way a graphics driver sees it */
static void client(Model &m, const std::string &how)
{
    Rig g(m); CHECK(g.start(m) == 0);
    std::vector<uint64_t> space(sizeof(PDAGXClient) / 8 + 1);
    PDAGXClient &c = *new (space.data()) PDAGXClient;
    const uint64_t kernel = 0x30000000000, mine = 0x10300000000; uint32_t p[2], q[3], extra; uint64_t job = 0, last = 0;
    CHECK(c.open(&g.r, &g.a, &g.services));
    PDAGXDescription d; c.describe(&d);
    CHECK(d.maxKHz == 1418000 && d.coreMask == 0x3ff && d.revision == 0x11 && d.end == 0x3ffffff8000);
    for (int i = 0; i < 4; i++) { m.ram[mine + i * 0x4000].assign(2048, 0); }
    m.ram[mine][0] = 0x40000000;
    if (how == "client") {
        /* no program, no place, no memory of the driver's own */
        CHECK(c.openProgram(kernel + 0x4000, &extra) == kPDAGXInvalid && c.openProgram(0x7000000000 - 0x4000000, &extra) == kPDAGXInvalid && c.openProgram(0x3ffc0000000, &extra) == kPDAGXInvalid && c.openProgram(0, &extra) == kPDAGXInvalid);
        CHECK(c.map(5, 0x4000, mine, 0x4000, true) == kPDAGXInvalid && c.openQueue(5, &extra) == kPDAGXInvalid && c.closeQueue(0) == kPDAGXInvalid && c.closeProgram(5) == kPDAGXInvalid && c.finished(99, 0) == kPDAGXInvalid);
    }
    for (int i = 0; i < 2; i++) { CHECK(!c.openProgram(kernel, &p[i]) && !c.map(p[i], 0x8000, mine, 0x4000, false)); }
    for (int i = 0; i < 3; i++) CHECK(!c.openQueue(p[i / 2], &q[i]));
    drm_asahi_cmd_compute cmd = command(0x8000, 8);
    if (how == "client-fault") {
        m.fault = true;
        CHECK(!c.compute(q[0], &cmd, nullptr, 0, none, &job) && c.finished(q[0], job) == kPDAGXLost && c.lost() && c.compute(q[2], &cmd, nullptr, 0, none, &job) == kPDAGXLost);
        CHECK(c.closeQueue(q[0]) == kPDAGXLost && c.openProgram(kernel, &extra) == kPDAGXLost && !c.unmap(p[0], 0x8000, 0x4000));
        return;
    }
    if (how == "client-dead") { CHECK(!c.compute(q[0], &cmd, nullptr, 0, none, &job)); m.dead = true; g.f.poll(); CHECK(c.finished(q[0], job) == kPDAGXLost); return; }
    for (uint64_t bad : { kernel, kernel + kPDAGXKernelSize - 0x4000, 0x7000000000ull, 0x76ffffc000ull, 0ull, 0x9000ull, 0x3ffffff8000ull, ~0x3fffull }) CHECK(c.map(p[0], bad, mine, 0x4000, true) == kPDAGXInvalid && c.unmap(p[0], bad, 0x4000) == kPDAGXInvalid);
    CHECK(c.map(p[0], kernel - 0x4000, mine, 0x8000, true) == kPDAGXInvalid && c.map(p[0], 0x4000, mine, 0x8000, true) == kPDAGXInvalid && c.map(p[0], 0x10000, mine, 0, true) == kPDAGXInvalid);
    CHECK(c.map(p[0], 0x10000, mine, ~0x3fffull, true) == kPDAGXInvalid && c.unmap(p[0], 0x8000, 0x8000) == kPDAGXInvalid && c.closeProgram(p[0]) == kPDAGXInvalid);
    for (int n = 0; n < 100; n++) {
        int r = c.compute(q[n % 3], &cmd, nullptr, 0, none, &job);
        if (r == kPDAGXNotYet) { CHECK(!c.finished(q[n % 3], last / 3)); r = c.compute(q[n % 3], &cmd, nullptr, 0, none, &job); }
        CHECK(!r && job == n / 3u + 1); last = n;
    }
    CHECK(c.finished(q[1], 34) == kPDAGXInvalid && c.closeQueue(q[1]) == kPDAGXNotYet);
    cmd.cdm_ctrl_stream_end = 0; CHECK(c.compute(q[0], &cmd, nullptr, 0, none, &job) == kPDAGXInvalid && !c.lost());
    for (int i = 0; i < 3; i++) CHECK(!c.finished(q[i], 33) && (i || !c.finished(q[i], 34)) && !c.closeQueue(q[i]));
    /* all there are, then none left, then again */
    const uint32_t before = m.given;
    for (int round = 0; round < 2; round++) {
        std::vector<uint32_t> all;
        while (!c.openQueue(p[1], &extra)) all.push_back(extra);
        CHECK(all.size() == kPDAGXQueues);
        for (uint32_t one : all) CHECK(!c.closeQueue(one));
    }
    CHECK(m.given >= before);
    m.limit = m.given + 100; CHECK(c.openProgram(kernel, &extra) == kPDAGXNoMemory && !c.lost()); m.limit = 1u << 30;
    CHECK(!c.unmap(p[0], 0x8000, 0x4000) && !c.closeProgram(p[0]) && !c.closeProgram(p[1]) && !c.openProgram(kernel, &p[0]) && !c.closeProgram(p[0]));
    for (int i = 0; i < 4; i++) CHECK(m.ram.count(mine + i * 0x4000));     /* the caller's memory is still the caller's */
}

static const uint64_t kDraw = 0x10afc00000, kStream = 0x1010000000;
static drm_asahi_cmd_render drawing(uint32_t w = 64, uint32_t h = 64, uint32_t layers = 1, uint32_t samples = 1, uint32_t tile = 32)
{
    drm_asahi_cmd_render c = {}; c.vdm_ctrl_stream_base = kStream + 0x40; c.width_px = w; c.height_px = h; c.layers = layers; c.samples = samples; c.sample_size_B = 4;
    c.utile_width_px = c.utile_height_px = tile; return c;
}

/* drawing, next to compute jobs, over a firmware that takes its time and works in any order it is allowed to */
static void draw(Model &m, const std::string &how)
{
    Rig g(m); CHECK(g.start(m) == 0);
    std::vector<uint64_t> space(sizeof(PDAGXClient) / 8 + 1), q0(g.a.queueBytes / 8 + 1);
    PDAGXClient &c = *new (space.data()) PDAGXClient; CHECK(c.open(&g.r, &g.a, &g.services));
    const uint64_t mine = 0x10300000000; uint32_t p[2], q[3], extra; uint64_t job = 0;
    m.ram[mine].assign(2048, 0); m.ram[mine][0] = 0x40000000; m.ram[mine][8] = 0xc0000000;
    auto open = [&](uint32_t &program, uint64_t kernel) { CHECK(!c.openProgram(kernel, &program) && !c.map(program, kStream, mine, 0x4000, false)); };
    auto finish = [&](uint32_t queue, uint64_t j) { int r = kPDAGXNotYet; for (int i = 0; i < 20000 && r == kPDAGXNotYet; i++) { r = c.finished(queue, j); if (m.lazy) m.work(); } return r; };
    drm_asahi_cmd_compute compute = command(kStream, 8); drm_asahi_cmd_render d = drawing();

    if (how == "draw-memory") {
        /* the first drawing of a program without memory at every point: it did not happen, and works later */
        open(p[0], kDraw); CHECK(!c.openQueue(p[0], &q[0]));
        int failed = 0;
        for (uint32_t room = 0; ; room += room < 40 || room > 140 ? 1 : 11) {
            m.limit = m.given + room; int e = c.render(q[0], &d, none, &job); m.limit = 1u << 30;
            if (!e) break;
            CHECK(e == kPDAGXNoMemory && !c.lost() && m.drawings == 0); failed++;
            if (failed % 8 == 0) { CHECK(!c.closeQueue(q[0]) && !c.closeProgram(p[0])); open(p[0], kDraw); CHECK(!c.openQueue(p[0], &q[0])); }
        }
        CHECK(failed > 40 && !finish(q[0], job) && m.drawings == 1);
        /* growing until there is no memory: the picture is not whole, and that is all */
        m.hungry = 1; m.limit = m.given + 20 * 8 + 5; CHECK(!c.render(q[0], &d, none, &job) && !finish(q[0], job) && m.grown == 1 && m.heaps[4].blocks > 25 && m.heaps[4].blocks < 33);
        m.limit = m.given; m.hungry = 1; CHECK(!c.render(q[0], &d, none, &job) && !finish(q[0], job) && m.refusedGrowth == 1 && m.overflows == 1 && !c.lost()); m.limit = 1u << 30;
        CHECK(!c.render(q[0], &d, none, &job) && !finish(q[0], job) && !c.closeQueue(q[0]) && !c.closeProgram(p[0]));
        printf("  %d places without memory\n", failed); return;
    }
    if (how == "draw-fault") {
        open(p[0], kDraw); CHECK(!c.openQueue(p[0], &q[0])); m.fault = true;
        CHECK(!c.render(q[0], &d, none, &job) && finish(q[0], job) == kPDAGXLost && c.lost() && c.render(q[0], &d, none, &job) == kPDAGXLost); return;
    }
    if (how == "draw") {
        uint32_t left = 0;
        for (int i = 0; i < 4; i++) { gText.clear(); CHECK(!g.a.test(&g.services, q0.data(), 1) && m.drawings == 2u + i * 2 && m.waits == 3u + i * 3); if (i) CHECK(m.given == left); left = m.given; }
        printf("%s", gText.c_str());
        CHECK(m.heaps.size() == 1 && m.busy.empty());
        for (int i = 0; i < 2; i++) open(p[i], kDraw);
        for (int i = 0; i < 3; i++) CHECK(!c.openQueue(p[i / 2], &q[i]));
        /* what makes no sense, or does not fit */
        auto bad = [&](drm_asahi_cmd_render x, int want, uint64_t a = 0, uint64_t b = 0) { const uint64_t after[2] = { a, b }; const int sent = m.sent; CHECK(c.render(q[0], &x, after, &job) == want && !c.lost() && m.sent == sent); };
        bad(drawing(0), kPDAGXInvalid); bad(drawing(64, 20000), kPDAGXInvalid); bad(drawing(64, 64, 0), kPDAGXInvalid); bad(drawing(64, 64, 1, 3), kPDAGXInvalid); bad(drawing(64, 64, 1, 4), kPDAGXInvalid); bad(drawing(64, 64, 1, 1, 8), kPDAGXInvalid);
        bad(drawing(4096, 4096, 2048), kPDAGXNoMemory); bad(d, kPDAGXInvalid, 1); bad(d, kPDAGXInvalid, 0, 1);
        drm_asahi_cmd_render far = d; far.vdm_ctrl_stream_base = 0x10000; bad(far, kPDAGXInvalid); far.vdm_ctrl_stream_base = 0x1100000000; bad(far, kPDAGXInvalid);
        for (uint64_t at : { 0x1000060000ull, 0x1003ffc000ull, 0x1000240000ull }) CHECK(c.map(p[0], at, mine, 0x4000, true) == kPDAGXInvalid);
        CHECK(!c.map(p[0], 0x100005c000, mine, 0x4000, true) && !c.map(p[0], 0x1004000000, mine, 0x4000, true) && c.openProgram(0x1000000000, &extra) == kPDAGXInvalid);
        CHECK(!c.unmap(p[0], 0x100005c000, 0x4000) && !c.unmap(p[0], 0x1004000000, 0x4000));
        /* all sizes on one queue, more often than there are scenes. A big one after a small one in the same memory and back */
        const drm_asahi_cmd_render sizes[] = { drawing(), drawing(2560, 1664), drawing(16384, 16384), drawing(1024, 1024, 6), drawing(1920, 1080, 1, 4, 16), drawing(1, 1), drawing(5120, 2880, 1, 2, 16) };
        for (int n = 0; n < 40; n++) CHECK(!c.render(q[0], &sizes[n % 7], none, &job) && !finish(q[0], job));
        for (int n = 0; n < 300; n++) { CHECK(!c.render(q[n % 3], &d, none, &job)); if (n % 3 == 2) for (int i = 0; i < 3; i++) CHECK(!finish(q[i], i ? n / 3 + 1 : n / 3 + 41)); }
        /* a heap that grows in the middle, three times, then as far as it goes; the next program with it has all of it */
        for (int i = 0; i < 3; i++) { m.hungry = 1; CHECK(!c.render(q[2], &d, none, &job) && !finish(q[2], job)); }
        CHECK(m.grown == 3 && m.heaps[5].blocks == 297 && m.heaps[4].blocks == 11);
        CHECK(!c.closeQueue(q[2]) && !c.closeProgram(p[1]));
        const uint32_t closed = m.given; open(p[1], kDraw); CHECK(p[1] == 6 && !c.openQueue(p[1], &q[2]) && m.given < closed + 4000 && !c.render(q[2], &d, none, &job) && !finish(q[2], job) && m.heaps.size() == 2);
        CHECK(!c.closeQueue(q[2]) && !c.closeProgram(p[1])); open(p[1], kDraw - 0x400000); CHECK(!c.openQueue(p[1], &q[2]) && c.render(q[2], &d, none, &job) == kPDAGXInvalid && !c.closeQueue(q[2]) && !c.closeProgram(p[1]));
        open(p[1], 0x30000000000); CHECK(!c.openQueue(p[1], &q[2]) && c.render(q[2], &d, none, &job) == kPDAGXInvalid && !c.compute(q[2], &compute, nullptr, 0, none, &job) && !finish(q[2], job));
        for (uint32_t i : q) CHECK(!c.closeQueue(i));
        CHECK(!c.closeProgram(p[0]) && !c.closeProgram(p[1]) && m.busy.empty() && m.attached.empty());
        printf("  %u drawings\n", m.drawings); return;
    }
    /* draw-order: any mix, in which each job may name an earlier one of both kinds */
    m.lazy = true; m.seed = (uint32_t)atoi(how.c_str() + 10) * 77 + 1;
    for (int i = 0; i < 2; i++) open(p[i], kDraw);
    for (int i = 0; i < 3; i++) CHECK(!c.openQueue(p[i / 2], &q[i]));
    struct Job { uint32_t queue, drawing, first, last; uint64_t after[2]; };
    std::vector<Job> all; std::vector<size_t> by[3]; uint32_t lane[3][3] = {}, full = 0, seed = m.seed; auto rnd = [&](uint32_t n) { seed = seed * 1103515245 + 12345; return (seed >> 16) % n; };
    while (all.size() < 700) {
        const uint32_t i = rnd(3); Job j = { i, rnd(2), 0, 0, {} }; std::vector<size_t> &mine_ = by[i];
        for (int k = 0; k < 2; k++) if (!mine_.empty() && rnd(2)) { size_t n = mine_.size() - 1 - rnd(mine_.size() < 6 ? (uint32_t)mine_.size() : 6); if (all[mine_[n]].drawing == !k) j.after[k] = n + 1; }
        drm_asahi_cmd_render x = rnd(4) ? d : drawing(1280, 720);
        if (rnd(40) == 0 && !m.hungry && m.grown < 4 && m.drawings > 20) m.hungry = 1;
        int e = j.drawing ? c.render(q[i], &x, j.after, &job) : c.compute(q[i], &compute, nullptr, 0, j.after, &job);
        if (e == kPDAGXNotYet) { full++; m.work(); CHECK(c.finished(q[i], 0) == 0); for (int k = 0; k < 3; k++) if (!by[k].empty()) { int f = c.finished(q[k], by[k].size()); CHECK(f == 0 || f == kPDAGXNotYet); } continue; }
        CHECK(!e && job == mine_.size() + 1);
        j.first = 0x100 * ++lane[i][j.drawing ? 0 : 2]; j.last = j.drawing ? 0x100 * ++lane[i][1] : j.first;
        mine_.push_back(all.size()); all.push_back(j);
        for (uint32_t k = rnd(5); k; k--) m.work();
    }
    for (int i = 0; i < 3; i++) CHECK(!finish(q[i], by[i].size()) && !c.closeQueue(q[i]));
    uint32_t named = 0;
    for (const Job &j : all) for (uint64_t a : j.after) if (a) {
        const Job &before = all[by[j.queue][a - 1]]; const uint32_t event = 32 + j.queue * 3; named++;
        CHECK(m.ran_.at({ event + (j.drawing ? 0 : 2), j.first }) > m.ran_.at({ event + (before.drawing ? 1 : 2), before.last }));
    }
    for (int i = 0; i < 2; i++) CHECK(!c.closeProgram(p[i]));
    CHECK(named > 200 && full > 0 && m.grown > 0 && m.busy.empty() && m.attached.empty() && !m.cache.size());
    printf("  %zu jobs, %u of them drawings, %u waited for others, %u times full, heaps grew %u times\n", all.size(), m.drawings, named, full, m.grown);
}

/* ---- Mesa's side: src/Kernel/Extensions/PDDRMasahi over all of the above ---- */
static Model *gRam;
static uint32_t gRuns;
struct Run { std::vector<uint8_t> shadow; uint64_t phys; };
static std::map<void *, Run> gBuffers;
extern "C" void *pdos_malloc_contig(size_t size, size_t align, uint64_t, uint64_t *phys)
{
    static uint64_t next = 0x10800000000;
    CHECK(size % 0x4000 == 0 && align == 0x4000);
    if (size > 0x4000u << gRuns++ % 4) return nullptr;      /* memory in pieces of 1, 2, 4 and 8 pages */
    static bool none = false;                               /* until it gives up at a single page */
    if (none || (fake_fail > 0 && --fake_fail == 0)) { none = size > 0x4000; return nullptr; }
    fake_live++;
    Run r = { std::vector<uint8_t>(size, 0xa5), next }; next += size + 0x4000;
    for (uint64_t o = 0; o < size; o += 0x4000) gRam->ram[r.phys + o].assign(2048, 0xdeaddeaddeaddead);
    void *va = r.shadow.data(); *phys = r.phys;
    gBuffers[va] = std::move(r); return va;
}
extern "C" void pdos_free_contig(void *va, size_t size)
{
    Run &r = gBuffers.at(va); CHECK(size == r.shadow.size()); fake_live--;
    for (uint64_t o = 0; o < size; o += 0x4000) { gRam->ram.erase(r.phys + o); gRam->last[(r.phys + o) >> 14 & 63] = nullptr; }
    gBuffers.erase(va);
}
/* what the driver wrote through its own view, which it must have done to all of it */
static void settle(void) { for (auto &b : gBuffers) { for (uint8_t x : b.second.shadow) CHECK(x == 0); for (uint64_t o = 0; o < b.second.shadow.size(); o += 0x4000) if (gRam->ram[b.second.phys + o][0] == 0xdeaddeaddeaddead) gRam->ram[b.second.phys + o].assign(2048, 0); } }

struct Mesa {
    PDAGXClient &c; void *file;
    struct Buffer { uint32_t handle; std::vector<uint32_t> page; };

    template <class T> int call(unsigned long command, T &data) { return fake_ioctl(file, command, &data); }
    int buffer(uint64_t size, Buffer &b, uint32_t flags = 0, uint32_t vm = 0)
    {
        drm_asahi_gem_create create = {}; create.size = size; create.flags = flags; create.vm_id = vm;
        if (int e = call(DRM_IOCTL_ASAHI_GEM_CREATE, create)) return e;
        settle();
        b.handle = create.handle; b.page.assign((size + 0x3fff) / 0x4000, 0);
        drm_asahi_gem_mmap_offset where = {}; where.handle = b.handle; void (*release)(void *); void *arg; unsigned wimg;
        CHECK(!call(DRM_IOCTL_ASAHI_GEM_MMAP_OFFSET, where));
        CHECK(!fake_mmap(file, where.offset, b.page.size() * 0x4000, b.page.data(), &wimg, &release, &arg) && wimg == (flags & DRM_ASAHI_GEM_WRITEBACK ? 2 : 6));
        CHECK(fake_mmap(file, where.offset + 0x1000, 0x4000, b.page.data(), &wimg, &release, &arg) == -EINVAL && fake_mmap(file, where.offset, b.page.size() * 0x4000 + 0x4000, b.page.data(), &wimg, &release, &arg) != 0);
        release(arg); return 0;
    }
    void put(const Buffer &b, uint64_t at, uint32_t v) { uint64_t &w = gRam->at((uint64_t)b.page[at >> 14] << 14 | (at & 0x3ff8)); int sh = (at & 4) * 8; w = (w & ~(0xffffffffull << sh)) | (uint64_t)v << sh; }
    int vm(uint32_t &id, uint64_t kernel = 0x30000004000, uint64_t size = 0x50400000) { drm_asahi_vm_create v = {}; v.kernel_start = kernel; v.kernel_end = kernel + size; int e = call(DRM_IOCTL_ASAHI_VM_CREATE, v); id = v.vm_id; return e; }
    int drop(uint32_t id) { drm_asahi_vm_destroy v = { id, 0 }; return call(DRM_IOCTL_ASAHI_VM_DESTROY, v); }
    int bind(uint32_t vm, uint64_t at, uint64_t size, uint32_t handle, uint64_t offset, uint32_t flags)
    {
        struct { drm_asahi_gem_bind_op op; uint64_t more; } two[2] = {}; two[1].op.flags = 1; two[1].op.addr = 0x4000; two[1].op.range = 0x4000;
        two[0].op.flags = flags; two[0].op.handle = handle; two[0].op.offset = offset; two[0].op.range = size; two[0].op.addr = at;
        drm_asahi_vm_bind b = {}; b.vm_id = vm; b.num_binds = 2; b.stride = sizeof(two[0]); b.userptr = (uintptr_t)two;
        return call(DRM_IOCTL_ASAHI_VM_BIND, b);
    }
    int queue(uint32_t vm, uint32_t &id, uint64_t base = 1ull << 40, uint32_t priority = 1) { drm_asahi_queue_create q = {}; q.vm_id = vm; q.priority = priority; q.usc_exec_base = base; int e = call(DRM_IOCTL_ASAHI_QUEUE_CREATE, q); id = q.queue_id; return e; }
    int close(uint32_t id) { drm_asahi_queue_destroy q = { id, 0 }; return call(DRM_IOCTL_ASAHI_QUEUE_DESTROY, q); }
    int submit(uint32_t queue, const std::vector<uint8_t> &c, const std::vector<drm_asahi_sync> &s = {}, uint32_t in = 0)
    {
        drm_asahi_submit m = {}; m.queue_id = queue; m.cmdbuf = (uintptr_t)c.data(); m.cmdbuf_size = (uint32_t)c.size(); m.syncs = (uintptr_t)s.data(); m.in_sync_count = in; m.out_sync_count = (uint32_t)s.size() - in;
        return call(DRM_IOCTL_ASAHI_SUBMIT, m);
    }
};
static void add(std::vector<uint8_t> &c, uint16_t type, const void *p, size_t size, uint16_t barrier = 0xffff)
{
    drm_asahi_cmd_header h = { type, (uint16_t)size, 0xffff, barrier };
    c.insert(c.end(), (uint8_t *)&h, (uint8_t *)(&h + 1)); c.insert(c.end(), (const uint8_t *)p, (const uint8_t *)p + size);
}

static PDAGXGPU table(PDAGXClient &c)
{
    #define C ((PDAGXClient *)x)
    PDAGXGPU g = { kPDAGXGPUVersion, &c,
        [](void *x, PDAGXDescription *d) { C->describe(d); },
        [](void *x, uint64_t k, uint32_t *p) { if (fake_fail > 0 && --fake_fail == 0) return (int)kPDAGXNoMemory; return C->openProgram(k, p); },
        [](void *x, uint32_t p) { int r = C->closeProgram(p); CHECK(!r || C->lost()); },
        [](void *x, uint32_t p, uint64_t a, uint64_t f, uint64_t s, int w) { if (fake_fail > 0 && --fake_fail == 0) return (int)kPDAGXNoMemory; return C->map(p, a, f, s, w != 0); },
        [](void *x, uint32_t p, uint64_t a, uint64_t s) { return C->unmap(p, a, s); },
        [](void *x, uint32_t p, uint32_t *q) { if (fake_fail > 0 && --fake_fail == 0) return (int)kPDAGXNoMemory; return C->openQueue(p, q); },
        [](void *x, uint32_t q) { int r = C->closeQueue(q); for (int i = 0; r == kPDAGXNotYet && i < 100; i++) r = C->closeQueue(q); CHECK(!r || C->lost()); },
        [](void *x, uint32_t q, const void *m, const void *a, uint32_t n, const uint64_t *after, uint64_t *j) { return C->compute(q, m, a, n, after, j); },
        [](void *x, uint32_t q, const void *m, const uint64_t *after, uint64_t *j) { return C->render(q, m, after, j); },
        [](void *x, uint32_t q, uint64_t j, uint32_t) { int r = kPDAGXNotYet; for (int i = 0; r == kPDAGXNotYet && i < 10000; i++) { r = C->finished(q, j); if (gModel->lazy) gModel->work(); } return r; },
        [](void *x, uint32_t q, uint64_t j, uint64_t *t) { return C->times(q, j, t); } };
    #undef C
    return g;
}

/* a small program: a stream in one buffer that jumps to another. Returns the first error, with everything still open */
static int little(Mesa &a, uint32_t &q)
{
    uint32_t vm; Mesa::Buffer one, two; int e;
    if ((e = a.vm(vm)) || (e = a.buffer(0x4000, one)) || (e = a.buffer(0x30000, two, DRM_ASAHI_GEM_VM_PRIVATE | DRM_ASAHI_GEM_WRITEBACK, vm))) return e;
    if ((e = a.bind(vm, 0x10000, 0x4000, one.handle, 0, 2)) || (e = a.bind(vm, 0x100000, 0x20000, two.handle, 0x8000, 6)) || (e = a.queue(vm, q))) return e;
    /* in the last page of the piece that is bound */
    a.put(one, 0x40, 0x20000000); a.put(one, 0x44, 0x11c000); a.put(two, 0x24000, 0x40000000);
    drm_asahi_cmd_compute c = command(0x10040, 0); c.cdm_ctrl_stream_end = 0x11c008;
    std::vector<uint8_t> commands; add(commands, DRM_ASAHI_CMD_COMPUTE, &c, sizeof(c), 0);
    uint32_t done = fake_syncobj(a.file, 0);
    if ((e = a.submit(q, commands, { { 0, done, 0 } }))) { CHECK(fake_syncobj_value(a.file, done) == 0); return e; }
    CHECK(fake_syncobj_value(a.file, done) == 1);
    return 0;
}

/* the times of jobs, as Mesa's query pools ask for them */
static void stamps(Mesa &b, Model &m, uint32_t q, drm_asahi_cmd_render draw, drm_asahi_cmd_compute compute)
{
    const uint64_t big = 0x240000, base = 0x204000;     /* past the first piece the memory is made of */
    Mesa::Buffer pool, other; CHECK(!b.buffer(big, pool) && !b.buffer(0x4000, other));
    auto bind = [&](uint32_t handle, uint64_t offset, uint64_t range, uint32_t *id, uint32_t flags = 1, uint32_t op = 0) { drm_asahi_gem_bind_object o = {}; o.op = op; o.flags = flags; o.handle = handle; o.offset = offset; o.range = range; int e = b.call(DRM_IOCTL_ASAHI_GEM_BIND_OBJECT, o); if (id) *id = o.object_handle; return e; };
    auto unbind = [&](uint32_t id) { drm_asahi_gem_bind_object o = {}; o.op = 1; o.object_handle = id; return b.call(DRM_IOCTL_ASAHI_GEM_BIND_OBJECT, o); };
    /* the kernel's side of the buffer, which here is apart from the GPU's */
    auto word = [&](uint64_t at) { const uint64_t phys = (uint64_t)pool.page[at >> 14] << 14 | (at & 0x3ff8); for (auto &x : gBuffers) if (phys - x.second.phys < x.second.shadow.size()) { uint64_t v; memcpy(&v, &x.second.shadow[phys - x.second.phys], 8); return v; } CHECK(!"nowhere"); return 0ull; };
    auto ns = [](uint64_t t) { return t * 125 / 3; };
    auto now = [&] { drm_asahi_get_time t = {}; CHECK(!b.call(DRM_IOCTL_ASAHI_GET_TIME, t)); return t.gpu_timestamp; };
    uint32_t id, second;
    CHECK(bind(pool.handle, 0, 0, 0) == -EINVAL && bind(pool.handle, 4, 8, 0) == -EINVAL && bind(pool.handle, 0, 12, 0) == -EINVAL && bind(pool.handle, big, 8, 0) == -EINVAL && bind(pool.handle, 8, big, 0) == -EINVAL);
    CHECK(bind(pool.handle, 0, 8, 0, 0) == -EINVAL && bind(pool.handle, 0, 8, 0, 3) == -EINVAL && bind(pool.handle, 0, 8, 0, 1, 2) == -EINVAL && bind(999, 0, 8, 0) == -ENOENT && bind(pool.handle, ~7ull, 16, 0) == -EINVAL && unbind(1) == -ENOENT);
    CHECK(!bind(pool.handle, base, 0x100, &id) && id && !bind(other.handle, 0, 0x4000, &second) && second && second != id);
    auto command = [&](std::vector<uint8_t> &v, uint16_t type, const void *x, size_t n) { drm_asahi_cmd_header h = { type, (uint16_t)n, 0, 0 }; v.insert(v.end(), (uint8_t *)&h, (uint8_t *)(&h + 1)); v.insert(v.end(), (const uint8_t *)x, (const uint8_t *)x + n); };
    for (int round = 0; round < 40; round++) {
        m.lazy = round & 1; m.untimed = round >= 36;
        const uint64_t t = m.clock, before = now(); std::vector<uint8_t> v; drm_asahi_cmd_render d = draw; drm_asahi_cmd_compute c = compute;
        d.ts_vtx.start = { id, 0 }; d.ts_vtx.end = { id, 8 }; d.ts_frag.start = { id, 0x10 }; d.ts_frag.end = { id, 0xf8 };
        command(v, DRM_ASAHI_CMD_RENDER, &d, sizeof(d)); command(v, DRM_ASAHI_CMD_COMPUTE, &compute, sizeof(c)); c.ts.end = { id, 0x20 }; command(v, DRM_ASAHI_CMD_COMPUTE, &c, sizeof(c));
        CHECK(!b.submit(q, v));
        const uint64_t got[5] = { word(base), word(base + 8), word(base + 0x10), word(base + 0xf8), word(base + 0x20) };
        if (m.untimed) { for (uint64_t g : got) CHECK(g >= before && g <= now()); continue; }
        CHECK(got[0] == ns(t + 7) && got[1] == ns(t + 12) && got[2] == ns(t + 19) && got[3] == ns(t + 24) && got[4] == ns(t + 48));
        CHECK(!word(base + 0x18) && !word(base + 0x28) && !word(base + 0x100) && !word(base - 8) && !word(base - 0x4000));
    }
    m.lazy = m.untimed = false;
    auto no = [&](drm_asahi_timestamp s, int e) { drm_asahi_cmd_compute c = compute; c.ts.start = s; std::vector<uint8_t> v; command(v, DRM_ASAHI_CMD_COMPUTE, &c, sizeof(c)); const uint32_t ran = m.jobs; CHECK(b.submit(q, v) == e && m.jobs == ran + !e); };
    no({ id, 0x100 }, -EINVAL); no({ id, 4 }, -EINVAL); no({ id, 0xfffffff8 }, -EINVAL); no({ 0, 8 }, -EINVAL); no({ id + 7, 0 }, -ENOENT); no({ second, 0x3ff8 }, 0);
    /* the buffer lives as long as its number */
    CHECK(!fake_gem_close(b.file, pool.handle));
    CHECK(!unbind(second) && unbind(second) == -ENOENT); no({ second, 0 }, -ENOENT); no({ id, 0 }, 0);
    for (auto &x : gBuffers) std::fill(x.second.shadow.begin(), x.second.shadow.end(), 0);
    /* and the first is still there when the file closes */
}

/* the display's memory as a buffer: never cleared, never freed, and there for as long as something is bound to it */
static void screen(Mesa &a, uint32_t vm)
{
    drm_pd_asahi_screen s = {}; const long live = fake_live; void (*release)(void *); void *arg; unsigned wimg;
    fake_screen = { -EPERM, 0x10e00000000, 2560, 1664, 10240, 1 }; CHECK(a.call(DRM_IOCTL_PD_ASAHI_SCREEN, s) == -EPERM);
    fake_screen.error = 0;
    fake_screen.phys += 0x1000; CHECK(a.call(DRM_IOCTL_PD_ASAHI_SCREEN, s) == -ENODEV); fake_screen.phys -= 0x1000;
    fake_screen.height = 1663; CHECK(a.call(DRM_IOCTL_PD_ASAHI_SCREEN, s) == -ENODEV); fake_screen.height = 1664;
    fake_screen.pitch = 8192; CHECK(a.call(DRM_IOCTL_PD_ASAHI_SCREEN, s) == -ENODEV); fake_screen.pitch = 10240;
    for (int k = 1; ; k++) { fake_fail = k; int e = a.call(DRM_IOCTL_PD_ASAHI_SCREEN, s); bool all = fake_fail > 0; fake_fail = 0; if (all) { CHECK(!e && k > 3); break; } CHECK(e == -ENOMEM && fake_live == live); }
    CHECK(s.handle && s.width == 2560 && s.height == 1664 && s.pitch == 10240 && s.fourcc == 0x30335258);
    drm_asahi_gem_mmap_offset where = {}; where.handle = s.handle; std::vector<uint32_t> page(1040);
    CHECK(!a.call(DRM_IOCTL_ASAHI_GEM_MMAP_OFFSET, where) && !fake_mmap(a.file, where.offset, 1040 * 0x4000, page.data(), &wimg, &release, &arg) && wimg == 6);
    release(arg);
    for (uint32_t i = 0; i < 1040; i++) CHECK(page[i] == (0x10e00000000 >> 14) + i);
    CHECK(a.bind(vm, 0x40000000, 1041 * 0x4000, s.handle, 0, 6) == -EINVAL && !a.bind(vm, 0x40000000, 1040 * 0x4000, s.handle, 0, 6));
    CHECK(!fake_gem_close(a.file, s.handle) && fake_live > live && !a.bind(vm, 0x40000000, 1040 * 0x4000, 0, 0, 1));
    fake_screen.deep = 0; CHECK(!a.call(DRM_IOCTL_PD_ASAHI_SCREEN, s) && s.fourcc == 0x34325258 && !fake_gem_close(a.file, s.handle));
}

static void mesa(Model &m, const std::string &how)
{
    Rig g(m); CHECK(g.start(m) == 0);
    std::vector<uint64_t> space(sizeof(PDAGXClient) / 8 + 1);
    PDAGXClient &c = *new (space.data()) PDAGXClient; CHECK(c.open(&g.r, &g.a, &g.services));
    static PDAGXGPU gpu; gpu = table(c); gRam = &m;
    CHECK(fake_probe(nullptr) == -ENODEV && fake_probe(&gpu) == 0);
    uint32_t q[2], vm[2], id;
    if (how == "mesa-lost") {
        Mesa a = { c, fake_open() }; CHECK(!little(a, q[0]));
        m.fault = true; Mesa b = { c, fake_open() }; CHECK(little(b, q[1]) == -EIO && c.lost());
        std::vector<uint8_t> again; drm_asahi_cmd_compute cmd = command(0x10040, 8); add(again, 1, &cmd, sizeof(cmd)); CHECK(a.submit(q[0], again) == -EIO && a.vm(id) == -EIO);
        fake_close(a.file); fake_close(b.file); CHECK(fake_live == 0); return;
    }
    if (how == "mesa-memory") {
        /* every allocation fails once: nothing is lost, and the next one works */
        int k = 1;
        for (; ; k++) {
            Mesa a = { c, fake_open() }; fake_fail = k; int e = little(a, q[0]); bool all = fake_fail > 0; fake_fail = 0;
            CHECK(all ? !e : (e == -ENOMEM));
            fake_close(a.file); CHECK(fake_live == 0 && gBuffers.empty() && !c.lost());
            if (all) break;
        }
        CHECK(k > 20); printf("  %d places without memory\n", k - 1); return;
    }
    Mesa a = { c, fake_open() }, b = { c, fake_open() };
    drm_asahi_params_global p; memset(&p, 0x11, sizeof(p));
    drm_asahi_get_params ask = { 0, 0, (uintptr_t)&p, 12 };
    CHECK(!a.call(DRM_IOCTL_ASAHI_GET_PARAMS, ask) && p.features == (1ull | 1ull << 30) && p.gpu_generation == 16 && p.gpu_variant == 0x11111111);
    ask.size = 100000; CHECK(!a.call(DRM_IOCTL_ASAHI_GET_PARAMS, ask) && p.gpu_variant == 'G' && p.chip_id == 0x8132 && p.core_masks[0] == 0x3ff && p.vm_end == 0x3ffffff8000 && p.max_frequency_khz == 1418000);
    ask.pointer = 0; CHECK(a.call(DRM_IOCTL_ASAHI_GET_PARAMS, ask) == -EFAULT); ask.param_group = 1; CHECK(a.call(DRM_IOCTL_ASAHI_GET_PARAMS, ask) == -EINVAL);
    drm_asahi_get_time t1 = {}, t2 = {}; CHECK(!a.call(DRM_IOCTL_ASAHI_GET_TIME, t1)); usleep(20000); CHECK(!a.call(DRM_IOCTL_ASAHI_GET_TIME, t2) && t2.gpu_timestamp - t1.gpu_timestamp > 19000000 && t2.gpu_timestamp - t1.gpu_timestamp < 2000000000);

    /* two programs, one after the other and at the same addresses */
    CHECK(!little(a, q[0]) && !little(b, q[1]) && m.jobs == 2);
    /* what makes no sense */
    CHECK(a.vm(id, 0x30000004000, 0x50000000) == -EINVAL && a.vm(id, 0x30000001000) == -EINVAL && a.vm(id, p.vm_end - 0x50000000) == -EINVAL && a.vm(id, 0x7000000000) == -EINVAL && a.vm(id, 0) == -EINVAL && a.vm(id, 0x30000000000, -0x10000000000ull) == -EINVAL);
    CHECK(!a.vm(vm[0], p.vm_end - p.vm_kernel_min_size) && !a.vm(vm[1]) && vm[0] != vm[1] && a.drop(77) == -ENOENT);
    CHECK(a.queue(vm[0], id, 0x100000000) == -EINVAL && a.queue(77, id) == -ENOENT && a.queue(vm[0], id, 1ull << 40, 3) == -EPERM && a.queue(vm[0], id, 1ull << 40, 4) == -EINVAL && a.close(77) == -ENOENT);
    Mesa::Buffer big, mine, none; CHECK(!a.buffer(0x100000 - 5, big) && !a.buffer(0x20000, mine, DRM_ASAHI_GEM_VM_PRIVATE, vm[0]) && a.buffer(0, none) == -EINVAL && a.buffer(1ull << 40, none) == -EINVAL && a.buffer(1, none, 4) == -EINVAL && a.buffer(1, none, 2, 77) == -ENOENT && a.buffer(1, none, 0, vm[0]) == -EINVAL);
    CHECK(big.page.size() == 64 && b.bind(1, 0x4000000, 0x4000, 200, 0, 2) == -ENOENT);
    for (uint64_t bad : { 0ull, 0x3fffull, 0x30000004000ull, 0x30050400000ull, 0x7000000000ull, 0x76ffffc000ull, 0x3ffffff8000ull, ~0x3fffull }) CHECK(a.bind(vm[1], bad, 0x4000, big.handle, 0, 2) == -EINVAL && a.bind(vm[1], bad, 0x4000, 0, 0, 1) == -EINVAL);
    for (uint32_t flags : { 0u, 3u, 8u, 16u, 18u }) CHECK(a.bind(vm[1], 0x4000000, 0x4000, big.handle, 0, flags) == -EINVAL);
    CHECK(a.bind(vm[1], 0x4000000, 0x104000, big.handle, 0, 2) == -EINVAL && a.bind(vm[1], 0x4000000, 0x4000, big.handle, 0x100000, 2) == -EINVAL && a.bind(vm[1], 0x4000000, 0x8000, big.handle, ~0x3fffull, 2) == -EINVAL && a.bind(vm[1], 0x4000000, 0, big.handle, 0, 2) == -EINVAL && a.bind(vm[1], 0x4000000, 0x4000, mine.handle, 0, 2) == -EINVAL && a.bind(vm[1], 0x4000000, 0x4000, big.handle, 5, 2) == -EINVAL);

    screen(a, vm[1]);

    /* binds over binds, against a plain list of what each page should be. vm[0] is a program of its own */
    const PDAGXSpace::Space where = (PDAGXSpace::Space)(PDAGXSpace::kProgram0 + 2); const uint64_t base = 0x200000000;
    std::vector<uint64_t> want(96, 0); uint32_t seed = 7; auto rnd = [&](uint32_t n) { seed = seed * 1103515245 + 12345; return (seed >> 16) % n; };
    for (int n = 0; n < 3000; n++) {
        uint32_t at = rnd(96), size = 1 + rnd(n % 3 ? 8 : 40), kind = rnd(4); if (at + size > 96) size = 96 - at;
        const Mesa::Buffer &from = rnd(2) ? big : mine; bool w = rnd(2);
        if (kind == 0) { CHECK(!a.bind(vm[0], base + at * 0x4000, size * 0x4000, 0, 0, 1)); for (uint32_t i = 0; i < size; i++) want[at + i] = 0; }
        else {
            bool single = kind == 1; uint32_t pages = (uint32_t)from.page.size(); if (!single && size > pages) size = pages;
            uint32_t offset = rnd(single ? pages : pages - size + 1);
            for (int twice = 0; twice < 2; twice++) CHECK(!a.bind(vm[0], base + at * 0x4000, size * 0x4000, from.handle, offset * 0x4000, 2 | w * 4 | single * 8));
            for (uint32_t i = 0; i < size; i++) want[at + i] = (uint64_t)from.page[offset + (single ? 0 : i)] << 14 | w;
        }
        for (uint32_t i = 0; i < 96; i++) { uint64_t f = 0; bool there = g.s.translate(where, base + i * 0x4000, &f); CHECK(there == (want[i] != 0)); if (there) CHECK(f == (want[i] & ~1ull) && (m.gpuEntry(where - 1, base + i * 0x4000) >> 54 & 1) == (want[i] & 1)); }
    }
    /* a split when the list of pieces is as long as it can be, whatever that is */
    for (uint32_t n = 1; n < 60; n++) {
        uint32_t v; CHECK(!a.vm(v));
        for (uint32_t i = 1; i < n; i++) CHECK(!a.bind(v, base + i * 0x10000, 0x4000, big.handle, 0, 2));
        CHECK(!a.bind(v, base, 0xc000, big.handle, 0, 2) && !a.bind(v, base + 0x4000, 0x4000, big.handle, 0, 6) && !a.drop(v));
    }
    /* a buffer lives while it is bound, and no longer */
    size_t before = gBuffers.size(); CHECK(!a.bind(vm[0], base, 96 * 0x4000, 0, 0, 1) && !a.bind(vm[0], base, 0x20000, mine.handle, 0, 6));
    CHECK(!fake_gem_close(a.file, mine.handle) && gBuffers.size() == before && !a.bind(vm[0], base, 0x1c000, 0, 0, 1) && gBuffers.size() == before && !a.bind(vm[0], base, 0x20000, 0, 0, 1) && gBuffers.size() < before);

    /* submits: several commands, attachments, a short command, all kinds of syncs */
    drm_asahi_cmd_compute good = command(0x10040, 0); good.cdm_ctrl_stream_end = 0x11c008; drm_asahi_attachment at[17] = {}; at[0].pointer = 0x10000; at[0].size = 0x4000;
    std::vector<uint8_t> many; add(many, DRM_ASAHI_SET_COMPUTE_ATTACHMENTS, at, sizeof(at[0]) * 16); add(many, DRM_ASAHI_SET_VERTEX_ATTACHMENTS, at, sizeof(at[0]));
    for (int i = 0; i < 64; i++) add(many, DRM_ASAHI_CMD_COMPUTE, &good, i % 2 ? sizeof(good) : 24, i % 3 ? 0xffff : i);
    uint32_t ready = fake_syncobj(a.file, 1), empty = fake_syncobj(a.file, 0), line = fake_syncobj(a.file, 0), plain = fake_syncobj(a.file, 0), jobs = m.jobs;
    CHECK(!a.submit(q[0], many, { { 0, ready, 0 }, { 1, line, 5 }, { 0, plain, 0 } }, 1) && m.jobs == jobs + 64 && fake_syncobj_value(a.file, line) == 5 && fake_syncobj_value(a.file, plain) == 1);
    CHECK(!a.submit(q[0], many, { { 1, line, 5 }, { 1, line, 3 }, { 1, line, 9 } }, 2) && fake_syncobj_value(a.file, line) == 9); jobs = m.jobs;
    CHECK(a.submit(q[0], many, { { 0, empty, 0 }, { 1, line, 12 } }, 1) == -EINVAL && a.submit(q[0], many, { { 1, line, 20 }, { 1, line, 21 } }, 1) == -EINVAL && a.submit(q[0], many, { { 0, 99, 0 } }) == -ENOENT && a.submit(q[0], many, { { 0, plain, 4 } }) == -EINVAL && a.submit(q[0], many, { { 2, plain, 0 } }, 1) == -EINVAL && a.submit(q[1] + 5, many) == -ENOENT && fake_syncobj_value(a.file, line) == 9);
    auto refused = [&](uint16_t type, const void *x, size_t n, uint16_t barrier, int e) { std::vector<uint8_t> v; add(v, DRM_ASAHI_CMD_COMPUTE, &good, sizeof(good)); add(v, type, x, n, barrier); CHECK(a.submit(q[0], v, { { 1, line, 50 } }) == e); };
    uint8_t zero[512] = {}; drm_asahi_cmd_compute stamped = good; stamped.ts.end.handle = 1; drm_asahi_cmd_compute flagged = good; flagged.flags = 1; drm_asahi_attachment odd = {}; odd.flags = 1;
    refused(DRM_ASAHI_CMD_RENDER, zero, 300, 0, -EINVAL); refused(DRM_ASAHI_CMD_COMPUTE, &stamped, sizeof(good), 0, -ENOENT); refused(DRM_ASAHI_CMD_COMPUTE, &flagged, sizeof(good), 0, -EINVAL); refused(DRM_ASAHI_CMD_COMPUTE, &good, sizeof(good), 2, -EINVAL);
    { uint8_t longer[sizeof(good) + 40] = {}; memcpy(longer, &good, sizeof(good)); std::vector<uint8_t> v; add(v, DRM_ASAHI_CMD_COMPUTE, longer, sizeof(longer)); CHECK(!a.submit(q[0], v)); jobs = m.jobs; longer[sizeof(longer) - 1] = 1; refused(DRM_ASAHI_CMD_COMPUTE, longer, sizeof(longer), 0, -EINVAL); }
    flagged.flags = 2; refused(DRM_ASAHI_CMD_COMPUTE, &flagged, sizeof(good), 0, -EINVAL); refused(DRM_ASAHI_SET_COMPUTE_ATTACHMENTS, at, sizeof(at), 0xffff, -EINVAL); refused(DRM_ASAHI_SET_COMPUTE_ATTACHMENTS, at, 20, 0xffff, -EINVAL); refused(DRM_ASAHI_SET_COMPUTE_ATTACHMENTS, &odd, sizeof(odd), 0xffff, -EINVAL); refused(9, zero, 0, 0xffff, -EINVAL);
    for (size_t cut = 1; cut < 8 + sizeof(good); cut++) { std::vector<uint8_t> v; add(v, 1, &good, sizeof(good)); v.resize(v.size() - cut); CHECK(a.submit(q[0], v) == -EINVAL); }
    for (int n = 0; n < 5000; n++) { std::vector<uint8_t> v(1 + rnd(200)); for (auto &x : v) x = rnd(8) ? 0 : (uint8_t)rnd(256); v[0] = v[0] % 6; if (v[0] == 1 && v.size() > 1 && v[1] == 0) continue; CHECK(a.submit(q[0], v) != 0); }
    CHECK(m.jobs == jobs && fake_syncobj_value(a.file, line) == 9);
    std::vector<uint8_t> nothing; add(nothing, DRM_ASAHI_SET_COMPUTE_ATTACHMENTS, at, 0); CHECK(a.submit(q[0], nothing) == -EINVAL && a.submit(q[0], {}) == -EINVAL);
    /* the kernel range where Mesa has it, and both kinds of command in one submit */
    uint32_t wm, wq; Mesa::Buffer streams; const uint32_t drew = m.drawings;
    CHECK(!b.vm(wm, 0x1100000000 - p.vm_kernel_min_size, p.vm_kernel_min_size) && !b.buffer(0x4000, streams) && !b.bind(wm, kStream, 0x4000, streams.handle, 0, 2) && !b.queue(wm, wq));
    CHECK(b.bind(wm, 0x1000060000, 0x4000, streams.handle, 0, 2) == -EINVAL && !b.bind(wm, 0x1000000000, 0x4000, streams.handle, 0, 6) && b.bind(wm, 0x1000000000, 0x5000000, 0, 0, 1) == -EINVAL);
    b.put(streams, 0, 0x40000000); b.put(streams, 0x40, 0xc0000000);
    drm_asahi_cmd_render picture = drawing(2560, 1664); picture.flags = DRM_ASAHI_RENDER_PROCESS_EMPTY_TILES; drm_asahi_cmd_compute after = command(kStream, 8);
    auto both = [&](std::vector<uint8_t> &v, uint16_t type, const void *x, size_t n, uint16_t vdm, uint16_t cdm) { drm_asahi_cmd_header h = { type, (uint16_t)n, vdm, cdm }; v.insert(v.end(), (uint8_t *)&h, (uint8_t *)(&h + 1)); v.insert(v.end(), (const uint8_t *)x, (const uint8_t *)x + n); };
    std::vector<uint8_t> frame; add(frame, DRM_ASAHI_SET_FRAGMENT_ATTACHMENTS, at, sizeof(at[0]) * 2);
    for (uint16_t i = 0; i < 20; i++) { both(frame, DRM_ASAHI_CMD_RENDER, &picture, sizeof(picture), i, i); both(frame, DRM_ASAHI_CMD_COMPUTE, &after, sizeof(after), i + 1, 0xffff); }
    for (m.lazy = false; ; m.lazy = true) { CHECK(!b.submit(wq, frame)); if (m.lazy) break; }
    m.lazy = false; CHECK(m.drawings == drew + 40);
    auto no = [&](drm_asahi_cmd_render x, uint16_t vdm, uint16_t cdm, int e) { std::vector<uint8_t> v; both(v, DRM_ASAHI_CMD_RENDER, &x, sizeof(x), vdm, cdm); CHECK(b.submit(wq, v) == e); };
    no(picture, 1, 0, -EINVAL); no(picture, 0, 1, -EINVAL); no(drawing(0), 0, 0, -EINVAL); no(drawing(4096, 4096, 2048), 0, 0, -ENOMEM);
    for (uint32_t flag = 1; flag; flag <<= 1) { drm_asahi_cmd_render x = drawing(); x.flags = flag; no(x, 0, 0, flag == 2 || flag == 1 << 18 || flag == 1u << 30 ? 0 : -EINVAL); }
    { drm_asahi_cmd_render x = drawing(); x.ts_frag.end.handle = 1; no(x, 0, 0, -ENOENT); }
    stamps(b, m, wq, picture, after);
    CHECK(!b.close(wq) && !b.drop(wm)); jobs = m.jobs;

    /* an address space outlives its handle while a queue is in it. Then nothing is left of either program */
    CHECK(!a.drop(1) && a.drop(1) == -ENOENT && !a.submit(q[0], many) && !a.close(q[0]) && a.submit(q[0], many) == -ENOENT);
    std::vector<uint32_t> all; while (!b.vm(id)) all.push_back(id); CHECK(all.size() == 60 - 3);
    fake_close(a.file); fake_close(b.file);
    CHECK(fake_live == 0 && gBuffers.empty() && !c.lost() && m.attached.empty());
    Mesa z = { c, fake_open() }; CHECK(!little(z, q[0])); fake_close(z.file);
    printf("  %u jobs through Mesa's interface\n", m.jobs);
}

int main(int argc, char **argv)
{
    Model m;
    std::string want = argc > 1 ? argv[1] : "good";
    if (want == "good") {
        Rig rig(m);
        CHECK(rig.start(m) == 0 && m.live && m.ran && m.sent == 3);
        CHECK(m.load(kFw + 0x3f1c0, 4) == 2 && m.load(kFw + 0x3f3c0, 4) == 37);     /* every report and trace handed back */
        printf("%s", gText.c_str());
        printf("  %u pages, %u MB\n", m.given, m.given / 64);
        CHECK(m.given < 80 * 64);
        uint64_t bundle = kFw + 0xc04d8000, main = bundle + 0x1da40;
        /* the register windows: every row says where the page tables really lead */
        int rows = 0;
        std::set<uint64_t> pages;
        std::string raw; for (uint32_t i = 0; i < 0x3db4; i++) raw += (char)m.load(bundle + i, 1);
        for (size_t o = 0; o + 0x28 <= raw.size(); o += 4) {
            uint64_t phys, va; uint32_t size, stride;
            memcpy(&phys, &raw[o], 8); memcpy(&va, &raw[o + 8], 8); memcpy(&size, &raw[o + 16], 4); memcpy(&stride, &raw[o + 20], 4);
            if (va < 0xfffffc2180200000 || va >= 0xfffffc2181000000 || !phys) continue;
            rows++;
            for (uint32_t i = 0; i < size; i += 0x1000) {
                uint64_t e = m.entry(va + i), p = (e & kMask) | ((va + i) & 0x3fff);
                CHECK((e & 0x1f) == 7);         /* a page, as registers */
                CHECK(p == phys + i % stride + (uint64_t)(i / stride) * 0x2000000);
                pages.insert((va + i) >> 14);
            }
            CHECK(!m.entry(va + size - 1 + 0x4000) || pages.count((va + size - 1 + 0x4000) >> 14) == 0);
        }
        CHECK(rows == 19);
        /* the root and the main table lead somewhere */
        for (uint64_t t : { m.root + 0x0, main }) for (int i = 0; i < 0x40; i++) {
            uint64_t v = m.load(t + i * 8 + (0));
            if (v >> 40 == 0xfffffc) CHECK(m.entry(v) & 1 || v == kFw + 0xc0518000);
        }
        CHECK((uint32_t)m.firm(0xfffffc20000f8e28ull, 4) == 3);     /* soft faults, which Mesa is told of */
        for (int c = 0; c < 2; c++) CHECK((m.at(kTTB + c * 16) & 1) && (m.at(kTTB + c * 16 + 8) & 1) && m.at(kTTB + c * 16) >> 48 == (uint64_t)c);
        uint64_t low = m.at(kTTB + 16) & kMask;
        for (int i = 0; i < 20 * 512; i++) {
            uint64_t p = m.at((m.walk(low, 0x7000000000 + i * 8) & kMask) | (i * 8 & 0x3fff));
            CHECK(m.walk(low, p) & 1);
        }
        const uint32_t given = m.given;
        Memory q(rig.a.queueBytes / 8 + 1);
        gText.clear();
        for (int i = 0; i < 2; i++) CHECK(!rig.a.test(&rig.services, q.data(), 0) && m.jobs == 2u + i * 2 && m.launches == 1u + i);
        printf("%s", gText.c_str());
        printf("  %u MB more while they ran\n", (m.next - given) / 64);
        const uint32_t left = m.given;
        for (int i = 0; i < 2; i++) CHECK(!rig.a.test(&rig.services, q.data(), 0));
        CHECK(m.given == left);         /* only the firmware's own tables are new, and only once */
        m.jobs = 0;
        share(m, rig);
        /* out of memory at every point of opening: nothing stays behind */
        const uint32_t kept = m.given;
        int worked = 0;
        for (uint32_t extra = 0; extra < 2500; extra += extra < 40 || extra > 2300 ? 1 : 97) {
            const uint32_t space = PDAGXSpace::kProgram0;
            m.limit = kept + extra;
            if (!rig.a.openProgram(&rig.services, space, 0x5000000000)) {
                if (!rig.a.openQueue(&rig.services, q.data(), 0, space, 0x5000000000)) { worked++; CHECK(!rig.a.closeQueue(&rig.services, q.data())); }
                CHECK(!rig.a.closeProgram(&rig.services, space, 0x5000000000));
            } else CHECK(rig.s.release((PDAGXSpace::Space)space));
            CHECK(m.given == kept);
        }
        CHECK(worked > 0);
        m.limit = 1u << 30;
    } else if (want == "mute") { m.mute = true; CHECK(go(m) == 6 && m.sent == 1);
    } else if (want == "stuck") { m.stuck = true; CHECK(go(m) == 7 && m.sent == 1);
    } else if (want == "refused") { m.refused = true; CHECK(go(m) == 7 && m.sent == 2);
    } else if (want == "unread") { m.unread = true; CHECK(go(m) == 8 && m.sent == 2);
    } else if (want == "unfinished") { m.unfinished = true; CHECK(go(m) == 9 && gText.find("read 1, done 0") != std::string::npos && gText.find("report came") != std::string::npos);
    } else if (want == "wrong") { m.wrong = true; CHECK(go(m) == 9 && gText.find("unexpected report") != std::string::npos);
    } else if (want == "silent") { m.silent = true; CHECK(go(m) == 9 && gText.find("report missing") != std::string::npos);
    } else if (want == "fault") { m.fault = true; CHECK(go(m) == 9 && gText.find("Timeout") != std::string::npos);
    } else if (want == "job-fault" || want == "job-hang") {
        Rig rig(m); Memory q(rig.a.queueBytes / 8 + 1);
        CHECK(rig.start(m) == 0);
        (want == "job-fault" ? m.fault : m.hang) = true;
        CHECK(rig.a.test(&rig.services, q.data(), 0) == 50 && gText.find("an empty job did not finish") != std::string::npos);
        printf("%s", gText.substr(gText.find("ran its first command") + 22).c_str());
    } else if (want.compare(0, 6, "client") == 0) { client(m, want);
    } else if (want.compare(0, 4, "draw") == 0) { draw(m, want);
    } else if (want.compare(0, 4, "mesa") == 0) { mesa(m, want);
    } else if (want == "dead") { m.mute = m.dead = true; CHECK(go(m) == 6 && gText.find("crashed") != std::string::npos);
    } else { m.limit = (uint32_t)atoi(want.c_str()); int r = go(m); CHECK((r > 0 && r < 6) || r == -2); CHECK(m.sent == 0); }
    printf("%s: ok\n", want.c_str());
}
