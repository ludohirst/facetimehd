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
		.s2_mem_len = sizeof(sram),
		.frame_rate = 30 * 256,
		.fmt.fmt = { .width = 848, .height = 588, .pixelformat = V4L2_PIX_FMT_YUYV },
	};
	INIT_LIST_HEAD(&camera.deferred_cmds);
	INIT_LIST_HEAD(&camera.shared_allocs);
	INIT_LIST_HEAD(&camera.pending_frames);
}

static void check_active(void)
{
	assert(camera.hw_active && camera.irq_enabled && controller.master);
	assert(camera.set_file && live == 1 && list_empty(&camera.deferred_cmds));
	assert(!camera.vb2_queue.error);
}

static void check_off(void)
{
	assert(!camera.hw_active && !camera.isp_started && !camera.irq_enabled);
	assert(!controller.master && !controller.dev.pmrefs && !camera.users);
	assert(!camera.io_lock && !camera.buffer_lock.held);
	assert(!camera.set_file && !live && allocs == reclaimed);
	assert(list_empty(&camera.deferred_cmds) && list_empty(&camera.shared_allocs));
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

static void test_disconnect(void)
{
	struct file first = { .priv = &camera }, second = { .priv = &camera };

	start();
	camera.v4l2_dev.dev = &controller.dev;
	mutex_unlock(&camera.vb2_queue_lock);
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
	test_disconnect();
	test_cycles();
	printf("PASS ring, sensor, command, IRQ and PM recovery, %d allocations reclaimed\n",
	       reclaimed);
	return 0;
}
