/* SPDX-License-Identifier: GPL-2.0-only */
#include "handles.h"

#define V4L2_PIX_FMT_YUYV 1
#define V4L2_PIX_FMT_YVYU 2
#define V4L2_PIX_FMT_NV16 3
struct v4l2_ctrl { struct v4l2_ctrl_handler *handler; u32 id; int val; };
enum {
	V4L2_CID_CONTRAST, V4L2_CID_BRIGHTNESS, V4L2_CID_SATURATION, V4L2_CID_HUE,
	V4L2_CID_AUTO_WHITE_BALANCE, V4L2_CID_EXPOSURE_AUTO, V4L2_CID_EXPOSURE_AUTO_PRIORITY,
};
#define PAGE_ALIGN(n) (((n) + 4095UL) & ~4095UL)
#define min_t(t, a, b) min((t)(a), (t)(b))
#define min(a, b) ((a) < (b) ? (a) : (b))
#define max(a, b) ((a) > (b) ? (a) : (b))
#define WARN_ON WARN_ON_ONCE
#define kfree free
#define spin_lock(l) do { assert(!*(l)); *(l) = 1; } while (0)
#define spin_unlock(l) do { assert(*(l)); *(l) = 0; } while (0)
#define spin_lock_irq spin_lock
#define spin_unlock_irq spin_unlock
#define msecs_to_jiffies(ms) (ms)
#define msleep(ms) ((void)(ms))
#define usleep_range(min_us, max_us) assert((min_us) <= (max_us))
#define mdelay msleep
#define wmb() ((void)0)
#define pr_info(...) ((void)0)
#define pr_debug(...) do { if (0) printf(__VA_ARGS__); } while (0)
#define dev_info(dev, ...) ((void)0)
#define print_hex_dump_bytes(...) ((void)0)
#define pci_write_config_dword(...) ((void)0)
#define fthd_irq_uninstall(d) assert(!(d)->irq_enabled)
#define fthd_hw_deinit(d) assert(!live)
#define fthd_buffer_exit(d) ((void)0)
#define fthd_pci_release_mem(d) ((void)0)
#define pci_disable_msi(p) ((void)0)
#define pci_disable_device(p) assert(!(p)->master)
#define sharedmalloc_handler(...) (abort(), -1)
#define terminal_handler(...) (abort(), -1)

static struct fthd_private camera;
static struct pci_dev controller;
static struct fw_channel io, debug, *channels[] = { &io, &debug };
#define TEST_RING_SOURCE 2
static unsigned int mem_reads;
static int upcount, resetcount, camera_queries, posted, waits;
static int live, allocs, reclaimed;
static enum init_fault { INIT_OK, FAIL_PCI, FAIL_BUFFER, FAIL_ISP } init_fault;
static enum mode {
	PASS, DROP, SIGNAL, FATAL, REJECT, IRQ_LOSS, END_OFFSET, WRAP_OFFSET, LONG_OFFSET
} mode;
static int target;
static u32 sensor_count, last_doorbell, last_addr, power_reg, irq_status;
static bool signal_pending, stuck_irq, no_calibration, allocation_failure;

#define atomic_xchg(n, value) ({ int old = *(n); *(n) = (value); old; })
#define video_unregister_device(dev) assert(camera.vb2_queue_lock.held)
#define v4l2_device_unregister(vdev) ((vdev)->dev = NULL)

/* Runtime resume errors stick on the older cores. get_sync also takes a
 * reference on failure, which the driver's compatibility helper must drop.
 */
struct dev_pm_ops {
	int (*suspend)(struct device *);
	int (*resume)(struct device *);
	int (*freeze)(struct device *);
	int (*thaw)(struct device *);
	int (*poweroff)(struct device *);
	int (*restore)(struct device *);
	int (*runtime_suspend)(struct device *);
	int (*runtime_resume)(struct device *);
};
static const struct dev_pm_ops fthd_pm_ops;
#define CONFIG_PM_SLEEP 1
#define SET_RUNTIME_PM_OPS(s, r, i) .runtime_suspend = s, .runtime_resume = r,
#define dev_get_drvdata(d) ((d)->drvdata)

/* The PM core holds one extra reference during a system sleep transition.
 * A camera with no other users can stay runtime-suspended across wake.
 */
static int pm_runtime_force_suspend(struct device *dev)
{
	int ret = 0;

	assert(!dev->forced);
	dev->forced = true;
	if (dev->suspended)
		return 0;
	ret = dev->suspend_error ?: fthd_pm_ops.runtime_suspend(dev);
	if (ret) {
		dev->forced = false;
		return ret;
	}
	dev->needs_resume = dev->pmrefs > 1;
	dev->suspended = !dev->needs_resume || LINUX_VERSION_CODE < KERNEL_VERSION(7, 3, 0);
	return 0;
}

static int pm_runtime_force_resume(struct device *dev)
{
	int ret = 0;

	assert(dev->forced);
	if (dev->needs_resume) {
		ret = dev->resume_error;
		if (!ret && fthd_pm_ops.runtime_resume)
			ret = fthd_pm_ops.runtime_resume(dev);
		dev->suspended = ret != 0;
	}
	dev->forced = dev->needs_resume = false;
	return ret;
}

int pm_runtime_resume_and_get(struct device *dev)
{
	assert(!dev->forced);
	if (dev->pmerr)
		return -EINVAL;
	if (dev->suspended && fthd_pm_ops.runtime_resume) {
		int ret = fthd_pm_ops.runtime_resume(dev);

		if (ret) {
#if LINUX_VERSION_CODE < KERNEL_VERSION(7, 3, 0)
			dev->pmerr = ret;
#endif
			return ret;
		}
	}
	dev->suspended = false;
	dev->pmrefs++;
	return 0;
}

int pm_runtime_get_sync(struct device *dev)
{
	bool active = !dev->suspended;
	int ret = pm_runtime_resume_and_get(dev);

	if (ret < 0)
		dev->pmrefs++;
	return ret < 0 ? ret : active;
}

/* Slot zero holds both rings. Each remaining page represents one ISP object. */
#define SLOT_SIZE 4096
static struct isp_mem_obj *pool[16];
static u8 sram[ARRAY_SIZE(pool) * SLOT_SIZE];

struct isp_mem_obj *isp_mem_create(struct fthd_private *d, unsigned int type,
				   resource_size_t size)
{
	assert(size && size <= SLOT_SIZE);
	if (allocation_failure)
		return NULL;
	for (unsigned int i = 1; i < ARRAY_SIZE(pool); i++) {
		struct isp_mem_obj *obj;

		if (pool[i])
			continue;
		obj = calloc(1, sizeof(*obj));
		assert(obj);
		obj->type = type;
		obj->size = size;
		obj->offset = i * SLOT_SIZE;
		INIT_LIST_HEAD(&obj->link);
		memset(sram + obj->offset, 0xaa, size);
		live++;
		allocs++;
		return pool[i] = obj;
	}
	return NULL;
}

int isp_mem_destroy(struct isp_mem_obj *obj)
{
	if (obj) {
		unsigned int slot = obj->offset / SLOT_SIZE;

		assert(live && slot < ARRAY_SIZE(pool) && pool[slot] == obj);
		assert(list_empty(&obj->link));
		pool[slot] = NULL;
		free(obj);
		live--;
		reclaimed++;
	}
	return 0;
}

static void *memory(u32 offset, size_t len)
{
	assert(offset < sizeof(sram) && len <= sizeof(sram) - offset);
	if (offset >= SLOT_SIZE) {
		struct isp_mem_obj *obj = pool[offset / SLOT_SIZE];

		assert(obj && offset + len <= obj->offset + obj->size);
	}
	return sram + offset;
}

#define FTHD_S2_MEMCPY_TOIO(off, src, n) memcpy(memory(off, n), src, n)
#define FTHD_S2_MEMCPY_FROMIO(dst, off, n) memcpy(dst, memory(off, n), n)
#define FTHD_S2_MEM_WRITE write32
#define FTHD_S2_MEM_READ read32

static void write32(u32 value, u32 offset)
{
	FTHD_S2_MEMCPY_TOIO(offset, &value, sizeof(value));
}

static u32 read32(u32 offset)
{
	u32 value;

	mem_reads++;
	FTHD_S2_MEMCPY_FROMIO(&value, offset, sizeof(value));
	return value;
}

static int fthd_pci_init(struct fthd_private *d)
{
	upcount++;
	if (init_fault == FAIL_PCI)
		return -EIO;
	d->pdev->master = true;
	return 0;
}

int fthd_buffer_init(struct fthd_private *d)
{
	return init_fault == FAIL_BUFFER ? -ENOMEM : 0;
}

static int fthd_hw_init(struct fthd_private *d)
{
	assert(!live);
	memset(sram, 0, sizeof(sram));
	power_reg = 0;
	d->isp_started = true;
	if (init_fault == FAIL_ISP)
		return -EIO;
	io = (struct fw_channel){ .size = 4, .offset = 64, .name = "IO" };
	debug = (struct fw_channel){ .size = 4, .source = 1, .offset = 512, .name = "DEBUG" };
	d->channel_io = &io;
	d->channel_debug = &debug;
	d->channels = channels;
	d->num_channels = ARRAY_SIZE(channels);
	fthd_channel_ringbuf_init(d, &io);
	fthd_channel_ringbuf_init(d, &debug);
	d->irq_enabled = true;
	return 0;
}

static void isp_free_channel_info(struct fthd_private *d)
{
	d->num_channels = 0;
	d->channel_io = d->channel_debug = NULL;
	d->channels = NULL;
}

static void ack(u32 entry, u32 addr, bool reject)
{
	struct isp_cmd_hdr hdr;
	u32 payload = addr + sizeof(hdr);

	FTHD_S2_MEMCPY_FROMIO(&hdr, addr, sizeof(hdr));
	hdr.status = reject;
	FTHD_S2_MEMCPY_TOIO(addr, &hdr, sizeof(hdr));
	if (hdr.opcode == CISP_CMD_CH_INFO_GET) {
		struct isp_cmd_channel_info info = {
			.sensor_count = sensor_count, .sensorid0 = 5, .sensorid1 = 0x9774
		};
		FTHD_S2_MEMCPY_TOIO(payload, &info, sizeof(info));
	} else if (hdr.opcode == CISP_CMD_CH_CAMERA_CONFIG_GET) {
		struct isp_cmd_channel_camera_config config = { .data = { 0x50, 3, 0x4c, 2 } };

		assert(read32(payload + offsetof(struct isp_cmd_channel_camera_config, channel)) == 0);
		camera_queries++;
		FTHD_S2_MEMCPY_TOIO(payload, &config, sizeof(config));
	}
	write32(addr | 1, entry + FTHD_RINGBUF_ADDRESS_FLAGS);
	write32(0, entry + FTHD_RINGBUF_RESPONSE_SIZE);
}

static void doorbell(u32 value)
{
	struct fw_channel *chan = value == 0x10 ? &io : &debug;
	u32 slot = (chan->ringbuf.idx + chan->size - 1) % chan->size;
	struct isp_cmd_hdr hdr;

	assert(chan->lock && camera.io_lock && camera.irq_enabled);
	last_doorbell = get_entry_addr(&camera, chan, slot);
	last_addr = read32(last_doorbell + FTHD_RINGBUF_ADDRESS_FLAGS);
	FTHD_S2_MEMCPY_FROMIO(&hdr, last_addr, sizeof(hdr));
	posted++;
	enum mode action = target < 0 || hdr.opcode == target ? mode : PASS;

	if (chan == &io && hdr.opcode == CISP_CMD_POWER_DOWN) {
		if (action == PASS)
			power_reg = 0x8042006;
		return;
	}
	if (action == DROP)
		return;
	if (action == SIGNAL || action == FATAL) {
		signal_pending = true;
		return;
	}
	if (action == IRQ_LOSS) {
		camera.irq_enabled = false;
		controller.master = false;
		return;
	}
	ack(last_doorbell, last_addr, action == REJECT);
	if (action == END_OFFSET)
		write32(sizeof(sram) - 4 + 1, last_doorbell);
	if (action == WRAP_OFFSET)
		write32(UINT32_MAX, last_doorbell);
	if (action == LONG_OFFSET)
		write32(sizeof(sram) + 1, last_doorbell);
}

static void FTHD_ISP_REG_WRITE(u32 value, u32 reg)
{
	switch (reg) {
	case ISP_REG_41020:
		if (value == (0x10 << TEST_RING_SOURCE))
			posted++; /* The test ring has no firmware responder. */
		else
			doorbell(value);
		break;
	case ISP_IRQ_CLEAR:
		if (!stuck_irq)
			irq_status &= ~value;
		break;
	case 0xc3000:
		power_reg = value;
		break;
	case ISP_REG_40004:
		assert(!controller.master && !camera.irq_enabled && !value);
		resetcount++;
		break;
	}
}

static u32 FTHD_ISP_REG_READ(u32 reg)
{
	return reg == ISP_IRQ_STATUS ? irq_status : power_reg;
}

#define ERESTARTSYS 512
#define wait_event_killable_timeout(wq, ready, timeout) wait_model(ready, timeout)
static long wait_model(bool ready, int timeout)
{
	assert(!camera.io_lock && !io.lock && !debug.lock);
	assert(timeout == (last_doorbell >= debug.offset ? 20000 : 2000));
	waits++;
	if (signal_pending) {
		signal_pending = false;
		if (mode == FATAL)
			return -ERESTARTSYS;
		ack(last_doorbell, last_addr, false);
		return 1;
	}
	return ready;
}

struct firmware { size_t size; u8 data[32]; };
static const struct firmware calibration = { .size = 32 };
#define dmi_get_system_info(which) NULL
#define request_firmware(fw, name, dev) (no_calibration ? -ENOENT : (*(fw) = &calibration, 0))
#define release_firmware(fw) ((void)0)

typedef int acpi_status;
typedef struct device *acpi_handle;
union acpi_object {
	int type;
	struct { int type; unsigned long value; } integer;
};
struct acpi_object_list { int count; union acpi_object *pointer; };
struct acpi_buffer { long long length; void *pointer; };
#define ACPI_ALLOCATE_BUFFER (-1)
#define ACPI_TYPE_INTEGER 1
#define ACPI_HANDLE(d) (d)
#define ACPI_FAILURE(r) ((r) != 0)
static int acpi_action;

static int acpi_evaluate_object(acpi_handle h, const char *name,
				struct acpi_object_list *args, struct acpi_buffer *buf)
{
	assert(h == &controller.dev && !strcmp(name, "CMPE"));
	assert(args->count == 1 && args->pointer->integer.value == 1);
	if (acpi_action == 1)
		return -EIO;
	if (acpi_action == 2) {
		buf->length = 0;
		return 0;
	}
	union acpi_object *result = calloc(1, sizeof(*result));

	assert(result);
	result->type = acpi_action == 3 ? 2 : ACPI_TYPE_INTEGER;
	result->integer.value = acpi_action == 4;
	buf->pointer = result;
	buf->length = sizeof(*result);
	return 0;
}
