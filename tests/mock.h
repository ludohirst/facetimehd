/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FTHD_TEST_MOCK_H
#define FTHD_TEST_MOCK_H

#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef NDEBUG
#error "Regression tests require assertions"
#endif

typedef uint64_t u64, dma_addr_t;
typedef uint32_t u32;
typedef uint16_t u16;
typedef uint8_t u8;
typedef unsigned long resource_size_t;
typedef int spinlock_t, atomic_t, wait_queue_head_t;
#define __iomem
#define KERNEL_VERSION(a, b, c) (((a) << 16) | ((b) << 8) | (c))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define READ_ONCE(x) (x)
#define BUILD_BUG_ON(condition) static_assert(!(condition), #condition)
#define atomic_read(x) (*(x))
#define wake_up_all(w) (++*(w))
#define wake_up(w) (++*(w))
#define dev_warn(...) ((void)0)
#define dev_err(...) ((void)0)
#define dev_warn_ratelimited dev_warn
#define dev_err_ratelimited dev_err
#define WARN_ON_ONCE(x) ({ bool warn = !!(x); assert(!warn); warn; })

struct resource { int unused; };
struct work_struct { int unused; };
struct v4l2_device { struct device *dev; };
struct v4l2_ctrl_handler { int unused; };
struct v4l2_pix_format { u32 width, height, pixelformat, sizeimage; };
struct sg_table;
struct device {
	struct fthd_private *drvdata;
	int pmrefs, pmerr;
	bool suspended, forced, needs_resume;
	int suspend_error, resume_error;
};
struct pci_dev { struct device dev; bool master; };
#define pci_clear_master(p) ((p)->master = false)
#define fthd_irq_disable(d) ((d)->irq_enabled = false)
int pm_runtime_resume_and_get(struct device *dev);
int pm_runtime_get_sync(struct device *dev);
#define pm_runtime_put_noidle(d) assert(--(d)->pmrefs >= 0)

struct mutex { bool held; };
#define mutex_lock(m) do { assert(!(m)->held); (m)->held = true; } while (0)
#define mutex_unlock(m) do { assert((m)->held); (m)->held = false; } while (0)
#define lockdep_assert_held(m) assert((m)->held)

struct list_head { struct list_head *next, *prev; };
#define INIT_LIST_HEAD(h) ((h)->prev = (h)->next = (h))
#define list_empty(h) ((h)->next == (h))
#define container_of(p, type, field) ((type *)((char *)(p) - offsetof(type, field)))
#define list_item(node, head, pos, member) \
	((node) == (head) ? NULL : container_of(node, typeof(*pos), member))
#define list_for_each_entry_safe(pos, tmp, head, member) \
	for (pos = list_item((head)->next, head, pos, member); \
	     pos && (tmp = list_item(pos->member.next, head, pos, member), true); \
	     pos = tmp)

static inline void list_add(struct list_head *node, struct list_head *head)
{
	node->prev = head;
	node->next = head->next;
	head->next->prev = node;
	head->next = node;
}

#define list_add_tail(node, head) list_add(node, (head)->prev)

static inline void list_del(struct list_head *node)
{
	assert(node->prev->next == node && node->next->prev == node);
	node->prev->next = node->next;
	node->next->prev = node->prev;
	INIT_LIST_HEAD(node);
}

enum vb2_buffer_state { VB2_BUF_STATE_QUEUED, VB2_BUF_STATE_DONE, VB2_BUF_STATE_ERROR };
struct vb2_queue {
	struct fthd_private *drv_priv;
	void *owner;
	bool start_streaming_called, streaming, error, fileio;
	unsigned int num_buffers, max_num_buffers;
	struct vb2_buffer **bufs;
	int owned_by_drv_count;
};
struct vb2_buffer {
	struct vb2_queue *vb2_queue;
	u64 timestamp;
	int index;
	unsigned int size;
	bool owned;
};
struct vb2_v4l2_buffer { struct vb2_buffer vb2_buf; unsigned int sequence, field; };
#define V4L2_FIELD_NONE 1
#define vb2_get_drv_priv(q) ((q)->drv_priv)
#define vb2_is_busy(q) ((q)->num_buffers != 0)
#define vb2_is_streaming(q) ((q)->streaming)
#define vb2_fileio_is_active(q) ((q)->fileio)
#define vb2_get_num_buffers(q) ((q)->num_buffers)
#define vb2_get_buffer(q, i) ((q)->bufs[i])
#define vb2_plane_size(vb, i) ((vb)->size)
#define to_vb2_v4l2_buffer(vb) container_of(vb, struct vb2_v4l2_buffer, vb2_buf)
#define vb2_queue_error(q) ((q)->error = true)

#include "fthd_drv.h"
#include "fthd_isp.h"
#endif
