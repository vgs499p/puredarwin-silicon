/* Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause */
/* just enough of Linux for pd_asahi_drv.c, one thread only. Every header it includes is this one: see test.sh */
#ifndef PD_ASAHI_LINUX_H
#define PD_ASAHI_LINUX_H
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/types.h>
#include "fake.h"

typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef uint8_t __u8; typedef uint16_t __u16; typedef uint32_t __u32; typedef uint64_t __u64; typedef int64_t __s64;
#define PAGE_SHIFT 12
#define GFP_KERNEL 0
#define __init
#define KERN_ERR ""
#define printk printf
#define module_init(f) int fake_module_init(void) { return f(); }
#define container_of(p, type, member) ((type *)((char *)(p) - offsetof(type, member)))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define min(a, b) ((a) < (b) ? (a) : (b))
#define max(a, b) ((a) > (b) ? (a) : (b))
#define min_t(t, a, b) ((t)(a) < (t)(b) ? (t)(a) : (t)(b))
#define u64_to_user_ptr(v) ((void *)(uintptr_t)(v))
#define ERR_PTR(e) ((void *)(long)(e))
#define PTR_ERR(p) ((long)(p))
#define IS_ERR(p) ((unsigned long)(p) >= (unsigned long)-4095)
#define CHECK(x) do { if (!(x)) { printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)
#define msleep(ms) ((void)(ms))
#define dev_info(dev, ...) ((void)(dev), printf(__VA_ARGS__))

static inline void *fake_alloc(size_t n, size_t size)
{
    if (fake_fail > 0 && --fake_fail == 0) { return NULL; }
    fake_live++;
    void *p = malloc(n * size); memset(p, 0xa5, n * size); return p;       /* what was not cleared shows */
}
static inline void kfree(void *p) { if (p != NULL) { fake_live--; free(p); } }
#define kvfree kfree
#define kvmalloc_array(n, size, f) fake_alloc(n, size)
static inline void *kvcalloc(size_t n, size_t size, int f) { void *p = fake_alloc(n, size); return p == NULL ? p : memset(p, 0, n * size); }
#define kzalloc(size, f) kvcalloc(1, size, f)
static inline unsigned long copy_from_user(void *to, const void *from, size_t n) { if ((uintptr_t)from < 4096) { return n; } memcpy(to, from, n); return 0; }
static inline unsigned long copy_to_user(void *to, const void *from, size_t n) { if ((uintptr_t)to < 4096) { return n; } memcpy(to, from, n); return 0; }

struct mutex { int held; };
static inline void mutex_init(struct mutex *m) { m->held = 0; }
static inline void mutex_lock(struct mutex *m) { CHECK(m->held == 0); m->held = 1; }
static inline void mutex_unlock(struct mutex *m) { CHECK(m->held == 1); m->held = 0; }
struct kref { int n; };
static inline void kref_init(struct kref *k) { k->n = 1; }
static inline void kref_get(struct kref *k) { CHECK(k->n > 0); k->n++; }
static inline int kref_get_unless_zero(struct kref *k) { return k->n > 0 ? k->n++ : 0; }
static inline int kref_put(struct kref *k, void (*f)(struct kref *)) { CHECK(k->n > 0); if (--k->n == 0) { f(k); return 1; } return 0; }

struct idr { void *p[300]; };
static inline void idr_init(struct idr *i) { memset(i, 0, sizeof(*i)); }
static inline void idr_destroy(struct idr *i) { for (int n = 0; n < 300; n++) CHECK(i->p[n] == NULL); }
static inline void *idr_find(struct idr *i, u32 n) { return n < 300 ? i->p[n] : NULL; }
static inline void idr_remove(struct idr *i, u32 n) { CHECK(i->p[n] != NULL); i->p[n] = NULL; }
static inline int idr_alloc(struct idr *i, void *p, int from, int end, int f)
{
    if (fake_fail > 0 && --fake_fail == 0) { return -ENOMEM; }
    for (; from < end; from++) { if (i->p[from] == NULL) { i->p[from] = p; return from; } }
    return -ENOSPC;
}

/* fences and what programs wait on */
struct dma_fence { int refs; };
struct dma_fence_chain { int unused; };
struct drm_syncobj { struct dma_fence *fence; u64 value; int refs; };
struct dma_fence *dma_fence_get_stub(void);
void dma_fence_put(struct dma_fence *f);
static inline long dma_fence_wait(struct dma_fence *f, bool intr) { CHECK(f != NULL); return 0; }
static inline struct dma_fence_chain *dma_fence_chain_alloc(void) { return kzalloc(sizeof(struct dma_fence_chain), 0); }
#define dma_fence_chain_free kfree

/* the graphics layer */
#define DRM_COMMAND_BASE 0x40
#define DRM_IOW(nr, type) _IOW('d', nr, type)
#define DRM_IOWR(nr, type) _IOWR('d', nr, type)
#define DRM_IOCTL_NR(n) ((n) & 0xff)
#define DRM_RENDER_ALLOW 1
#define DRM_FORMAT_XRGB2101010 0x30335258
#define DRM_FORMAT_XRGB8888 0x34325258
#define DRIVER_GEM 1
#define DRIVER_RENDER 2
#define DRIVER_SYNCOBJ 4
#define DRIVER_SYNCOBJ_TIMELINE 8
#define DRM_IOCTL_DEF_DRV(i, f, fl) [DRM_IOCTL_NR(DRM_IOCTL_##i) - DRM_COMMAND_BASE] = { DRM_IOCTL_##i, f }
#define DEFINE_DRM_GEM_FOPS(name) static const int name = 0
struct drm_file; struct drm_device; struct drm_gem_object; struct dma_buf;
struct drm_ioctl_desc { unsigned long cmd; int (*func)(struct drm_device *, void *, struct drm_file *); };
struct drm_driver {
    u32 driver_features; int (*open)(struct drm_device *, struct drm_file *);
    void (*postclose)(struct drm_device *, struct drm_file *);
    const struct drm_ioctl_desc *ioctls; int num_ioctls; const int *fops; const char *name, *desc; int major, minor;
};
struct drm_vma_offset_node { u64 start, pages; struct drm_file *allowed; };
struct drm_vma_offset_manager { struct drm_vma_offset_node *node[4096]; u64 next; int locked; };
struct drm_device { const struct drm_driver *driver; struct drm_vma_offset_manager *vma_offset_manager; };
struct drm_minor { struct drm_device *dev; };
struct drm_file { void *driver_priv; struct drm_minor *minor; struct idr handles, syncobjs; };
struct linux_file { void *private_data; };
struct drm_gem_object_funcs { void (*free)(struct drm_gem_object *); struct dma_buf *(*export)(struct drm_gem_object *, int); };
struct drm_gem_object {
    struct kref refcount; struct drm_device *dev; size_t size; struct drm_vma_offset_node vma_node;
    const struct drm_gem_object_funcs *funcs;
};
void drm_gem_private_object_init(struct drm_device *d, struct drm_gem_object *o, size_t size);
int drm_gem_create_mmap_offset(struct drm_gem_object *o);
void drm_gem_free_mmap_offset(struct drm_gem_object *o);
void drm_gem_object_release(struct drm_gem_object *o);
static inline void fake_gem_free(struct kref *k) { struct drm_gem_object *o = container_of(k, struct drm_gem_object, refcount); o->funcs->free(o); }
static inline void drm_gem_object_get(struct drm_gem_object *o) { kref_get(&o->refcount); }
static inline void drm_gem_object_put(struct drm_gem_object *o) { kref_put(&o->refcount, fake_gem_free); }
struct drm_gem_object *drm_gem_object_lookup(struct drm_file *f, u32 handle);
int drm_gem_handle_create(struct drm_file *f, struct drm_gem_object *o, u32 *handle);
static inline struct dma_buf *drm_gem_prime_export(struct drm_gem_object *o, int flags) { return ERR_PTR(-EINVAL); }
static inline void drm_vma_offset_lock_lookup(struct drm_vma_offset_manager *m) { CHECK(!m->locked); m->locked = 1; }
static inline void drm_vma_offset_unlock_lookup(struct drm_vma_offset_manager *m) { CHECK(m->locked); m->locked = 0; }
struct drm_vma_offset_node *drm_vma_offset_exact_lookup_locked(struct drm_vma_offset_manager *m, u64 start, u64 pages);
static inline bool drm_vma_node_is_allowed(struct drm_vma_offset_node *n, struct drm_file *f) { return n->allowed == f; }
static inline u64 drm_vma_node_offset_addr(struct drm_vma_offset_node *n) { return n->start << PAGE_SHIFT; }
struct drm_syncobj *drm_syncobj_find(struct drm_file *f, u32 handle);
void drm_syncobj_put(struct drm_syncobj *s);
int drm_syncobj_find_fence(struct drm_file *f, u32 handle, u64 point, u64 flags, struct dma_fence **fence);
void drm_syncobj_replace_fence(struct drm_syncobj *s, struct dma_fence *f);
void drm_syncobj_add_point(struct drm_syncobj *s, struct dma_fence_chain *c, struct dma_fence *f, u64 point);

struct device { void *data; };
struct platform_device { struct device dev; };
struct of_device_id { const char *compatible; };
struct platform_driver { int (*probe)(struct platform_device *); struct { const char *name; const struct of_device_id *of_match_table; } driver; };
int platform_driver_register(struct platform_driver *d);
static inline void platform_set_drvdata(struct platform_device *p, void *d) { p->dev.data = d; }
void *fake_dev_alloc(const struct drm_driver *driver, size_t size, size_t at);
#define devm_drm_dev_alloc(d, drv, type, member) ((type *)fake_dev_alloc(drv, sizeof(type), offsetof(type, member)))
int drm_dev_register(struct drm_device *d, int flags);
#endif
