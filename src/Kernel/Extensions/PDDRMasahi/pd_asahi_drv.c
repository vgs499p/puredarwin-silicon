// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
// pd_asahi_drv.c - what Mesa's Apple GPU drivers talk to (include/uapi/drm/asahi_drm.h, MIT), over PDAppleAGX.
// A submit returns once its jobs are done.
// Tested over a model of the GPU by addons-gpl/PDAppleAGXStart/test.sh, with tests/fake_linux.h for the kernel.

#include <linux/kernel.h>
#include <linux/delay.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/err.h>
#include <linux/fs.h>
#include <linux/idr.h>
#include <linux/kref.h>
#include <linux/mutex.h>
#include <linux/uaccess.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/dma-fence.h>
#include <linux/dma-fence-chain.h>

#include <drm/drm_drv.h>
#include <drm/drm_device.h>
#include <drm/drm_file.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_gem.h>
#include <drm/drm_ioctl.h>
#include <drm/drm_prime.h>
#include <drm/drm_syncobj.h>
#include <drm/drm_vma_manager.h>
#include <drm/asahi_drm.h>
#include <drm/pd_asahi_drm.h>

#include "pd_fbsd_os.h"
#include "../../fbsdkpi/pd_dri_cdev.h"
#include "../PDAppleAGX/PDAGXGPU.h"

// the GPU's page is also the kernel's on every Mac with this GPU, while this layer's PAGE_SIZE is 4 KB
#define GPU_SHIFT	14
#define GPU_PAGE	(1ull << GPU_SHIFT)
#define MISALIGNED(x)	(((x) & (GPU_PAGE - 1)) != 0)

#define RUN_MAX		(1ull << 20)	// buffers are made of pieces of at most this much
#define BO_MAX		(4ull << 30)
#define BINDS_MAX	4096
#define COMMANDS_MAX	64
#define SYNCS_MAX	256
#define CMDBUF_MAX	(256 * 1024)
#define HANDLES_MAX	128		// address spaces, and queues, of one open file
#define STAMPS_MAX	4096		// and buffers for timestamps
#define JOB_WAIT_MS	30000		// the firmware reports a job that hangs well before this

void pd_drm_mmap_add(const char *name, int (*fn)(struct linux_file *filp, off_t offset, size_t size, int prot,
    uint32_t *pages, unsigned int *wimg, void (**release)(void *), void **release_arg));

// PDDRMasahi.cpp: where the display's memory is, 0 or an errno. Only for root
int pd_asahi_screen(u64 *phys, u32 *width, u32 *height, u32 *pitch, u32 *deep);

// set by PDDRMasahi.cpp before it attaches this driver
const struct PDAGXGPU *pd_asahi_gpu;

struct pd_asahi_dev {
	struct drm_device drm;
	const struct PDAGXGPU *gpu;
	struct PDAGXDescription d;
	struct mutex lock;
	u64 serial;		// of the last address space
};
#define to_dev(d)	container_of(d, struct pd_asahi_dev, drm)

struct pd_asahi_run {
	void *va;
	u64 phys;
	u64 len;
};

struct pd_asahi_bo {
	struct drm_gem_object base;
	struct pd_asahi_run *run;
	u32 nruns;
	u32 flags;
	u64 private_to;		// the serial of the only address space it may go in, or 0
	bool screen;		// the display's memory, which is not this driver's to clear or free
};
#define to_bo(o)	container_of(o, struct pd_asahi_bo, base)

// a piece of an address space with one buffer behind it, which it keeps alive
struct pd_asahi_map {
	u64 start, end;
	struct drm_gem_object *obj;
	u64 offset;	// in the buffer, at the start
	u32 flags;	// what it was bound with
};

struct pd_asahi_vm {
	struct kref ref;
	struct pd_asahi_dev *dev;
	struct mutex lock;
	u64 serial;
	u64 kernel_start, kernel_end;
	u32 program;
	struct pd_asahi_map *map;	// sorted, apart from each other
	u32 nmaps, room;
};

struct pd_asahi_queue {
	struct kref ref;
	struct mutex lock;
	struct pd_asahi_vm *vm;
	u32 queue;
};

// a part of a buffer that jobs may have their times written to
struct pd_asahi_stamps {
	struct drm_gem_object *obj;
	u64 offset, range;
};

struct pd_asahi_file {
	struct mutex lock;
	struct idr vms, queues, stamps;
};

static int
result(int r)
{
	switch (r) {
	case kPDAGXDone:	return (0);
	case kPDAGXInvalid:	return (-EINVAL);
	case kPDAGXNoMemory:	return (-ENOMEM);
	case kPDAGXNotYet:	return (-ETIMEDOUT);
	default:		return (-EIO);
	}
}

// MARK: - buffers

// writes the kernel's cached view back and drops it, since programs may map the pages uncached
static void
cache_clean(void *va, size_t size)
{
	for (uintptr_t a = (uintptr_t)va; a < (uintptr_t)va + size; a += 64)
		__asm__ volatile("dc civac, %0" : : "r"(a) : "memory");
	__asm__ volatile("dsb sy" : : : "memory");
}

static void
bo_free_runs(struct pd_asahi_bo *bo)
{
	for (u32 i = 0; i < bo->nruns && !bo->screen; i++)
		pdos_free_contig(bo->run[i].va, bo->run[i].len);
	kvfree(bo->run);
	kfree(bo);
}

static void
bo_free(struct drm_gem_object *obj)
{
	drm_gem_free_mmap_offset(obj);
	drm_gem_object_release(obj);
	bo_free_runs(to_bo(obj));
}

static struct dma_buf *
bo_export(struct drm_gem_object *obj, int flags)
{
	return (to_bo(obj)->private_to != 0 ? ERR_PTR(-EINVAL) : drm_gem_prime_export(obj, flags));
}

static const struct drm_gem_object_funcs bo_funcs = {
	.free = bo_free,
	.export = bo_export,
};

static int
bo_alloc_runs(struct pd_asahi_bo *bo, u64 size)
{
	u64 want = RUN_MAX;

	for (u64 left = size; left > 0; ) {
		struct pd_asahi_run *r = &bo->run[bo->nruns];

		want = min(want, left);
		r->va = pdos_malloc_contig(want, GPU_PAGE, 0, &r->phys);
		if (r->va == NULL) {
			if (want == GPU_PAGE)
				return (-ENOMEM);
			want = max((want / 2) & ~(GPU_PAGE - 1), GPU_PAGE);
			continue;
		}
		r->len = want;
		bo->nruns++;
		left -= want;
		if (MISALIGNED(r->phys))
			return (-ENOMEM);
		memset(r->va, 0, want);
		cache_clean(r->va, want);
	}
	return (0);
}

// makes a buffer of what bo_alloc_runs() or the display gave it, or lets go of that
static struct pd_asahi_bo *
bo_finish(struct pd_asahi_dev *dev, struct pd_asahi_bo *bo, u64 size)
{
	bo->base.funcs = &bo_funcs;
	drm_gem_private_object_init(&dev->drm, &bo->base, size);
	if (drm_gem_create_mmap_offset(&bo->base) != 0) {
		drm_gem_object_put(&bo->base);
		return (ERR_PTR(-ENOMEM));
	}
	return (bo);
}

static struct pd_asahi_bo *
bo_new(struct pd_asahi_dev *dev, u64 size, u32 flags, u64 private_to)
{
	struct pd_asahi_bo *bo;

	if (size == 0 || size > BO_MAX)
		return (ERR_PTR(-EINVAL));
	size = (size + GPU_PAGE - 1) & ~(GPU_PAGE - 1);
	bo = kzalloc(sizeof(*bo), GFP_KERNEL);
	if (bo == NULL)
		return (ERR_PTR(-ENOMEM));
	bo->run = kvcalloc(size >> GPU_SHIFT, sizeof(*bo->run), GFP_KERNEL);
	if (bo->run == NULL || bo_alloc_runs(bo, size) != 0) {
		bo_free_runs(bo);
		return (ERR_PTR(-ENOMEM));
	}
	bo->flags = flags;
	bo->private_to = private_to;
	return (bo_finish(dev, bo, size));
}

static void
mmap_release(void *obj)
{
	drm_gem_object_put(obj);
}

// the pages behind an mmap of /dev/dri. size and pages count in the kernel's 16 KB pages, offsets here in 4 KB ones
static int
mmap_pages(struct linux_file *filp, off_t offset, size_t size, int prot, uint32_t *pages, unsigned int *wimg,
    void (**release)(void *), void **release_arg)
{
	struct drm_file *file = filp->private_data;
	struct drm_vma_offset_manager *m = file->minor->dev->vma_offset_manager;
	struct drm_vma_offset_node *node;
	struct drm_gem_object *obj = NULL;
	struct pd_asahi_bo *bo;
	u64 done = 0;

	if (MISALIGNED(offset) || MISALIGNED(size) || size == 0)
		return (-EINVAL);
	drm_vma_offset_lock_lookup(m);
	node = drm_vma_offset_exact_lookup_locked(m, offset >> PAGE_SHIFT, size >> PAGE_SHIFT);
	if (node != NULL) {
		obj = container_of(node, struct drm_gem_object, vma_node);
		if (!kref_get_unless_zero(&obj->refcount))
			obj = NULL;
	}
	drm_vma_offset_unlock_lookup(m);
	if (obj == NULL)
		return (-EINVAL);
	if (!drm_vma_node_is_allowed(node, file) || size > obj->size) {
		drm_gem_object_put(obj);
		return (-EACCES);
	}
	bo = to_bo(obj);
	for (u32 r = 0; r < bo->nruns; r++) {
		for (u64 at = 0; at < bo->run[r].len && done < size; at += GPU_PAGE, done += GPU_PAGE)
			*pages++ = (uint32_t)((bo->run[r].phys + at) >> GPU_SHIFT);
	}
	*wimg = (bo->flags & DRM_ASAHI_GEM_WRITEBACK) != 0 ? PD_DRI_WIMG_DEFAULT : PD_DRI_WIMG_WCOMB;
	*release = mmap_release;
	*release_arg = obj;
	return (0);
}

// MARK: - address spaces

// the first piece that ends after `at`
static u32
vm_find(const struct pd_asahi_vm *vm, u64 at)
{
	u32 low = 0, high = vm->nmaps;

	while (low < high) {
		u32 mid = (low + high) / 2;

		if (vm->map[mid].end > at)
			high = mid;
		else
			low = mid + 1;
	}
	return (low);
}

static void
vm_insert(struct pd_asahi_vm *vm, u32 i, struct pd_asahi_map m)
{
	memmove(&vm->map[i + 1], &vm->map[i], (vm->nmaps - i) * sizeof(*vm->map));
	drm_gem_object_get(m.obj);
	vm->map[i] = m;
	vm->nmaps++;
}

static void
vm_remove(struct pd_asahi_vm *vm, u32 i)
{
	drm_gem_object_put(vm->map[i].obj);
	vm->nmaps--;
	memmove(&vm->map[i], &vm->map[i + 1], (vm->nmaps - i) * sizeof(*vm->map));
}

// moves the start of a piece up, or gives it another end
static struct pd_asahi_map
map_cut(struct pd_asahi_map m, u64 start, u64 end)
{
	if ((m.flags & DRM_ASAHI_BIND_SINGLE_PAGE) == 0)
		m.offset += start - m.start;
	m.start = start;
	m.end = end;
	return (m);
}

// whether the range already is what a bind would make of it. Mesa asks for that, with jobs running that use it
static bool
vm_has(const struct pd_asahi_vm *vm, u64 start, u64 end, const struct drm_gem_object *obj, u64 offset, u32 flags)
{
	u32 i = vm_find(vm, start);

	if (i == vm->nmaps || vm->map[i].start > start || vm->map[i].end < end)
		return (false);
	struct pd_asahi_map m = map_cut(vm->map[i], start, end);

	return (m.obj == obj && m.offset == offset && m.flags == flags);
}

// room for the two pieces one bind can add: its own, and the far end of one it cuts in the middle
static int
vm_reserve(struct pd_asahi_vm *vm)
{
	struct pd_asahi_map *map;

	if (vm->room - vm->nmaps >= 2)
		return (0);
	map = kvmalloc_array(vm->room * 2 + 16, sizeof(*map), GFP_KERNEL);
	if (map == NULL)
		return (-ENOMEM);
	if (vm->nmaps != 0)
		memcpy(map, vm->map, vm->nmaps * sizeof(*map));
	kvfree(vm->map);
	vm->map = map;
	vm->room = vm->room * 2 + 16;
	return (0);
}

// takes away whatever is in the range. The GPU cannot reach a buffer any more when it is let go
static int
vm_clear(struct pd_asahi_vm *vm, u64 start, u64 end)
{
	const struct PDAGXGPU *gpu = vm->dev->gpu;
	u32 i = vm_find(vm, start);

	while (i < vm->nmaps && vm->map[i].start < end) {
		struct pd_asahi_map *m = &vm->map[i];
		u64 from = max(start, m->start), to = min(end, m->end);

		if (gpu->unmap(gpu->context, vm->program, from, to - from) != kPDAGXDone)
			return (-EIO);
		if (from == m->start && to == m->end) {
			vm_remove(vm, i);
			continue;
		}
		if (from == m->start) {
			*m = map_cut(*m, to, m->end);
		} else {
			if (to != m->end)
				vm_insert(vm, i + 1, map_cut(*m, to, m->end));
			m->end = from;
		}
		i++;
	}
	return (0);
}

static int
vm_fill(struct pd_asahi_vm *vm, u64 addr, u64 range, struct pd_asahi_bo *bo, u64 offset, u32 flags)
{
	const struct PDAGXGPU *gpu = vm->dev->gpu;
	bool single = (flags & DRM_ASAHI_BIND_SINGLE_PAGE) != 0;
	struct pd_asahi_map m = { addr, addr + range, &bo->base, offset, flags };
	u32 r = 0;

	while (offset >= bo->run[r].len)
		offset -= bo->run[r++].len;
	for (u64 done = 0; done < range; ) {
		u64 size = single ? GPU_PAGE : min(bo->run[r].len - offset, range - done);
		int error = gpu->map(gpu->context, vm->program, addr + done, bo->run[r].phys + offset, size,
		    (flags & DRM_ASAHI_BIND_WRITE) != 0);

		if (error != kPDAGXDone) {
			if (done != 0 && gpu->unmap(gpu->context, vm->program, addr, done) != kPDAGXDone)
				return (-EIO);
			return (result(error));
		}
		done += size;
		if (!single) {
			offset = 0;
			r++;
		}
	}
	vm_insert(vm, vm_find(vm, addr), m);
	return (0);
}

static bool
vm_allows(const struct pd_asahi_vm *vm, u64 addr, u64 range)
{
	const struct PDAGXDescription *d = &vm->dev->d;

	return (range != 0 && !MISALIGNED(addr | range) && addr >= d->start && addr < d->end &&
	    range <= d->end - addr &&
	    (addr + range <= vm->kernel_start || addr >= vm->kernel_end) &&
	    (addr + range <= d->reservedStart || addr >= d->reservedEnd) &&
	    (addr + range <= d->drawStart || addr >= d->drawEnd));
}

static int
vm_bind_one(struct pd_asahi_vm *vm, struct drm_file *file, const struct drm_asahi_gem_bind_op *op)
{
	struct drm_gem_object *obj;
	int error = 0;

	if (!vm_allows(vm, op->addr, op->range))
		return (-EINVAL);
	if ((op->flags & DRM_ASAHI_BIND_UNBIND) != 0) {
		if (op->flags != DRM_ASAHI_BIND_UNBIND)
			return (-EINVAL);
		mutex_lock(&vm->lock);
		if ((error = vm_reserve(vm)) == 0)
			error = vm_clear(vm, op->addr, op->addr + op->range);
		mutex_unlock(&vm->lock);
		return (error);
	}
	if ((op->flags & ~(DRM_ASAHI_BIND_READ | DRM_ASAHI_BIND_WRITE | DRM_ASAHI_BIND_SINGLE_PAGE)) != 0 ||
	    (op->flags & (DRM_ASAHI_BIND_READ | DRM_ASAHI_BIND_WRITE)) == 0 || MISALIGNED(op->offset))
		return (-EINVAL);
	obj = drm_gem_object_lookup(file, op->handle);
	if (obj == NULL)
		return (-ENOENT);
	u64 need = (op->flags & DRM_ASAHI_BIND_SINGLE_PAGE) != 0 ? GPU_PAGE : op->range;

	if (op->offset >= obj->size || need > obj->size - op->offset ||
	    (to_bo(obj)->private_to != 0 && to_bo(obj)->private_to != vm->serial)) {
		error = -EINVAL;
	} else {
		mutex_lock(&vm->lock);
		if (!vm_has(vm, op->addr, op->addr + op->range, obj, op->offset, op->flags) &&
		    (error = vm_reserve(vm)) == 0 && (error = vm_clear(vm, op->addr, op->addr + op->range)) == 0)
			error = vm_fill(vm, op->addr, op->range, to_bo(obj), op->offset, op->flags);
		mutex_unlock(&vm->lock);
	}
	drm_gem_object_put(obj);
	return (error);
}

static void
vm_free(struct kref *ref)
{
	struct pd_asahi_vm *vm = container_of(ref, struct pd_asahi_vm, ref);
	const struct PDAGXGPU *gpu = vm->dev->gpu;

	while (vm->nmaps != 0) {
		struct pd_asahi_map *m = &vm->map[vm->nmaps - 1];

		if (gpu->unmap(gpu->context, vm->program, m->start, m->end - m->start) != kPDAGXDone) {
			// memory the GPU may still reach is lost rather than given to someone else
			printk(KERN_ERR "PDDRMasahi: 0x%llx stays mapped, its buffer is not freed\n",
			    (unsigned long long)m->start);
			vm->nmaps--;
			continue;
		}
		vm_remove(vm, vm->nmaps - 1);
	}
	gpu->closeProgram(gpu->context, vm->program);
	kvfree(vm->map);
	kfree(vm);
}

static struct pd_asahi_vm *
vm_get(struct drm_file *file, u32 id)
{
	struct pd_asahi_file *f = file->driver_priv;
	struct pd_asahi_vm *vm;

	mutex_lock(&f->lock);
	vm = idr_find(&f->vms, id);
	if (vm != NULL)
		kref_get(&vm->ref);
	mutex_unlock(&f->lock);
	return (vm);
}

static void
queue_free(struct kref *ref)
{
	struct pd_asahi_queue *q = container_of(ref, struct pd_asahi_queue, ref);
	const struct PDAGXGPU *gpu = q->vm->dev->gpu;

	gpu->closeQueue(gpu->context, q->queue);
	kref_put(&q->vm->ref, vm_free);
	kfree(q);
}

// a number from 1 for one more of the file's objects, or an error
static int
handle_new(struct pd_asahi_file *f, struct idr *idr, void *object, int max)
{
	int id;

	mutex_lock(&f->lock);
	id = idr_alloc(idr, object, 1, max + 1, GFP_KERNEL);
	mutex_unlock(&f->lock);
	return (id);
}

static void *
handle_take(struct pd_asahi_file *f, struct idr *idr, u32 id)
{
	void *object;

	mutex_lock(&f->lock);
	object = idr_find(idr, id);
	if (object != NULL)
		idr_remove(idr, id);
	mutex_unlock(&f->lock);
	return (object);
}

// MARK: - the interface

static int
get_params(struct drm_device *drm, void *data, struct drm_file *file)
{
	const struct drm_asahi_get_params *req = data;
	const struct PDAGXDescription *d = &to_dev(drm)->d;
	struct drm_asahi_params_global p;

	if (req->param_group != 0 || req->pad != 0)
		return (-EINVAL);
	memset(&p, 0, sizeof(p));
	p.features = DRM_ASAHI_FEATURE_FEW_PRIMITIVES | (d->softFaults ? DRM_ASAHI_FEATURE_SOFT_FAULTS : 0);
	p.gpu_generation = d->generation;
	p.gpu_variant = d->variant;
	p.gpu_revision = d->revision;
	p.chip_id = d->chip;
	p.num_dies = 1;
	p.num_clusters_total = 1;
	p.num_cores_per_cluster = d->coresPerCluster;
	p.max_frequency_khz = d->maxKHz;
	p.core_masks[0] = d->coreMask;
	p.vm_start = d->start;
	p.vm_end = d->end;
	// room to move the start up to where the GPU's driver wants it
	p.vm_kernel_min_size = d->kernelSize + d->kernelAlign;
	p.max_commands_per_submission = COMMANDS_MAX;
	p.max_attachments = d->attachments;
	p.command_timestamp_frequency_hz = 1000000000;
	if (copy_to_user(u64_to_user_ptr(req->pointer), &p, min_t(u64, req->size, sizeof(p))) != 0)
		return (-EFAULT);
	return (0);
}

// a time by the GPU's counter, which is the CPU's but always counts in 24 MHz; or now, if the GPU gave none
static u64
nanoseconds(u64 ticks)
{
	u64 now, hz;

	__asm__ volatile("isb\n mrs %0, cntvct_el0\n mrs %1, cntfrq_el0" : "=r"(now), "=r"(hz));
	if (ticks == 0 || ticks >> 56 != 0)
		return (now / hz * 1000000000 + now % hz * 1000000000 / hz);
	return (ticks / 3 * 125 + ticks % 3 * 125 / 3);
}

static int
get_time(struct drm_device *drm, void *data, struct drm_file *file)
{
	struct drm_asahi_get_time *req = data;

	if (req->flags != 0)
		return (-EINVAL);
	req->gpu_timestamp = nanoseconds(0);
	return (0);
}

static int
vm_create(struct drm_device *drm, void *data, struct drm_file *file)
{
	struct drm_asahi_vm_create *req = data;
	struct pd_asahi_dev *dev = to_dev(drm);
	const struct PDAGXDescription *d = &dev->d;
	struct pd_asahi_vm *vm;
	u64 kernel;
	int id;

	if (req->pad != 0 || MISALIGNED(req->kernel_start | req->kernel_end) || req->kernel_start < d->start ||
	    req->kernel_end > d->end || req->kernel_start >= req->kernel_end ||
	    req->kernel_end - req->kernel_start < d->kernelSize + d->kernelAlign)
		return (-EINVAL);
	kernel = (req->kernel_start + d->kernelAlign - 1) & ~(d->kernelAlign - 1);
	vm = kzalloc(sizeof(*vm), GFP_KERNEL);
	if (vm == NULL)
		return (-ENOMEM);
	id = result(dev->gpu->openProgram(dev->gpu->context, kernel, &vm->program));
	if (id != 0) {
		kfree(vm);
		return (id);
	}
	kref_init(&vm->ref);
	mutex_init(&vm->lock);
	vm->dev = dev;
	vm->kernel_start = req->kernel_start;
	vm->kernel_end = req->kernel_end;
	mutex_lock(&dev->lock);
	vm->serial = ++dev->serial;
	mutex_unlock(&dev->lock);
	id = handle_new(file->driver_priv, &((struct pd_asahi_file *)file->driver_priv)->vms, vm, HANDLES_MAX);
	if (id < 0) {
		kref_put(&vm->ref, vm_free);
		return (id);
	}
	req->vm_id = id;
	return (0);
}

static int
vm_destroy(struct drm_device *drm, void *data, struct drm_file *file)
{
	struct drm_asahi_vm_destroy *req = data;
	struct pd_asahi_file *f = file->driver_priv;
	struct pd_asahi_vm *vm;

	if (req->pad != 0)
		return (-EINVAL);
	if ((vm = handle_take(f, &f->vms, req->vm_id)) == NULL)
		return (-ENOENT);
	kref_put(&vm->ref, vm_free);	// queues in it keep it until they are gone
	return (0);
}

static int
vm_bind(struct drm_device *drm, void *data, struct drm_file *file)
{
	struct drm_asahi_vm_bind *req = data;
	struct pd_asahi_vm *vm;
	int error = 0;

	if (req->pad != 0 || req->num_binds > BINDS_MAX ||
	    (req->num_binds != 0 && req->stride < sizeof(struct drm_asahi_gem_bind_op)))
		return (-EINVAL);
	if ((vm = vm_get(file, req->vm_id)) == NULL)
		return (-ENOENT);
	for (u32 i = 0; i < req->num_binds && error == 0; i++) {
		struct drm_asahi_gem_bind_op op;

		if (copy_from_user(&op, u64_to_user_ptr(req->userptr + (u64)i * req->stride), sizeof(op)) != 0)
			error = -EFAULT;
		else
			error = vm_bind_one(vm, file, &op);
	}
	kref_put(&vm->ref, vm_free);
	return (error);
}

static int
gem_create(struct drm_device *drm, void *data, struct drm_file *file)
{
	struct drm_asahi_gem_create *req = data;
	struct pd_asahi_bo *bo;
	u64 private_to = 0;
	int error;

	if (req->pad != 0 || (req->flags & ~(DRM_ASAHI_GEM_WRITEBACK | DRM_ASAHI_GEM_VM_PRIVATE)) != 0)
		return (-EINVAL);
	if ((req->flags & DRM_ASAHI_GEM_VM_PRIVATE) != 0) {
		struct pd_asahi_vm *vm = vm_get(file, req->vm_id);

		if (vm == NULL)
			return (-ENOENT);
		private_to = vm->serial;
		kref_put(&vm->ref, vm_free);
	} else if (req->vm_id != 0) {
		return (-EINVAL);
	}
	bo = bo_new(to_dev(drm), req->size, req->flags, private_to);
	if (IS_ERR(bo))
		return (PTR_ERR(bo));
	error = drm_gem_handle_create(file, &bo->base, &req->handle);
	drm_gem_object_put(&bo->base);
	return (error);
}

static int
get_screen(struct drm_device *drm, void *data, struct drm_file *file)
{
	struct drm_pd_asahi_screen *req = data;
	struct pd_asahi_bo *bo;
	u64 phys, size;
	u32 deep;
	int error;

	error = pd_asahi_screen(&phys, &req->width, &req->height, &req->pitch, &deep);
	if (error != 0)
		return (error);
	size = (u64)req->pitch * req->height;
	// whole pages only: what else is in one is not the display's
	if (phys == 0 || size == 0 || MISALIGNED(phys | size) || req->pitch / 4 < req->width) {
		printk(KERN_ERR "PDDRMasahi: the screen, 0x%llx bytes at 0x%llx, is not made of whole pages\n",
		    (unsigned long long)size, (unsigned long long)phys);
		return (-ENODEV);
	}
	bo = kzalloc(sizeof(*bo), GFP_KERNEL);
	if (bo == NULL)
		return (-ENOMEM);
	bo->screen = true;
	bo->run = kvcalloc(1, sizeof(*bo->run), GFP_KERNEL);
	if (bo->run == NULL) {
		bo_free_runs(bo);
		return (-ENOMEM);
	}
	bo->run[0].phys = phys;
	bo->run[0].len = size;
	bo->nruns = 1;
	bo = bo_finish(to_dev(drm), bo, size);
	if (IS_ERR(bo))
		return (PTR_ERR(bo));
	req->fourcc = deep ? DRM_FORMAT_XRGB2101010 : DRM_FORMAT_XRGB8888;
	req->pad = 0;
	error = drm_gem_handle_create(file, &bo->base, &req->handle);
	drm_gem_object_put(&bo->base);
	return (error);
}

static int
gem_mmap_offset(struct drm_device *drm, void *data, struct drm_file *file)
{
	struct drm_asahi_gem_mmap_offset *req = data;
	struct drm_gem_object *obj;

	if (req->flags != 0)
		return (-EINVAL);
	if ((obj = drm_gem_object_lookup(file, req->handle)) == NULL)
		return (-ENOENT);
	req->offset = drm_vma_node_offset_addr(&obj->vma_node);
	drm_gem_object_put(obj);
	return (0);
}

static void
stamps_free(struct pd_asahi_stamps *s)
{
	drm_gem_object_put(s->obj);
	kfree(s);
}

// only timestamps use this: a part of a buffer gets a number, which the commands then name
static int
gem_bind_object(struct drm_device *drm, void *data, struct drm_file *file)
{
	struct drm_asahi_gem_bind_object *req = data;
	struct pd_asahi_file *f = file->driver_priv;
	struct pd_asahi_stamps *s;
	int id;

	if (req->pad != 0 || req->vm_id != 0)
		return (-EINVAL);
	if (req->op == DRM_ASAHI_BIND_OBJECT_OP_UNBIND) {
		if (req->flags != 0 || req->handle != 0 || req->offset != 0 || req->range != 0)
			return (-EINVAL);
		if ((s = handle_take(f, &f->stamps, req->object_handle)) == NULL)
			return (-ENOENT);
		stamps_free(s);
		return (0);
	}
	if (req->op != DRM_ASAHI_BIND_OBJECT_OP_BIND || req->flags != DRM_ASAHI_BIND_OBJECT_USAGE_TIMESTAMPS ||
	    req->object_handle != 0 || req->range == 0 || ((req->offset | req->range) & 7) != 0)
		return (-EINVAL);
	if ((s = kzalloc(sizeof(*s), GFP_KERNEL)) == NULL)
		return (-ENOMEM);
	if ((s->obj = drm_gem_object_lookup(file, req->handle)) == NULL) {
		kfree(s);
		return (-ENOENT);
	}
	s->offset = req->offset;
	s->range = req->range;
	// a private buffer could be let go by its address space's rules; Mesa makes these shared
	if (s->offset >= s->obj->size || s->range > s->obj->size - s->offset || to_bo(s->obj)->private_to != 0)
		id = -EINVAL;
	else
		id = handle_new(f, &f->stamps, s, STAMPS_MAX);
	if (id < 0) {
		stamps_free(s);
		return (id);
	}
	req->object_handle = id;
	return (0);
}

struct pd_asahi_stamp {
	struct drm_gem_object *obj;	// or NULL
	u64 offset;
};

static void
stamps_put(struct pd_asahi_stamp *to, u32 count)
{
	for (u32 i = 0; i < count; i++) {
		if (to[i].obj != NULL)
			drm_gem_object_put(to[i].obj);
		to[i].obj = NULL;
	}
}

// where a command wants its times: start and end, of one or two halves. Holds on to the buffers
static int
stamps_find(struct pd_asahi_file *f, const struct drm_asahi_timestamps *ts, u32 halves, struct pd_asahi_stamp *to)
{
	int error = 0;

	memset(to, 0, 2 * halves * sizeof(*to));
	mutex_lock(&f->lock);
	for (u32 i = 0; i < 2 * halves && error == 0; i++) {
		const struct drm_asahi_timestamp *t = i % 2 == 0 ? &ts[i / 2].start : &ts[i / 2].end;
		struct pd_asahi_stamps *s;

		if (t->handle == 0) {
			error = t->offset == 0 ? 0 : -EINVAL;
		} else if ((s = idr_find(&f->stamps, t->handle)) == NULL) {
			error = -ENOENT;
		} else if ((t->offset & 7) != 0 || (u64)t->offset + 8 > s->range) {
			error = -EINVAL;
		} else {
			to[i].obj = s->obj;
			to[i].offset = s->offset + t->offset;
			drm_gem_object_get(s->obj);
		}
	}
	mutex_unlock(&f->lock);
	if (error != 0)
		stamps_put(to, 2 * halves);
	return (error);
}

static void
stamp_write(const struct pd_asahi_stamp *to, u64 value)
{
	struct pd_asahi_bo *bo = to_bo(to->obj);
	u64 offset = to->offset;
	u32 r = 0;

	while (offset >= bo->run[r].len)
		offset -= bo->run[r++].len;
	volatile u64 *at = (volatile u64 *)((char *)bo->run[r].va + offset);
	void *line = (void *)((uintptr_t)at & ~63ul);

	// programs may write the times next to it past our cache: nothing old may go back with this one
	cache_clean(line, 64);
	*at = value;
	cache_clean(line, 64);
}

static int
queue_create(struct drm_device *drm, void *data, struct drm_file *file)
{
	struct drm_asahi_queue_create *req = data;
	struct pd_asahi_file *f = file->driver_priv;
	struct pd_asahi_dev *dev = to_dev(drm);
	struct pd_asahi_queue *q;
	int id;

	if (req->flags != 0 || req->priority > DRM_ASAHI_PRIORITY_REALTIME || req->usc_exec_base != dev->d.programBase)
		return (-EINVAL);
	// every queue runs at the same priority so far
	if (req->priority == DRM_ASAHI_PRIORITY_REALTIME)
		return (-EPERM);
	q = kzalloc(sizeof(*q), GFP_KERNEL);
	if (q == NULL)
		return (-ENOMEM);
	if ((q->vm = vm_get(file, req->vm_id)) == NULL) {
		kfree(q);
		return (-ENOENT);
	}
	id = result(dev->gpu->openQueue(dev->gpu->context, q->vm->program, &q->queue));
	if (id != 0) {
		kref_put(&q->vm->ref, vm_free);
		kfree(q);
		return (id);
	}
	kref_init(&q->ref);
	mutex_init(&q->lock);
	id = handle_new(f, &f->queues, q, HANDLES_MAX);
	if (id < 0) {
		kref_put(&q->ref, queue_free);
		return (id);
	}
	req->queue_id = id;
	return (0);
}

static int
queue_destroy(struct drm_device *drm, void *data, struct drm_file *file)
{
	struct drm_asahi_queue_destroy *req = data;
	struct pd_asahi_file *f = file->driver_priv;
	struct pd_asahi_queue *q;

	if (req->pad != 0)
		return (-EINVAL);
	if ((q = handle_take(f, &f->queues, req->queue_id)) == NULL)
		return (-ENOENT);
	kref_put(&q->ref, queue_free);
	return (0);
}

// MARK: - submits

// the whole of a submit's commands, twice: first only to check them, then to run them
struct pd_asahi_batch {
	struct pd_asahi_queue *q;
	struct pd_asahi_file *f;
	u64 job[COMMANDS_MAX];
	u32 count;
	u64 drawing[COMMANDS_MAX], computing[COMMANDS_MAX];	// the same jobs, by kind
	u32 drawings, computings;
	u32 attachments;
	struct drm_asahi_attachment attachment[16];
};

static int
batch_wait(struct pd_asahi_batch *b, u32 count)
{
	const struct PDAGXGPU *gpu = b->q->vm->dev->gpu;

	// they finish in the order they were given
	return (count == 0 ? 0 : result(gpu->wait(gpu->context, b->q->queue, b->job[count - 1], JOB_WAIT_MS)));
}

// a newer Mesa may send longer commands; what we do not know must be unused
static bool
tail_is_zero(const u8 *payload, size_t size, size_t known)
{
	for (size_t i = known; i < size; i++) {
		if (payload[i] != 0)
			return (false);
	}
	return (true);
}

// a barrier N is the Nth command of its kind in this submit. Earlier submits have finished, so one of 0 has
// nothing to wait for
static bool
barriers_valid(const struct pd_asahi_batch *b, const struct drm_asahi_cmd_header *h)
{
	return ((h->vdm_barrier == DRM_ASAHI_BARRIER_NONE || h->vdm_barrier <= b->drawings) &&
	    (h->cdm_barrier == DRM_ASAHI_BARRIER_NONE || h->cdm_barrier <= b->computings));
}

static u64
barrier_job(const u64 *jobs, u16 barrier)
{
	return (barrier == DRM_ASAHI_BARRIER_NONE || barrier == 0 ? 0 : jobs[barrier - 1]);
}

// one command, of which exactly one is given
static int
batch_run(struct pd_asahi_batch *b, const struct drm_asahi_cmd_header *h, const struct drm_asahi_cmd_render *render,
    const struct drm_asahi_cmd_compute *compute)
{
	const struct PDAGXGPU *gpu = b->q->vm->dev->gpu;
	const uint64_t after[2] = { barrier_job(b->drawing, h->vdm_barrier), barrier_job(b->computing, h->cdm_barrier) };
	uint64_t job = 0;
	int error;

	for (int tries = 0; ; tries++) {
		error = render != NULL ? gpu->render(gpu->context, b->q->queue, render, after, &job) :
		    gpu->compute(gpu->context, b->q->queue, compute, b->attachment, b->attachments, after, &job);
		if (error != kPDAGXNotYet || tries == JOB_WAIT_MS)
			break;
		// this queue is full, or something that queues share
		if ((error = batch_wait(b, b->count)) != 0)
			return (error);
		msleep(1);
	}
	if (error == kPDAGXDone) {
		b->job[b->count++] = job;
		if (render != NULL)
			b->drawing[b->drawings++] = job;
		else
			b->computing[b->computings++] = job;
	}
	return (result(error));
}

// checks a command's timestamps, or runs it and writes them. The next command may read them, so this one is
// waited for if it has any
static int
batch_timed(struct pd_asahi_batch *b, const struct drm_asahi_cmd_header *h, const struct drm_asahi_cmd_render *render,
    const struct drm_asahi_cmd_compute *compute, const struct drm_asahi_timestamps *ts, u32 halves, bool run)
{
	const struct PDAGXGPU *gpu = b->q->vm->dev->gpu;
	struct pd_asahi_stamp to[4];
	uint64_t times[4] = { 0 };
	bool any = false;
	int error;

	if ((error = stamps_find(b->f, ts, halves, to)) != 0)
		return (error);
	for (u32 i = 0; i < 2 * halves; i++)
		any = any || to[i].obj != NULL;
	if (run && (error = batch_run(b, h, render, compute)) == 0 && any && (error = batch_wait(b, b->count)) == 0 &&
	    (error = result(gpu->times(gpu->context, b->q->queue, b->job[b->count - 1], times))) == 0) {
		for (u32 i = 0; i < 2 * halves; i++) {
			if (to[i].obj != NULL)
				stamp_write(&to[i], nanoseconds(times[i]));
		}
	}
	stamps_put(to, 2 * halves);
	return (error);
}

static int
batch_compute(struct pd_asahi_batch *b, const struct drm_asahi_cmd_header *h, const void *payload, bool run)
{
	struct drm_asahi_cmd_compute cmd;

	if (b->count == COMMANDS_MAX || !tail_is_zero(payload, h->size, sizeof(cmd)) || !barriers_valid(b, h))
		return (-EINVAL);
	memset(&cmd, 0, sizeof(cmd));
	memcpy(&cmd, payload, min_t(size_t, h->size, sizeof(cmd)));
	// the M4 has neither the neural nor the ray-tracing unit these ask for
	if (cmd.flags != 0)
		return (-EINVAL);
	int error = batch_timed(b, h, NULL, &cmd, &cmd.ts, 1, run);
	if (error != 0 || run)
		return (error);
	b->count++;
	b->computings++;
	return (0);
}

static int
batch_render(struct pd_asahi_batch *b, const struct drm_asahi_cmd_header *h, const void *payload, bool run)
{
	struct drm_asahi_cmd_render cmd;

	if (b->count == COMMANDS_MAX || !tail_is_zero(payload, h->size, sizeof(cmd)) || !barriers_valid(b, h))
		return (-EINVAL);
	memset(&cmd, 0, sizeof(cmd));
	memcpy(&cmd, payload, min_t(size_t, h->size, sizeof(cmd)));
	// all others need a feature that get_params does not offer
	if ((cmd.flags & ~(DRM_ASAHI_RENDER_PROCESS_EMPTY_TILES | DRM_ASAHI_RENDER_DBIAS_IS_INT |
	    DRM_ASAHI_RENDER_FEW_PRIMITIVES)) != 0)
		return (-EINVAL);
	const struct drm_asahi_timestamps ts[2] = { cmd.ts_vtx, cmd.ts_frag };
	int error = batch_timed(b, h, &cmd, NULL, ts, 2, run);
	if (error != 0 || run)
		return (error);
	b->count++;
	b->drawings++;
	return (0);
}

static int
batch(struct pd_asahi_batch *b, const u8 *commands, u32 size, bool run)
{
	b->count = b->drawings = b->computings = 0;
	b->attachments = 0;
	for (u32 at = 0; at < size; ) {
		struct drm_asahi_cmd_header h;
		const u8 *payload = commands + at + sizeof(h);
		struct drm_asahi_attachment a;
		u32 n;
		int error;

		if (size - at < sizeof(h))
			return (-EINVAL);
		memcpy(&h, commands + at, sizeof(h));
		if (h.size > size - at - sizeof(h))
			return (-EINVAL);
		switch (h.cmd_type) {
		case DRM_ASAHI_CMD_RENDER:
			if ((error = batch_render(b, &h, payload, run)) != 0)
				return (error);
			break;
		case DRM_ASAHI_CMD_COMPUTE:
			if ((error = batch_compute(b, &h, payload, run)) != 0)
				return (error);
			break;
		case DRM_ASAHI_SET_VERTEX_ATTACHMENTS:
		case DRM_ASAHI_SET_FRAGMENT_ATTACHMENTS:
		case DRM_ASAHI_SET_COMPUTE_ATTACHMENTS:
			n = h.size / sizeof(a);
			if (h.size % sizeof(a) != 0 || n > ARRAY_SIZE(b->attachment) ||
			    h.vdm_barrier != DRM_ASAHI_BARRIER_NONE || h.cdm_barrier != DRM_ASAHI_BARRIER_NONE)
				return (-EINVAL);
			for (u32 i = 0; i < n; i++) {
				memcpy(&a, payload + i * sizeof(a), sizeof(a));
				if (a.pad != 0 || a.flags != 0)
					return (-EINVAL);
				if (h.cmd_type == DRM_ASAHI_SET_COMPUTE_ATTACHMENTS)
					b->attachment[i] = a;
			}
			if (h.cmd_type == DRM_ASAHI_SET_COMPUTE_ATTACHMENTS)
				b->attachments = n;
			break;
		default:
			return (-EINVAL);
		}
		at += sizeof(h) + h.size;
	}
	return (b->count == 0 ? -EINVAL : 0);
}

struct pd_asahi_out {
	struct drm_syncobj *obj;
	struct dma_fence_chain *chain;	// for a timeline
	u64 value;
};

static bool
sync_valid(const struct drm_asahi_sync *s)
{
	return (s->sync_type == DRM_ASAHI_SYNC_TIMELINE_SYNCOBJ ||
	    (s->sync_type == DRM_ASAHI_SYNC_SYNCOBJ && s->timeline_value == 0));
}

static int
sync_wait(struct drm_file *file, const struct drm_asahi_sync *s)
{
	struct dma_fence *fence = NULL;
	long error;

	if (!sync_valid(s))
		return (-EINVAL);
	error = drm_syncobj_find_fence(file, s->handle, s->timeline_value, 0, &fence);
	if (error != 0)
		return ((int)error);
	if (fence == NULL)	// a point of a timeline that is already past
		return (0);
	error = dma_fence_wait(fence, true);
	dma_fence_put(fence);
	return (error < 0 ? (int)error : 0);
}

static int
sync_prepare(struct drm_file *file, const struct drm_asahi_sync *s, struct pd_asahi_out *out)
{
	if (!sync_valid(s))
		return (-EINVAL);
	out->value = s->timeline_value;
	if ((out->obj = drm_syncobj_find(file, s->handle)) == NULL)
		return (-ENOENT);
	if (s->sync_type == DRM_ASAHI_SYNC_TIMELINE_SYNCOBJ && (out->chain = dma_fence_chain_alloc()) == NULL)
		return (-ENOMEM);
	return (0);
}

static void
sync_signal(struct pd_asahi_out *out)
{
	struct dma_fence *fence = dma_fence_get_stub();

	if (out->chain != NULL) {
		drm_syncobj_add_point(out->obj, out->chain, fence, out->value);
		out->chain = NULL;	// the syncobj has it now
	} else {
		drm_syncobj_replace_fence(out->obj, fence);
	}
	dma_fence_put(fence);
}

static int
submit(struct drm_device *drm, void *data, struct drm_file *file)
{
	const struct drm_asahi_submit *req = data;
	struct pd_asahi_file *f = file->driver_priv;
	u64 syncs = (u64)req->in_sync_count + req->out_sync_count;
	struct drm_asahi_sync *sync = NULL;
	struct pd_asahi_out *out = NULL;
	struct pd_asahi_batch *b = NULL;
	struct pd_asahi_queue *q;
	u8 *commands = NULL;
	int error = 0;

	if (req->flags != 0 || req->pad != 0 || syncs > SYNCS_MAX || req->cmdbuf_size == 0 ||
	    req->cmdbuf_size > CMDBUF_MAX)
		return (-EINVAL);
	mutex_lock(&f->lock);
	q = idr_find(&f->queues, req->queue_id);
	if (q != NULL)
		kref_get(&q->ref);
	mutex_unlock(&f->lock);
	if (q == NULL)
		return (-ENOENT);

	sync = kvcalloc(syncs + 1, sizeof(*sync), GFP_KERNEL);
	out = kvcalloc(req->out_sync_count + 1, sizeof(*out), GFP_KERNEL);
	b = kvcalloc(1, sizeof(*b), GFP_KERNEL);
	commands = kvmalloc_array(req->cmdbuf_size, 1, GFP_KERNEL);
	if (sync == NULL || out == NULL || b == NULL || commands == NULL)
		error = -ENOMEM;
	else if (copy_from_user(commands, u64_to_user_ptr(req->cmdbuf), req->cmdbuf_size) != 0 ||
	    (syncs != 0 && copy_from_user(sync, u64_to_user_ptr(req->syncs), syncs * sizeof(*sync)) != 0))
		error = -EFAULT;
	if (error == 0) {
		b->q = q;
		b->f = f;
		error = batch(b, commands, req->cmdbuf_size, false);
	}
	for (u32 i = 0; i < req->out_sync_count && error == 0; i++)
		error = sync_prepare(file, &sync[req->in_sync_count + i], &out[i]);
	for (u32 i = 0; i < req->in_sync_count && error == 0; i++)
		error = sync_wait(file, &sync[i]);
	if (error == 0) {
		mutex_lock(&q->lock);
		error = batch(b, commands, req->cmdbuf_size, true);
		// also after an error: what did start must not outlive the buffers it uses
		int late = batch_wait(b, b->count);

		if (error == 0)
			error = late;
		mutex_unlock(&q->lock);
	}
	for (u32 i = 0; out != NULL && i < req->out_sync_count; i++) {
		if (error == 0)
			sync_signal(&out[i]);
		if (out[i].chain != NULL)
			dma_fence_chain_free(out[i].chain);
		if (out[i].obj != NULL)
			drm_syncobj_put(out[i].obj);
	}
	kvfree(commands);
	kvfree(b);
	kvfree(out);
	kvfree(sync);
	kref_put(&q->ref, queue_free);
	return (error);
}

// MARK: - the driver

static int
file_open(struct drm_device *drm, struct drm_file *file)
{
	struct pd_asahi_file *f = kzalloc(sizeof(*f), GFP_KERNEL);

	if (f == NULL)
		return (-ENOMEM);
	mutex_init(&f->lock);
	idr_init(&f->vms);
	idr_init(&f->queues);
	idr_init(&f->stamps);
	file->driver_priv = f;
	return (0);
}

static void
file_close(struct drm_device *drm, struct drm_file *file)
{
	struct pd_asahi_file *f = file->driver_priv;

	for (u32 id = 1; id <= HANDLES_MAX; id++) {
		struct pd_asahi_queue *q = handle_take(f, &f->queues, id);

		if (q != NULL)
			kref_put(&q->ref, queue_free);
	}
	for (u32 id = 1; id <= HANDLES_MAX; id++) {
		struct pd_asahi_vm *vm = handle_take(f, &f->vms, id);

		if (vm != NULL)
			kref_put(&vm->ref, vm_free);
	}
	for (u32 id = 1; id <= STAMPS_MAX; id++) {
		struct pd_asahi_stamps *s = handle_take(f, &f->stamps, id);

		if (s != NULL)
			stamps_free(s);
	}
	idr_destroy(&f->stamps);
	idr_destroy(&f->vms);
	idr_destroy(&f->queues);
	kfree(f);
}

static const struct drm_ioctl_desc ioctls[] = {
	DRM_IOCTL_DEF_DRV(ASAHI_GET_PARAMS, get_params, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(ASAHI_GET_TIME, get_time, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(ASAHI_VM_CREATE, vm_create, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(ASAHI_VM_DESTROY, vm_destroy, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(ASAHI_VM_BIND, vm_bind, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(ASAHI_GEM_CREATE, gem_create, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(ASAHI_GEM_MMAP_OFFSET, gem_mmap_offset, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(ASAHI_GEM_BIND_OBJECT, gem_bind_object, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(ASAHI_QUEUE_CREATE, queue_create, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(ASAHI_QUEUE_DESTROY, queue_destroy, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(ASAHI_SUBMIT, submit, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(PD_ASAHI_SCREEN, get_screen, DRM_RENDER_ALLOW),
};

DEFINE_DRM_GEM_FOPS(fops);

static const struct drm_driver driver = {
	.driver_features = DRIVER_GEM | DRIVER_RENDER | DRIVER_SYNCOBJ | DRIVER_SYNCOBJ_TIMELINE,
	.open = file_open,
	.postclose = file_close,
	.ioctls = ioctls,
	.num_ioctls = ARRAY_SIZE(ioctls),
	.fops = &fops,
	.name = "asahi",	// how Mesa finds it
	.desc = "Apple AGX for PureDarwin",
	.major = 1,
	.minor = 0,
};

static int
probe(struct platform_device *pdev)
{
	struct pd_asahi_dev *dev;
	int error;

	if (pd_asahi_gpu == NULL || pd_asahi_gpu->version != kPDAGXGPUVersion)
		return (-ENODEV);
	dev = devm_drm_dev_alloc(&pdev->dev, &driver, struct pd_asahi_dev, drm);
	if (IS_ERR(dev))
		return (PTR_ERR(dev));
	mutex_init(&dev->lock);
	dev->gpu = pd_asahi_gpu;
	dev->gpu->describe(dev->gpu->context, &dev->d);
	if (dev->d.pageSize != GPU_PAGE || dev->d.attachments > ARRAY_SIZE(((struct pd_asahi_batch *)0)->attachment))
		return (-ENODEV);
	platform_set_drvdata(pdev, dev);
	pd_drm_mmap_add("asahi", mmap_pages);
	if ((error = drm_dev_register(&dev->drm, 0)) != 0)
		return (error);
	dev_info(&pdev->dev, "G%u%c for Mesa\n", dev->d.generation, dev->d.variant);
	return (0);
}

static const struct of_device_id matches[] = {
	{ .compatible = "gpu,t8132" },
	{ }
};

static struct platform_driver platform_driver = {
	.probe = probe,
	.driver = { .name = "pd-asahi", .of_match_table = matches },
};

static int __init
pd_asahi_init(void)
{
	return (platform_driver_register(&platform_driver));
}
module_init(pd_asahi_init);
