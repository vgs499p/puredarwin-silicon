/* Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause */
#include "linux.h"
#include "../include/uapi/drm/asahi_drm.h"

long fake_live, fake_fail;
struct fake_screen fake_screen;
int fake_module_init(void);
extern const struct PDAGXGPU *pd_asahi_gpu;

static struct platform_driver *driver;
static struct drm_device *device;
static struct drm_minor minor;
static struct drm_vma_offset_manager offsets;
static int (*mapper)(struct linux_file *, off_t, size_t, int, uint32_t *, unsigned *, void (**)(void *), void **);
static struct dma_fence stub;

int pd_asahi_screen(u64 *phys, u32 *width, u32 *height, u32 *pitch, u32 *deep)
{
    if (fake_screen.error != 0) { return fake_screen.error; }
    *phys = fake_screen.phys; *width = fake_screen.width; *height = fake_screen.height; *pitch = fake_screen.pitch; *deep = fake_screen.deep;
    return 0;
}
int platform_driver_register(struct platform_driver *d) { driver = d; return 0; }
void pd_drm_mmap_add(const char *name, int (*fn)(struct linux_file *, off_t, size_t, int, uint32_t *, unsigned *, void (**)(void *), void **)) { CHECK(!strcmp(name, "asahi")); mapper = fn; }
void *fake_dev_alloc(const struct drm_driver *drv, size_t size, size_t at)
{
    char *p = calloc(1, size); struct drm_device *d = (struct drm_device *)(p + at);
    d->driver = drv; d->vma_offset_manager = &offsets; offsets.next = 0x100000; return p;
}
int drm_dev_register(struct drm_device *d, int flags) { device = d; minor.dev = d; return 0; }
int fake_probe(const struct PDAGXGPU *gpu)
{
    static struct platform_device pdev;
    pd_asahi_gpu = gpu;
    fake_module_init();
    CHECK(driver != NULL && !strcmp(driver->driver.of_match_table[0].compatible, "gpu,t8132"));
    return driver->probe(&pdev);
}
void *fake_open(void)
{
    struct drm_file *f = calloc(1, sizeof(*f));
    f->minor = &minor;
    CHECK(device->driver->open(device, f) == 0);
    return f;
}
/* the graphics layer lets go of the file's buffers before the driver hears of the close */
void fake_close(void *file)
{
    struct drm_file *f = file;
    for (u32 i = 0; i < 300; i++) {
        if (f->handles.p[i] != NULL) { fake_gem_close(f, i); }
        if (f->syncobjs.p[i] != NULL) { drm_syncobj_put(f->syncobjs.p[i]); f->syncobjs.p[i] = NULL; }
    }
    device->driver->postclose(device, f);
    free(f);
}
int fake_ioctl(void *file, unsigned long command, void *data)
{
    u32 nr = DRM_IOCTL_NR(command) - DRM_COMMAND_BASE;
    CHECK(nr < (u32)device->driver->num_ioctls && (u32)device->driver->ioctls[nr].cmd == (u32)command);
    return device->driver->ioctls[nr].func(device, data, file);
}
int fake_mmap(void *file, uint64_t offset, size_t size, uint32_t *pages, unsigned *wimg, void (**release)(void *), void **arg)
{
    struct linux_file f = { file };
    int r = mapper(&f, offset, size, 3, pages, wimg, release, arg);
    CHECK(offsets.locked == 0);
    return r;
}

void drm_gem_private_object_init(struct drm_device *d, struct drm_gem_object *o, size_t size) { kref_init(&o->refcount); o->dev = d; o->size = size; fake_live++; }
void drm_gem_object_release(struct drm_gem_object *o) { fake_live--; }
int drm_gem_create_mmap_offset(struct drm_gem_object *o)
{
    if (fake_fail > 0 && --fake_fail == 0) { return -ENOMEM; }
    for (int i = 0; i < 4096; i++) {
        if (offsets.node[i] == NULL) {
            offsets.node[i] = &o->vma_node; o->vma_node.start = offsets.next; o->vma_node.pages = o->size >> PAGE_SHIFT;
            offsets.next += o->vma_node.pages; return 0;
        }
    }
    return -ENOSPC;
}
void drm_gem_free_mmap_offset(struct drm_gem_object *o) { for (int i = 0; i < 4096; i++) { if (offsets.node[i] == &o->vma_node) { offsets.node[i] = NULL; } } }
struct drm_vma_offset_node *drm_vma_offset_exact_lookup_locked(struct drm_vma_offset_manager *m, u64 start, u64 pages)
{
    CHECK(m->locked);
    for (int i = 0; i < 4096; i++) { if (m->node[i] != NULL && m->node[i]->start == start && m->node[i]->pages >= pages) { return m->node[i]; } }
    return NULL;
}
struct drm_gem_object *drm_gem_object_lookup(struct drm_file *f, u32 handle) { struct drm_gem_object *o = idr_find(&f->handles, handle); if (o != NULL) { drm_gem_object_get(o); } return o; }
int drm_gem_handle_create(struct drm_file *f, struct drm_gem_object *o, u32 *handle)
{
    int id = idr_alloc(&f->handles, o, 1, 300, 0);
    if (id < 0) { return id; }
    drm_gem_object_get(o); o->vma_node.allowed = f; *handle = id; return 0;
}
int fake_gem_close(void *file, uint32_t handle)
{
    struct drm_file *f = file; struct drm_gem_object *o = idr_find(&f->handles, handle);
    if (o == NULL) { return -ENOENT; }
    idr_remove(&f->handles, handle); drm_gem_object_put(o); return 0;
}

struct dma_fence *dma_fence_get_stub(void) { stub.refs++; fake_live++; return &stub; }
void dma_fence_put(struct dma_fence *f) { CHECK(f->refs > 0); f->refs--; fake_live--; }
void drm_syncobj_put(struct drm_syncobj *s) { CHECK(s->refs > 0); if (--s->refs == 0) { if (s->fence != NULL) { dma_fence_put(s->fence); } free(s); fake_live--; } }
struct drm_syncobj *drm_syncobj_find(struct drm_file *f, u32 handle) { struct drm_syncobj *s = idr_find(&f->syncobjs, handle); if (s != NULL) { s->refs++; } return s; }
void drm_syncobj_replace_fence(struct drm_syncobj *s, struct dma_fence *f) { if (s->fence != NULL) { dma_fence_put(s->fence); } f->refs++; fake_live++; s->fence = f; s->value = 1; }
void drm_syncobj_add_point(struct drm_syncobj *s, struct dma_fence_chain *c, struct dma_fence *f, u64 point) { CHECK(c != NULL && point > s->value); kfree(c); drm_syncobj_replace_fence(s, f); s->value = point; }
/* as Linux: a point that nobody promised yet is an error, and one before the last is NULL or a done fence */
int drm_syncobj_find_fence(struct drm_file *f, u32 handle, u64 point, u64 flags, struct dma_fence **fence)
{
    struct drm_syncobj *s = idr_find(&f->syncobjs, handle);
    *fence = NULL;
    if (s == NULL) { return -ENOENT; }
    if (s->fence == NULL || point > s->value) { return -EINVAL; }
    if (point == 0 || point == s->value) { *fence = s->fence; s->fence->refs++; fake_live++; }
    return 0;
}
uint32_t fake_syncobj(void *file, int ready)
{
    struct drm_file *f = file; struct drm_syncobj *s = calloc(1, sizeof(*s));
    s->refs = 1; fake_live++;
    if (ready) { struct dma_fence *d = dma_fence_get_stub(); drm_syncobj_replace_fence(s, d); dma_fence_put(d); }
    long fail = fake_fail; fake_fail = 0;       /* not the driver's to handle */
    int id = idr_alloc(&f->syncobjs, s, 1, 300, 0); fake_fail = fail;
    return id;
}
uint64_t fake_syncobj_value(void *file, uint32_t handle) { struct drm_syncobj *s = idr_find(&((struct drm_file *)file)->syncobjs, handle); return s->fence != NULL ? s->value : 0; }
