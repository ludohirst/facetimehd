// SPDX-License-Identifier: GPL-2.0-only
#include "firmware.h"
#include "power.inc"

static const int boot_commands[] = {
	CISP_CMD_START, CISP_CMD_PRINT_ENABLE, CISP_CMD_CONFIG_GET,
	CISP_CMD_CH_INFO_GET, CISP_CMD_CH_CAMERA_CONFIG_GET, CISP_CMD_CH_SET_FILE_LOAD,
};

static void setup(void)
{
	assert(!live && allocs == reclaimed);
	mode = PASS;
	target = -1;
	init_fault = INIT_OK;
	sensor_count = 1;
	irq_status = 0;
	stuck_irq = false;
	signal_pending = false;
	no_calibration = false;
	allocation_failure = false;
	controller = (struct pci_dev){ .dev.drvdata = &camera };
	camera = (struct fthd_private){
		.pdev = &controller,
		.vb2_queue_lock.held = 1,
		.vb2_queue.drv_priv = &camera,
		.s2_mem_len = sizeof(sram),
		.frame_rate = 30 * 256,
		.fmt.fmt = { .width = 848, .height = 588, .pixelformat = V4L2_PIX_FMT_YUYV,
			     .sizeimage = 848 * 588 * 2 },
	};
	INIT_LIST_HEAD(&camera.deferred_cmds);
	INIT_LIST_HEAD(&camera.shared_allocs);
	INIT_LIST_HEAD(&camera.pending_frames);
}

static void check_active(void)
{
	assert(camera.hw_active && camera.irq_enabled && controller.master);
	assert(camera.set_file && live == 1 && list_empty(&camera.deferred_cmds));
	assert(!camera.vb2_queue.error && !camera.sleep_idle);
}

static void check_powered_down(void)
{
	assert(!camera.hw_active && !camera.isp_started && !camera.irq_enabled);
	assert(!controller.master);
	assert(!camera.io_lock && !camera.buffer_lock.held);
	assert(!camera.set_file && !live && allocs == reclaimed);
	assert(list_empty(&camera.deferred_cmds) && list_empty(&camera.shared_allocs));
}

static void check_off(void)
{
	check_powered_down();
	assert(!controller.dev.pmrefs && !camera.users && !camera.sleep_idle);
}

static void start(void)
{
	setup();
	assert(fthd_hw_up(&camera) == 0);
	check_active();
	assert(camera.sensor_id0 == 5 && camera.sensor_id1 == 0x9774);
	assert(camera.sensor_width == 848 && camera.sensor_height == 588);
}

static void finish(void)
{
	mode = PASS;
	fthd_hw_down(&camera);
	check_off();
}

static void test_acpi(void)
{
	setup();
	for (acpi_action = 0; acpi_action <= 4; acpi_action++) {
		int ret = isp_acpi_set_power(&camera, 1);

		assert(acpi_action ? ret < 0 : ret == 0);
		assert(isp_enable_sensor(&camera) == 0);
	}
	acpi_action = 0;
	finish();
}

static void test_sensors(void)
{
	int before;

	setup();
	sensor_count = 0;
	assert(fthd_hw_up(&camera) == -ENODEV);
	check_off();

	setup();
	sensor_count = UINT32_MAX;
	before = camera_queries;
	assert(fthd_hw_up(&camera) == 0);
	assert(camera_queries == before + 1 && camera.sensor_width == 848);
	camera.sensor_id0 = 17;
	target = CISP_CMD_CH_INFO_GET;
	mode = REJECT;
	assert(fthd_isp_cmd_channel_info(&camera) == -EIO);
	assert(camera.sensor_id0 == 17 && camera.irq_enabled);
	finish();

	setup();
	no_calibration = true;
	assert(fthd_hw_up(&camera) == 0);
	assert(camera.hw_active && camera.irq_enabled && !camera.set_file);
	finish();

	setup();
	target = CISP_CMD_CH_SET_FILE_LOAD;
	mode = REJECT;
	assert(fthd_hw_up(&camera) == 0);
	assert(camera.hw_active && camera.irq_enabled);
	finish();
}

static void test_ring(u32 type, u32 ready_bit)
{
	struct fw_channel ring = {
		.type = type, .size = 2, .source = TEST_RING_SOURCE, .offset = 384,
	};
	u32 entry;

	start();
	entry = get_entry_addr(&camera, &ring, 0);
	for (u32 bit = 0; bit <= 1; bit++) {
		bool ready = bit == ready_bit;
		u32 flags = 0xa502 | bit;
		int before = posted;

		ring.ringbuf.idx = 0;
		write32(flags, entry);
		mem_reads = 0;
		assert(fthd_channel_wait_ready(&camera, &ring, entry, 2000) ==
		       (ready ? 0 : -ETIMEDOUT));
		assert(mem_reads == 1);
		assert(fthd_channel_ringbuf_receive(&camera, &ring) ==
		       (ready ? entry : UINT32_MAX));
		assert(mem_reads == 2);
		assert(ring.ringbuf.idx == (ready && type == FW_CHAN_TYPE_OUT));

		ring.ringbuf.idx = 0;
		assert(fthd_channel_ringbuf_send(&camera, &ring, 0x800, 8, 0, NULL) ==
		       (ready ? 0 : -EAGAIN));
		assert(mem_reads == 3 && ring.ringbuf.idx == ready);
		assert(posted == before + ready && !ring.lock && !camera.io_lock);
		assert(read32(entry) == (ready ? (0x800 | !ready_bit) : flags));
	}
	finish();
}

static u32 returned_buffer;

int fthd_buffer_return_handler(struct fthd_private *dev, u32 offset)
{
	assert(dev == &camera && !returned_buffer);
	returned_buffer = offset;
	return 0;
}

static void test_buffer_reply(void)
{
	struct fw_channel ring = {
		.type = FW_CHAN_TYPE_IN, .size = 1, .source = TEST_RING_SOURCE, .offset = 384,
	};
	u32 last = sizeof(sram) - sizeof(struct dma_descriptor_list);
	int before;

	start();
	camera.channel_buf_t2h = &ring;
	before = posted;
	write32(0x10000000, ring.offset + FTHD_RINGBUF_RESPONSE_SIZE);
	write32(last + 4, ring.offset);
	assert(fthd_handle_irq(&camera, &ring) == -EINVAL);
	assert(!returned_buffer && posted == before);
	write32(last, ring.offset);
	assert(!fthd_handle_irq(&camera, &ring));
	assert(returned_buffer == last && posted == before + 1);
	assert(read32(ring.offset) == (last | 1));
	finish();
}

static void test_commands(void)
{
	u32 entry;
	int before;

	start();
	assert(fthd_start_channel(&camera, 0) == 0);
	assert(fthd_stop_channel(&camera, 0) == 0);
	check_active();

	mode = REJECT;
	assert(fthd_isp_cmd_channel_start(&camera) == -EIO);
	check_active();
	mode = PASS;
	allocation_failure = true;
	assert(fthd_isp_cmd_channel_start(&camera) == -ENOMEM);
	check_active();
	allocation_failure = false;

	entry = get_entry_addr(&camera, &io, io.ringbuf.idx);
	before = posted;
	write32(0, entry);
	assert(fthd_isp_cmd_channel_start(&camera) == -EAGAIN);
	assert(posted == before);
	check_active();
	write32(1, entry);

	/* Only POWER_DOWN on the main channel completes via a register. */
	before = waits;
	assert(fthd_isp_debug_cmd(&camera, CISP_CMD_POWER_DOWN, NULL, 0, NULL) == 0);
	assert(waits == before + 1 && list_empty(&camera.deferred_cmds));
	assert(isp_powerdown(&camera) == 0);
	assert(waits == before + 1 && !list_empty(&camera.deferred_cmds));
	assert(camera.irq_enabled);
	fthd_hw_release(&camera);
	camera.hw_active = false;
	check_off();
}

static void test_replies(void)
{
	const enum mode offsets[] = { END_OFFSET, WRAP_OFFSET, LONG_OFFSET };
	struct isp_cmd_channel_camera_config cmd;
	int len = sizeof(cmd);

	start();
	mode = REJECT;
	target = CISP_CMD_CH_CAMERA_CONFIG_GET;
	memset(&cmd, 0xaa, sizeof(cmd));
	cmd.channel = 0;
	assert(fthd_isp_cmd(&camera, target, &cmd, sizeof(cmd), &len) == -EIO);
	assert(cmd.data[0] == 0xaa);
	check_active();
	finish();

	for (size_t i = 0; i < ARRAY_SIZE(offsets); i++) {
		start();
		mode = offsets[i];
		target = CISP_CMD_CH_CAMERA_CONFIG_GET;
		len = sizeof(cmd);
		assert(fthd_isp_cmd(&camera, target, &cmd, sizeof(cmd), &len) == -EIO);
		assert(!camera.irq_enabled && !controller.master && !len);
		assert(!list_empty(&camera.deferred_cmds) && live == 2);
		finish();
	}
}

static void test_irq(void)
{
	start();
	irq_status = (0x10 << io.source) | (0x10 << debug.source);
	fthd_irq_work(&camera.irq_work);
	assert(!irq_status && io.wq == 1 && debug.wq == 1);
	check_active();

	stuck_irq = true;
	irq_status = 0x10 << io.source;
	fthd_irq_work(&camera.irq_work);
	assert(!camera.irq_enabled && !controller.master);
	assert(io.wq > 2 && debug.wq == 2);
	assert(!camera.vb2_queue.error);
	finish();
}

static void test_recovery(enum mode fault, int expected, bool debug_channel)
{
	int ret, starts;

	start();
	starts = upcount;
	assert(fthd_camera_get(&camera) == 0);
	camera.users = 1;
	camera.stream_live = true;
	mode = fault;
	target = CISP_CMD_CH_START;
	if (debug_channel)
		ret = fthd_isp_debug_cmd(&camera, target, NULL, 0, NULL);
	else
		ret = fthd_start_channel(&camera, 0);

	assert(ret == expected);
	if (!ret) {
		assert(!signal_pending);
		check_active();
	} else {
		int before = posted;

		assert(!camera.irq_enabled && !controller.master);
		assert(camera.vb2_queue.error && !camera.buffer_lock.held);
		assert(io.wq && debug.wq && !list_empty(&camera.deferred_cmds));
		assert(live == 2);
		/* The ISP can still write a late reply until reset. */
		if (fault != IRQ_LOSS)
			ack(last_doorbell, last_addr, false);
		assert(fthd_isp_cmd_channel_start(&camera) < 0 && posted == before);
		assert(fthd_camera_get(&camera) == -EIO);
		assert(controller.dev.pmrefs == 1 && upcount == starts);
	}

	/* Keep power on. Only the first opener after the last close may reset. */
	mode = PASS;
	camera.users = 0;
	camera.stream_live = false;
	pm_runtime_put_autosuspend(&controller.dev);
	assert(fthd_camera_get(&camera) == 0 && controller.dev.pmrefs == 1);
	assert(upcount == starts + (expected != 0));
	check_active();
	assert(fthd_start_channel(&camera, 0) == 0);
	pm_runtime_put_autosuspend(&controller.dev);
	finish();
}

static void suspend_idle(void)
{
	assert(fthd_pm_ops.runtime_suspend(&controller.dev) == 0);
	check_off();
	controller.dev.suspended = true;
}

static void retry_open(void)
{
	int starts;

	check_off();
	assert(!controller.dev.pmerr && !camera.vb2_queue.error);
	mode = PASS;
	init_fault = INIT_OK;
	assert(fthd_camera_get(&camera) == 0 && controller.dev.pmrefs == 1);
	check_active();
	starts = upcount;
	camera.users = 1;
	assert(fthd_camera_get(&camera) == 0 && controller.dev.pmrefs == 2);
	assert(upcount == starts);
	pm_runtime_put_autosuspend(&controller.dev);
	camera.users = 0;
	pm_runtime_put_autosuspend(&controller.dev);
}

static void test_boot(void)
{
	const enum init_fault failures[] = { FAIL_PCI, FAIL_BUFFER, FAIL_ISP };

	setup();
	controller.dev.pmerr = -EIO;
	assert(fthd_camera_get(&camera) < 0);
	check_off();

	for (size_t i = 0; i < ARRAY_SIZE(failures); i++) {
		start();
		camera.users = 1;
		assert(fthd_pm_ops.runtime_suspend(&controller.dev) == -EBUSY);
		check_active();
		camera.users = 0;
		suspend_idle();
		init_fault = failures[i];
		assert(fthd_camera_get(&camera) < 0);
		retry_open();
		finish();
	}
	for (size_t i = 0; i < ARRAY_SIZE(boot_commands); i++) {
		setup();
		target = boot_commands[i];
		mode = DROP;
		assert(fthd_hw_up(&camera) == -ETIMEDOUT);
		retry_open();
		finish();
	}
}

static void start_video_node(void)
{
	start();
	camera.v4l2_dev.dev = &controller.dev;
	mutex_unlock(&camera.vb2_queue_lock);
}

static void sleep_cycle(int suspend_ret, int resume_ret)
{
	struct device *dev = &controller.dev;
	int users = camera.users, starts = upcount;

	assert(dev->pmrefs == users);
	dev->pmrefs++; /* System PM holds a reference from prepare to complete. */
	assert(fthd_pm_ops.suspend(dev) == suspend_ret);
	assert(!camera.system_suspending && !camera.vb2_queue_lock.held);
	if (!suspend_ret) {
		assert(dev->forced && camera.sleep_idle == !!users);
		check_powered_down();
		assert(fthd_pm_ops.resume(dev) == resume_ret);
		assert(camera.sleep_idle == (users && !resume_ret));
		assert(dev->suspended == (!users || resume_ret));
		check_powered_down();
	}
	dev->pmrefs--;
	assert(!dev->forced && !dev->needs_resume && !camera.vb2_queue_lock.held);
	assert(camera.users == users && dev->pmrefs == users && upcount == starts);
}

static int setup_buffers_on_handle(void)
{
	unsigned int count = 2, planes = 0, size = 0;
	struct device *allocator = NULL;
	int ret;

	assert(camera.users && controller.dev.pmrefs == camera.users);
	mutex_lock(&camera.vb2_queue_lock);
	ret = fthd_buffer_queue_setup(&camera.vb2_queue, &count, &planes, &size, &allocator);
	mutex_unlock(&camera.vb2_queue_lock);
	if (!ret) {
		assert(planes == 1 && count == 2 && size == camera.fmt.fmt.sizeimage);
		assert(allocator == &controller.dev);
	}
	assert(controller.dev.pmrefs == camera.users);
	return ret;
}

static int set_brightness(void)
{
	struct v4l2_ctrl ctrl = {
		.handler = &camera.v4l2_ctrl_handler, .id = V4L2_CID_BRIGHTNESS, .val = 123,
	};
	int ret;

	assert(controller.dev.pmrefs == camera.users);
	mutex_lock(&camera.vb2_queue_lock);
	ret = fthd_s_ctrl(&ctrl);
	mutex_unlock(&camera.vb2_queue_lock);
	assert(controller.dev.pmrefs == camera.users);
	return ret;
}

static void test_system_sleep(void)
{
	struct file first = { .priv = &camera }, second = { .priv = &camera };
	int starts;

	start_video_node();
	sleep_cycle(0, 0);
	sleep_cycle(0, 0);
	check_off();
	assert(!fthd_v4l2_open(&first));
	starts = upcount;
	sleep_cycle(0, 0);
	sleep_cycle(0, 0);
	assert(fthd_pm_ops.runtime_suspend(&controller.dev) == -EBUSY);
	assert(first.open && !setup_buffers_on_handle());
	check_active();
	assert(!set_brightness() && upcount == starts + 1);

	assert(!fthd_v4l2_open(&second));
	assert(camera.users == 2 && controller.dev.pmrefs == 2);
	sleep_cycle(0, 0);
	sleep_cycle(0, 0);
	assert(!fthd_v4l2_release(&first) && camera.sleep_idle);
	assert(second.open && !set_brightness());
	check_active();
	assert(!setup_buffers_on_handle() && upcount == starts + 2);

	/* An open on a different file may be the first hardware access. */
	sleep_cycle(0, 0);
	assert(!fthd_v4l2_open(&first) && upcount == starts + 3);
	check_active();
	sleep_cycle(0, 0);
	assert(!fthd_v4l2_release(&first) && !fthd_v4l2_release(&second));
	assert(upcount == starts + 3);
	check_off();
}

static void test_sleep_busy(void)
{
	struct file file = { .priv = &camera };
	struct vb2_queue *q = &camera.vb2_queue;
	struct vb2_buffer vb = { .vb2_queue = q };
	struct h2t_buf_ctx *ctx = &camera.h2t_bufs[FTHD_BUFFERS - 1];
	int before;

	start_video_node();
	assert(!fthd_v4l2_open(&file));
	before = posted;
	assert(fthd_pm_ops.freeze(&controller.dev) == -EBUSY);
	assert(fthd_pm_ops.poweroff(&controller.dev) == -EBUSY);
	q->num_buffers = 2;
	sleep_cycle(-EBUSY, 0);
	assert(q->num_buffers == 2);
	q->num_buffers = 0;
	q->streaming = true;
	sleep_cycle(-EBUSY, 0);
	q->streaming = false;
	q->fileio = true;
	sleep_cycle(-EBUSY, 0);
	q->fileio = false;
	q->error = true;
	sleep_cycle(-EBUSY, 0);
	assert(q->error);
	q->error = false;

	/* Check each driver-side guard independently of vb2's bookkeeping. */
	camera.stream_live = true;
	sleep_cycle(-EBUSY, 0);
	camera.stream_live = false;
	list_add(&ctx->pending, &camera.pending_frames);
	sleep_cycle(-EBUSY, 0);
	list_del(&ctx->pending);
	ctx->vb = &vb;
	sleep_cycle(-EBUSY, 0);
	assert(ctx->vb == &vb);
	ctx->vb = NULL;
	assert(file.open && posted == before && !camera.buffer_lock.held);
	check_active();

	fthd_camera_abort(&camera);
	sleep_cycle(-EBUSY, 0);
	assert(set_brightness() == -EIO && setup_buffers_on_handle() == -EIO);
	assert(!fthd_v4l2_release(&file));
	finish();
}

static void test_sleep_failures(void)
{
	struct file first = { .priv = &camera }, second = { .priv = &camera };
	struct device *dev = &controller.dev;
	int starts;

	start_video_node();
	assert(set_brightness() == -ENODEV);
	assert(!fthd_v4l2_open(&first));
	dev->suspend_error = -EIO;
	sleep_cycle(-EIO, 0);
	dev->suspend_error = 0;
	check_active();
	assert(fthd_pm_ops.runtime_suspend(dev) == -EBUSY);

	/* A failed deferred boot may be retried without closing the original fd. */
	sleep_cycle(0, 0);
	init_fault = FAIL_ISP;
	assert(set_brightness() == -EIO);
	init_fault = INIT_OK;
	check_powered_down();
	assert(camera.sleep_idle && first.open);
	sleep_cycle(0, 0);
	target = CISP_CMD_START;
	mode = DROP;
	assert(setup_buffers_on_handle() == -ETIMEDOUT);
	assert(fthd_v4l2_open(&second) == -ETIMEDOUT);
	assert(camera.sleep_idle && !second.open && camera.users == 1 && dev->pmrefs == 1);
	check_powered_down();
	mode = PASS;
	assert(!setup_buffers_on_handle());
	check_active();

	/* Firmware rejects a control after a successful deferred boot. */
	sleep_cycle(0, 0);
	mode = REJECT;
	target = CISP_CMD_CH_SCALER_BRIGHTNESS_SET;
	assert(set_brightness() == -EIO);
	check_active();
	mode = PASS;
	assert(!set_brightness());

	/* Failed PCI resume requires a fresh open, even after another sleep attempt. */
	starts = upcount;
	dev->resume_error = -EIO;
	sleep_cycle(0, -EIO);
	dev->resume_error = 0;
	sleep_cycle(-EBUSY, 0);
	assert(set_brightness() == -EIO && setup_buffers_on_handle() == -EIO);
	assert(fthd_v4l2_open(&second) == -EIO && !second.open && upcount == starts);
	assert(!fthd_v4l2_release(&first));
	check_off();
	assert(!fthd_v4l2_open(&second) && upcount == starts + 1);
	check_active();
	sleep_cycle(0, 0);
	fthd_v4l2_unregister(&camera);
	assert(set_brightness() == -ENODEV && !fthd_v4l2_release(&second));
	check_off();
}

static void test_disconnect(void)
{
	struct file first = { .priv = &camera }, second = { .priv = &camera };

	start_video_node();
	assert(!fthd_v4l2_open(&first) && !fthd_v4l2_open(&second));
	assert(camera.users == 2 && controller.dev.pmrefs == 2);
	assert(!fthd_v4l2_release(&first));
	assert(camera.users == 1 && controller.dev.pmrefs == 1);
	assert(fthd_pm_ops.runtime_suspend(&controller.dev) == -EBUSY);
	assert(!fthd_v4l2_open(&first));
	camera.vb2_queue.owner = &second;
	fthd_v4l2_unregister(&camera);
	assert(!camera.vb2_queue.owner && !camera.v4l2_dev.dev);
	finish();

	/* Both references were dropped together, even though files are open. */
	assert(!fthd_v4l2_release(&second));
	assert(fthd_v4l2_open(&second) == -ENODEV);
	assert(!fthd_v4l2_release(&first));
	assert(!first.open && !second.open && !camera.vb2_queue_lock.held);
	check_off();
}

static void test_cycles(void)
{
	const int retries = 120, shutdowns = 200;

	start();
	for (int i = 0; i < retries; i++) {
		suspend_idle();
		target = boot_commands[i % ARRAY_SIZE(boot_commands)];
		mode = i / ARRAY_SIZE(boot_commands) % 2 ? FATAL : DROP;
		assert(fthd_camera_get(&camera) == (mode == FATAL ? -ERESTARTSYS : -ETIMEDOUT));
		retry_open();
	}
	finish();

	for (int i = 0; i < shutdowns; i++) {
		int before, resets;

		start();
		mode = DROP;
		target = i % 2 ? CISP_CMD_STOP : CISP_CMD_POWER_DOWN;
		before = posted;
		resets = resetcount;
		fthd_hw_down(&camera);
		assert(posted == before + (target == CISP_CMD_STOP ? 1 : 2));
		assert(resetcount == resets + 1);
		check_off();
		finish();
	}
	printf("PASS %d wake retries and %d failed shutdowns\n", retries, shutdowns);
}

int main(void)
{
	test_acpi();
	test_sensors();
	test_ring(FW_CHAN_TYPE_OUT, 1);
	test_ring(FW_CHAN_TYPE_IN, 0);
	test_ring(FW_CHAN_TYPE_UNI_IN, 0);
	test_buffer_reply();
	test_commands();
	test_replies();
	test_irq();
	for (int dbg = 0; dbg < 2; dbg++) {
		test_recovery(DROP, -ETIMEDOUT, dbg);
		test_recovery(FATAL, -ERESTARTSYS, dbg);
		test_recovery(SIGNAL, 0, dbg);
		test_recovery(IRQ_LOSS, -EIO, dbg);
	}
	test_boot();
	test_system_sleep();
	test_sleep_busy();
	test_sleep_failures();
	puts("PASS idle handles across system sleep, busy refusal and deferred boot recovery");
	test_disconnect();
	test_cycles();
	printf("PASS ring, sensor, command, IRQ and PM recovery, %d allocations reclaimed\n",
	       reclaimed);
	return 0;
}
