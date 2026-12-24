// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
/*
 * PDAGXFake - for QEMU only: takes the place of PDAppleAGX and offers a GPU that says every job is done and draws
 * nothing. Everything from PDDRMasahi up to Mesa runs as on the Mac, and what PDAppleAGX would refuse is refused.
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <kern/thread.h>

#include "../../../PDAppleAGX/PDAGXAddOn.h"
#include "../../../PDAppleAGX/PDAGXGPU.h"

#define LOG(fmt, ...) IOLog("PDAGXFake: " fmt "\n", ##__VA_ARGS__)

enum { kFirst = 5, kPrograms = 65, kRanges = 8192 };
static const uint64_t kPage = 0x4000;

struct Range { uint64_t from, to; uint32_t program; };
struct Fake {
	IOLock *lock;
	Range *ranges;
	bool program[kPrograms];
	uint32_t queue[kPDAGXQueues];	// its program, 0 when closed
	uint64_t jobs[kPDAGXQueues];
	uint32_t computes, renders, maps;
};
static Fake sFake;

struct Locked {
	Locked() { IOLockLock(sFake.lock); }
	~Locked() { IOLockUnlock(sFake.lock); }
};

static int
refuse(const char *what, uint64_t a, uint64_t b)
{
	LOG("REFUSED %s 0x%llx 0x%llx", what, a, b);
	return kPDAGXInvalid;
}

static void
fakeDescribe(void *, PDAGXDescription *d)
{
	*d = PDAGXDescription();
	d->chip = 0x8132;
	d->generation = 16;
	d->variant = 'G';
	d->revision = 0x11;
	d->coreMask = 0x3bd;
	d->coresPerCluster = 10;
	d->maxKHz = 1470000;
	d->pageSize = kPage;
	d->start = kPage;
	d->end = (1ULL << 42) - 2 * kPage;
	d->kernelSize = kPDAGXKernelSize;
	d->kernelAlign = 0x400000;
	d->reservedStart = kPDAGXReservedStart;
	d->reservedEnd = kPDAGXReservedEnd;
	d->drawBase = kPDAGXDrawBase;
	d->drawStart = kPDAGXDrawStart;
	d->drawEnd = kPDAGXDrawEnd;
	d->programBase = kPDAGXProgramBase;
	d->queueJobs = kPDAGXQueueJobs;
	d->attachments = kPDAGXAttachments;
	d->softFaults = 1;
}

static int
fakeOpenProgram(void *, uint64_t kernel, uint32_t *program)
{
	Locked l;

	if (kernel == 0 || (kernel & 0x3fffff) != 0)
		return refuse("program, kernel at", kernel, 0);
	for (uint32_t i = kFirst; i < kPrograms; i++) {
		if (!sFake.program[i]) {
			sFake.program[i] = true;
			*program = i;
			LOG("program %u, kernel at 0x%llx", i, kernel);
			return kPDAGXDone;
		}
	}
	return kPDAGXNoMemory;
}

static void
fakeCloseProgram(void *, uint32_t program)
{
	Locked l;

	if (program < kFirst || program >= kPrograms || !sFake.program[program]) {
		refuse("closing program", program, 0);
		return;
	}
	for (uint32_t i = 0; i < kRanges; i++) {
		if (sFake.ranges[i].program == program)
			sFake.ranges[i].program = 0;
	}
	sFake.program[program] = false;
	LOG("program %u closed; so far %u maps, %u computes, %u renders", program, sFake.maps, sFake.computes, sFake.renders);
}

static int
fakeMap(void *, uint32_t program, uint64_t at, uint64_t physical, uint64_t size, int)
{
	Locked l;
	Range *unused = NULL;

	if (size == 0 || ((at | physical | size) & (kPage - 1)) != 0 || physical == 0)
		return refuse("map", at, size);
	for (uint32_t i = 0; i < kRanges; i++) {
		Range *r = &sFake.ranges[i];

		if (r->program == 0)
			unused = unused != NULL ? unused : r;
		else if (r->program == program && r->from < at + size && at < r->to)
			return refuse("map over a mapping", at, size);
	}
	if (unused == NULL)
		return kPDAGXNoMemory;
	unused->from = at;
	unused->to = at + size;
	unused->program = program;
	sFake.maps++;
	return kPDAGXDone;
}

// may cover several mappings and cut into them; a hole is the caller's mistake
static int
fakeUnmap(void *, uint32_t program, uint64_t at, uint64_t size)
{
	Locked l;
	uint64_t end = at + size, found = 0;

	for (uint32_t i = 0; i < kRanges; i++) {
		Range *r = &sFake.ranges[i];

		if (r->program != program || r->from >= end || at >= r->to)
			continue;
		uint64_t from = r->from > at ? r->from : at, to = r->to < end ? r->to : end;

		found += to - from;
		if (r->from < at && r->to > end) {
			uint32_t j = 0;

			while (j < kRanges && sFake.ranges[j].program != 0)
				j++;
			if (j == kRanges)
				return kPDAGXNoMemory;
			sFake.ranges[j].from = end;
			sFake.ranges[j].to = r->to;
			sFake.ranges[j].program = program;
			r->to = at;
			break;
		} else if (r->from < at) {
			r->to = at;
		} else if (r->to > end) {
			r->from = end;
		} else {
			r->program = 0;
		}
	}
	return found == size ? kPDAGXDone : refuse("unmap with a hole", at, size);
}

static int
fakeOpenQueue(void *, uint32_t program, uint32_t *queue)
{
	Locked l;

	for (uint32_t i = 0; i < kPDAGXQueues; i++) {
		if (sFake.queue[i] == 0) {
			sFake.queue[i] = program;
			sFake.jobs[i] = 0;
			*queue = i;
			LOG("queue %u for program %u", i, program);
			return kPDAGXDone;
		}
	}
	return kPDAGXNoMemory;
}

static void
fakeCloseQueue(void *, uint32_t queue)
{
	Locked l;

	LOG("queue %u closed after %llu jobs", queue, sFake.jobs[queue]);
	sFake.queue[queue] = 0;
}

static int
sent(uint32_t queue, const uint64_t after[2], uint64_t *job)
{
	if (queue >= kPDAGXQueues || sFake.queue[queue] == 0)
		return refuse("job for queue", queue, 0);
	if (after[0] > sFake.jobs[queue] || after[1] > sFake.jobs[queue])
		return refuse("job after", after[0], after[1]);
	*job = ++sFake.jobs[queue];
	return kPDAGXDone;
}

static int
fakeCompute(void *, uint32_t queue, const void *, const void *, uint32_t count, const uint64_t after[2], uint64_t *job)
{
	Locked l;

	if (sFake.computes++ < 3)
		LOG("compute on queue %u, %u attachments", queue, count);
	return sent(queue, after, job);
}

static int
fakeRender(void *, uint32_t queue, const void *, const uint64_t after[2], uint64_t *job)
{
	Locked l;

	if (sFake.renders++ < 3)
		LOG("render on queue %u", queue);
	return sent(queue, after, job);
}

static int
fakeWait(void *, uint32_t queue, uint64_t job, uint32_t)
{
	Locked l;

	return queue < kPDAGXQueues && job <= sFake.jobs[queue] ? kPDAGXDone : refuse("wait", queue, job);
}

static int
fakeTimes(void *, uint32_t, uint64_t, uint64_t t[4])
{
	uint64_t now;

	clock_get_uptime(&now);
	t[0] = now - 100;
	t[1] = now;
	t[2] = now - 50;
	t[3] = now;
	return kPDAGXDone;
}

static const PDAGXGPU sGPU = {
	kPDAGXGPUVersion, NULL, fakeDescribe, fakeOpenProgram, fakeCloseProgram, fakeMap, fakeUnmap, fakeOpenQueue,
	fakeCloseQueue, fakeCompute, fakeRender, fakeWait, fakeTimes,
};

// the name that PDDRMasahi looks for
class PDAppleAGX : public IOService
{
	OSDeclareDefaultStructors(PDAppleAGX);

	bool fOffered;
	static void later(void *arg, wait_result_t);

public:
	bool start(IOService *provider) override;
	IOReturn callPlatformFunction(const OSSymbol *name, bool wait, void *p1, void *p2, void *p3, void *p4) override;
	using IOService::callPlatformFunction;
};

OSDefineMetaClassAndStructors(PDAppleAGX, IOService);

void
PDAppleAGX::later(void *arg, wait_result_t)
{
	PDAppleAGX *self = (PDAppleAGX *)arg;

	// as on the Mac: known to IOKit first, ready later
	self->setProperty("model", "Apple M4");
	self->setProperty("gpu-core-count", 10, 32);
	self->registerService();
	IOSleep(20000);
	self->fOffered = true;
	self->setProperty("PDAGXGPUReady", kOSBooleanTrue);
	self->registerService();
	LOG("ready");
	self->release();
	thread_terminate(current_thread());
}

bool
PDAppleAGX::start(IOService *provider)
{
	thread_t thread;

	if (!IOService::start(provider))
		return false;
	sFake.lock = IOLockAlloc();
	sFake.ranges = (Range *)IOMallocZero(kRanges * sizeof(Range));
	if (sFake.lock == NULL || sFake.ranges == NULL)
		return false;
	retain();
	if (kernel_thread_start(&PDAppleAGX::later, this, &thread) != KERN_SUCCESS)
		return false;
	thread_deallocate(thread);
	return true;
}

IOReturn
PDAppleAGX::callPlatformFunction(const OSSymbol *name, bool wait, void *p1, void *p2, void *p3, void *p4)
{
	if (name != NULL && name->isEqualTo(kPDAGXGPUFunction)) {
		if (!fOffered)
			return kIOReturnNotReady;
		*(const PDAGXGPU **)p1 = &sGPU;
		return kIOReturnSuccess;
	}
	return IOService::callPlatformFunction(name, wait, p1, p2, p3, p4);
}
