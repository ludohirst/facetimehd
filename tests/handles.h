/* SPDX-License-Identifier: GPL-2.0-only */
#include "mock.h"

/* Open files survive removal, but the queue is released at disconnect. */
struct file { struct fthd_private *priv; bool open; };
#define video_drvdata(file) ((file)->priv)
#define mutex_lock_interruptible(m) ({ mutex_lock(m); 0; })
#define atomic_inc(n) (++*(n))
#define atomic_dec_and_test(n) (--*(n) == 0)
#define vb2_queue_release(q) ((q)->error = false)
#define pm_runtime_mark_last_busy(d) assert((d)->pmrefs > 0)
#define pm_runtime_put_autosuspend pm_runtime_put_noidle

static int v4l2_fh_open(struct file *file)
{
	assert(!file->open && file->priv->vb2_queue_lock.held);
	file->open = true;
	return 0;
}

static int v4l2_fh_release(struct file *file)
{
	assert(file->open && file->priv->vb2_queue_lock.held);
	file->open = false;
	return 0;
}

static int _vb2_fop_release(struct file *file, struct mutex *lock)
{
	assert(!lock && file->priv->v4l2_dev.dev);
	return v4l2_fh_release(file);
}
