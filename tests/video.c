// SPDX-License-Identifier: GPL-2.0-only
#include "handles.h"
#include "abort.inc"

enum fault { OK, BUSY, TIMEOUT, IRQ_LOST, CHANNEL_FAIL, CONTROL_FAIL, CONTROL_REJECT };
enum delivery { LATE, EARLY, REVERSE };

static struct fthd_private cam;
static struct file handle = { .priv = &cam };
static struct vb2_queue *const q = &cam.vb2_queue;
static struct pci_dev pci;
static struct vb2_v4l2_buffer video[FTHD_BUFFERS];
static struct isp_mem_obj mem[FTHD_BUFFERS];
static struct dma_descriptor_list packet;
static struct fw_channel channel;
static u64 tags[FTHD_BUFFERS], now;
static enum fault fault;
static enum delivery delivery;
static int count, fail_at, sends, done, errors, requeued;
static int order[2 * FTHD_BUFFERS + 1];

static u64 ktime_get_ns(void)
{
	return ++now;
}

static void vb2_buffer_done(struct vb2_buffer *vb, enum vb2_buffer_state state)
{
	struct vb2_v4l2_buffer *frame = to_vb2_v4l2_buffer(vb);

	assert(cam.buffer_lock.held && vb->owned && q->owned_by_drv_count > 0);
	vb->owned = false;
	q->owned_by_drv_count--;
	if (state == VB2_BUF_STATE_QUEUED) {
		assert(!cam.stream_live && !pci.master);
		requeued++;
	} else if (state == VB2_BUF_STATE_ERROR) {
		errors++;
	} else {
		assert(state == VB2_BUF_STATE_DONE && cam.stream_live);
		assert(frame->sequence == (unsigned int)done);
		assert(vb->timestamp && frame->field == V4L2_FIELD_NONE);
		assert((size_t)done < ARRAY_SIZE(order));
		order[done++] = vb->index;
	}
}

int fthd_start_channel(struct fthd_private *dev, int id)
{
	assert(dev == &cam && id == 0);
	return fault == CHANNEL_FAIL ? -EIO : 0;
}

int fthd_stop_channel(struct fthd_private *dev, int id)
{
	assert(dev == &cam && id == 0);
	return 0;
}

static int v4l2_ctrl_handler_setup(struct v4l2_ctrl_handler *handler)
{
	assert(handler == &cam.v4l2_ctrl_handler);
	if (fault == CONTROL_FAIL) {
		fthd_camera_abort(&cam);
		return -ETIMEDOUT;
	}
	return fault == CONTROL_REJECT ? -EINVAL : 0;
}

/* Use the descriptor's slot as its simulated camera memory address. */
static void FTHD_S2_MEMCPY_TOIO(u32 slot, const struct dma_descriptor_list *list,
				size_t size)
{
	assert(cam.buffer_lock.held && slot < (u32)count && size == sizeof(*list));
	tags[slot] = list->desc[0].tag;
}

static void FTHD_S2_MEMCPY_FROMIO(void *dest, u32 offset, size_t size)
{
	assert(offset == 0 && size == sizeof(packet));
	memcpy(dest, &packet, size);
}

static void complete(u64 tag)
{
	assert(!cam.buffer_lock.held);
	packet.count = 1;
	packet.desc[0].tag = tag;
	assert(fthd_buffer_return_handler(&cam, 0) == 0);
}

int fthd_channel_ringbuf_send(struct fthd_private *dev, struct fw_channel *chan,
			      u32 slot, u32 request, u32 response, u32 *entry)
{
	assert(dev == &cam && chan == &channel && cam.buffer_lock.held);
	assert(cam.irq_enabled && pci.master && slot < (u32)count && tags[slot]);
	assert(request == sizeof(packet) && response == 0x30000000);
	*entry = slot;
	sends++;
	return fault == BUSY && (int)slot == fail_at ? -EAGAIN : 0;
}

int fthd_channel_wait_ready(struct fthd_private *dev, struct fw_channel *chan,
			    u32 entry, int timeout)
{
	int slot = entry;

	assert(dev == &cam && chan == &channel && !cam.buffer_lock.held);
	assert(entry < (u32)count && timeout > 0);
	/* Run the IRQ path before the descriptor acknowledgement. */
	if (delivery == EARLY) {
		complete(tags[slot]);
		complete(tags[slot]);
	} else if (delivery == REVERSE && (slot == count - 1 || slot == fail_at)) {
		for (int i = slot; i >= 0; i--)
			complete(tags[i]);
	}
	if (slot == fail_at) {
		if (fault == TIMEOUT)
			return -ETIMEDOUT;
		if (fault == IRQ_LOST)
			fthd_camera_abort(&cam);
	}
	return 0;
}

int pm_runtime_resume_and_get(struct device *dev)
{
	assert(dev == &pci.dev && cam.vb2_queue_lock.held);
	dev->pmrefs++;
	return 0;
}

static void fthd_hw_down(struct fthd_private *dev)
{
	assert(dev == &cam && !dev->users && !dev->irq_enabled && !pci.master);
	dev->hw_active = false;
}

static int fthd_hw_up(struct fthd_private *dev)
{
	assert(dev == &cam && !dev->users && !dev->hw_active && pci.dev.pmrefs == 1);
	dev->hw_active = true;
	dev->irq_enabled = true;
	pci.master = true;
	return 0;
}

#define wait_event_timeout(wq, condition, timeout) ((condition) ? 1 : 0)
#include "video.inc"

static void queue(int i)
{
	struct vb2_buffer *vb = &video[i].vb2_buf;

	assert(!vb->owned);
	vb->owned = true;
	q->owned_by_drv_count++;
	fthd_buffer_queue(vb);
}

static void open_camera(void)
{
	assert(!fthd_v4l2_open(&handle));
	assert(handle.open && cam.users == 1 && pci.dev.pmrefs == 1);
	assert(cam.hw_active && cam.irq_enabled && pci.master);
	mutex_lock(&cam.vb2_queue_lock);
	memset(video, 0, sizeof(video));
	for (int i = 0; i < count; i++) {
		video[i].vb2_buf.vb2_queue = q;
		video[i].vb2_buf.index = i;
		mem[i].offset = i;
		cam.h2t_bufs[i].vb = &video[i].vb2_buf;
		cam.h2t_bufs[i].state = BUF_ALLOC;
		cam.h2t_bufs[i].dma_desc_obj = &mem[i];
	}
}

static void close_camera(void)
{
	assert(!q->owned_by_drv_count && !cam.stream_live);
	mutex_unlock(&cam.vb2_queue_lock);
	assert(!fthd_v4l2_release(&handle));
	assert(!handle.open && !cam.users && !pci.dev.pmrefs);
	memset(cam.h2t_bufs, 0, sizeof(cam.h2t_bufs));
}

static void setup(int n)
{
	count = n;
	memset(&cam, 0, sizeof(cam));
	memset(&pci, 0, sizeof(pci));
	memset(tags, 0, sizeof(tags));
	cam.pdev = &pci;
	cam.v4l2_dev.dev = &pci.dev;
	cam.channel_buf_h2t = &channel;
	q->drv_priv = &cam;
	INIT_LIST_HEAD(&cam.pending_frames);
	open_camera();
}

static void start(enum delivery when, enum fault injected, int index)
{
	bool offline = !cam.irq_enabled;
	int ret;

	delivery = when;
	fault = injected;
	fail_at = index;
	sends = done = errors = requeued = 0;
	assert(handle.open && cam.users == 1 && pci.dev.pmrefs == 1);
	assert(!q->error && !q->start_streaming_called && !cam.stream_live);
	for (int i = 0; i < count; i++)
		queue(i);
	q->start_streaming_called = true;
	ret = fthd_start_streaming(q, count);

	assert(!cam.buffer_lock.held && list_empty(&cam.pending_frames));
	assert(!q->error);
	if (!offline && (injected == OK || injected == CONTROL_REJECT)) {
		assert(!ret && cam.stream_live && cam.irq_enabled && pci.master);
		assert(sends == count && !errors && !requeued);
		q->streaming = true;
	} else {
		if (offline)
			assert(ret == -EIO && !sends);
		assert(ret < 0 && !cam.stream_live && !cam.irq_enabled && !pci.master);
		assert(requeued == count && !done && !errors && !q->owned_by_drv_count);
		q->start_streaming_called = false;
	}
}

static void check_drained(void)
{
	assert(!cam.stream_live && !cam.buffer_lock.held && !q->owned_by_drv_count);
	assert(list_empty(&cam.pending_frames));
	for (int i = 0; i < count; i++) {
		assert(cam.h2t_bufs[i].state == BUF_ALLOC);
		if (tags[i])
			complete(tags[i]);
	}
}

static void stop(void)
{
	fthd_stop_streaming(q);
	q->start_streaming_called = false;
	q->streaming = false;
	check_drained();
}

static void recover(void)
{
	struct file other = { .priv = &cam };

	check_drained();
	assert(!cam.irq_enabled && !pci.master);
	start(LATE, OK, -1);
	check_drained();
	mutex_unlock(&cam.vb2_queue_lock);
	assert(fthd_v4l2_open(&other) == -EIO);
	assert(!other.open && cam.users == 1 && pci.dev.pmrefs == 1);
	mutex_lock(&cam.vb2_queue_lock);
	close_camera();
	open_camera();
}

static void restart(void)
{
	u64 old[FTHD_BUFFERS];

	memcpy(old, tags, sizeof(old));
	start(LATE, OK, -1);
	for (int i = 0; i < count; i++)
		if (old[i])
			complete(old[i]);
	assert(!done && q->owned_by_drv_count == count);

	/* Valid, stale and duplicate frames in the same IRQ packet. */
	for (int i = count - 1; i >= 0; i -= 2) {
		packet.count = 4;
		packet.desc[0].tag = old[i];
		packet.desc[1].tag = tags[i];
		packet.desc[2].tag = tags[i];
		packet.desc[3].tag = i ? tags[i - 1] : tags[i];
		assert(fthd_buffer_return_handler(&cam, 0) == 0);
	}
	assert(done == count && !q->owned_by_drv_count);
	for (int i = 0; i < count; i++)
		assert(order[i] == count - 1 - i);

	/* A busy slot after startup fails only this buffer. */
	fault = BUSY;
	fail_at = 0;
	queue(0);
	assert(!q->error && errors == 1 && !video[0].vb2_buf.owned);
	fault = OK;
	queue(0);
	complete(tags[0]);
	assert(done == count + 1);
	stop();
	assert(!q->error);
}

enum ending { NORMAL, UNSUPPORTED_CONTROL, ABORT, DRAIN_TIMEOUT, LOST_ACK, EARLY_ACK_LOSS };

static void stream(int n, enum delivery when, enum ending ending)
{
	setup(n);
	start(when, ending == UNSUPPORTED_CONTROL ? CONTROL_REJECT : OK, -1);
	if (when == LATE) {
		assert(!done);
		for (int i = 0; i < n; i++)
			complete(tags[i]);
	}
	assert(done == n && !q->owned_by_drv_count);
	delivery = LATE;
	for (int i = 0; i < n; i++) {
		u64 old = tags[i];

		assert(order[i] == (when == REVERSE ? n - 1 - i : i));
		complete(old);
		queue(i);
		assert(tags[i] != old);
		complete(old);
		assert(cam.h2t_bufs[i].state == BUF_HW_QUEUED);
		complete(tags[i]);
	}
	assert(done == 2 * n && !q->owned_by_drv_count);

	switch (ending) {
	case NORMAL:
	case UNSUPPORTED_CONTROL:
		stop();
		assert(!q->error && !errors);
		break;
	case ABORT:
		for (int i = 0; i < n; i++)
			queue(i);
		fthd_camera_abort(&cam);
		assert(q->error && !pci.master);
		stop();
		assert(errors == n);
		break;
	case DRAIN_TIMEOUT:
		queue(0);
		stop();
		assert(!pci.master && errors == 1);
		break;
	case LOST_ACK:
	case EARLY_ACK_LOSS:
		fault = TIMEOUT;
		fail_at = 0;
		delivery = ending == LOST_ACK ? LATE : EARLY;
		queue(0);
		assert(q->error && !pci.master);
		assert(errors == (ending == LOST_ACK));
		assert(done == 2 * n + (ending == EARLY_ACK_LOSS));
		stop();
		break;
	}
	close_camera();
}

int main(void)
{
	int streams = 0, failures = 0, repeats = 0;

	for (int n = 1; n <= FTHD_BUFFERS; n++) {
		for (int p = LATE; p <= REVERSE; p++) {
			for (int end = NORMAL; end <= EARLY_ACK_LOSS; end++) {
				stream(n, p, end);
				streams++;
			}
			for (int i = 0; i < n; i++) {
				for (int f = BUSY; f <= IRQ_LOST; f++) {
					setup(n);
					start(p, f, i);
					recover();
					restart();
					close_camera();
					failures++;
				}
			}
		}
		for (int f = CHANNEL_FAIL; f <= CONTROL_FAIL; f++) {
			setup(n);
			start(LATE, f, -1);
			recover();
			restart();
			close_camera();
			failures++;
		}
		setup(n);
		for (int i = 0; i < 100; i++) {
			restart();
			repeats++;
		}
		close_camera();
	}
	printf("PASS video: %d streams, %d repeated starts\n", streams, repeats);
	printf("PASS %d failed starts, retry rejected and capture after reopen\n", failures);
	return 0;
}
