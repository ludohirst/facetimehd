/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * FacetimeHD camera driver
 *
 * Copyright (C) 2014 Patrik Jakobsson (patrik.r.jakobsson@gmail.com)
 *
 */

#include <linux/delay.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/version.h>
#if LINUX_VERSION_CODE < KERNEL_VERSION(5,4,0)
#include <linux/pci-aspm.h>
#endif
#include <linux/io.h>
#include <linux/interrupt.h>
#include <linux/workqueue.h>
#include <linux/spinlock.h>
#include <linux/sched.h>
#include <linux/wait.h>
#include <linux/videodev2.h>
#include <linux/pm_runtime.h>
#include "fthd_drv.h"
#include "fthd_hw.h"
#include "fthd_isp.h"
#include "fthd_ringbuf.h"
#include "fthd_buffer.h"
#include "fthd_v4l2.h"
#include "fthd_debugfs.h"

static void fthd_pci_release_mem(struct fthd_private *dev_priv)
{
	if (dev_priv->s2_io) {
		iounmap(dev_priv->s2_io);
		dev_priv->s2_io = NULL;
	}
	if (dev_priv->s2_mem) {
		iounmap(dev_priv->s2_mem);
		dev_priv->s2_mem = NULL;
	}
	if (dev_priv->isp_io) {
		iounmap(dev_priv->isp_io);
		dev_priv->isp_io = NULL;
	}

	pci_release_region(dev_priv->pdev, FTHD_PCI_S2_IO);
	pci_release_region(dev_priv->pdev, FTHD_PCI_S2_MEM);
	pci_release_region(dev_priv->pdev, FTHD_PCI_ISP_IO);
}

static int fthd_pci_reserve_mem(struct fthd_private *dev_priv)
{
	unsigned long start;
	unsigned long len;
	int ret;

	/* Reserve resources */
	ret = pci_request_region(dev_priv->pdev, FTHD_PCI_S2_IO, "S2 IO");
	if (ret) {
		dev_err(&dev_priv->pdev->dev, "Failed to request S2 IO\n");
		return ret;
	}

	ret = pci_request_region(dev_priv->pdev, FTHD_PCI_ISP_IO, "ISP IO");
	if (ret) {
		dev_err(&dev_priv->pdev->dev, "Failed to request ISP IO\n");
		pci_release_region(dev_priv->pdev, FTHD_PCI_S2_IO);
		return ret;
	}

	ret = pci_request_region(dev_priv->pdev, FTHD_PCI_S2_MEM, "S2 MEM");
	if (ret) {
		pci_release_region(dev_priv->pdev, FTHD_PCI_ISP_IO);
		pci_release_region(dev_priv->pdev, FTHD_PCI_S2_IO);
		return ret;
	}

	/* S2 IO */
	start = pci_resource_start(dev_priv->pdev, FTHD_PCI_S2_IO);
	len = pci_resource_len(dev_priv->pdev, FTHD_PCI_S2_IO);
	dev_priv->s2_io = ioremap(start, len);
	dev_priv->s2_io_len = len;

	/* S2 MEM */
	start = pci_resource_start(dev_priv->pdev, FTHD_PCI_S2_MEM);
	len = pci_resource_len(dev_priv->pdev, FTHD_PCI_S2_MEM);
	dev_priv->s2_mem = ioremap(start, len);
	dev_priv->s2_mem_len = len;

	/* ISP IO */
	start = pci_resource_start(dev_priv->pdev, FTHD_PCI_ISP_IO);
	len = pci_resource_len(dev_priv->pdev, FTHD_PCI_ISP_IO);
	dev_priv->isp_io = ioremap(start, len);
	dev_priv->isp_io_len = len;

	if (!dev_priv->s2_io || !dev_priv->s2_mem || !dev_priv->isp_io) {
		dev_err(&dev_priv->pdev->dev, "Failed to map PCI resources\n");
		fthd_pci_release_mem(dev_priv);
		return -ENOMEM;
	}

	pr_debug("Allocated S2 regs (BAR %d). %u bytes at 0x%p\n",
		 FTHD_PCI_S2_IO, dev_priv->s2_io_len, dev_priv->s2_io);

	pr_debug("Allocated S2 mem (BAR %d). %u bytes at 0x%p\n",
		 FTHD_PCI_S2_MEM, dev_priv->s2_mem_len, dev_priv->s2_mem);

	pr_debug("Allocated ISP regs (BAR %d). %u bytes at 0x%p\n",
		 FTHD_PCI_ISP_IO, dev_priv->isp_io_len, dev_priv->isp_io);

	return 0;
}

/* The firmware expects 64 bytes of headroom before the returned address. */
#define FTHD_SHARED_HEADER_SIZE 64

static int sharedmalloc_handler(struct fthd_private *dev_priv,
				struct fw_channel *chan, u32 entry)
{
	struct isp_mem_obj *obj;
	u32 size, address;
	int ret;

	address = FTHD_S2_MEM_READ(entry + FTHD_RINGBUF_ADDRESS_FLAGS) & ~3U;
	if (address) {
		/* Only the IRQ worker owns this list until teardown drains it. */
		list_for_each_entry(obj, &dev_priv->shared_allocs, link) {
			if (obj->offset + FTHD_SHARED_HEADER_SIZE != address)
				continue;
			list_del(&obj->link);
			isp_mem_destroy(obj);
			return fthd_channel_ringbuf_send(dev_priv, chan, 0, 0, 0, NULL);
		}
		return -EINVAL;
	}

	size = FTHD_S2_MEM_READ(entry + FTHD_RINGBUF_REQUEST_SIZE);
	if (!size || size > U32_MAX - FTHD_SHARED_HEADER_SIZE)
		return -EINVAL;
	obj = isp_mem_create(dev_priv, FTHD_MEM_SHAREDMALLOC,
			     size + FTHD_SHARED_HEADER_SIZE);
	if (!obj)
		return -ENOMEM;

	ret = fthd_channel_ringbuf_send(dev_priv, chan,
					obj->offset + FTHD_SHARED_HEADER_SIZE,
					0, 0, NULL);
	if (ret)
		isp_mem_destroy(obj);
	else
		list_add(&obj->link, &dev_priv->shared_allocs);
	return ret;
}

static int terminal_handler(struct fthd_private *dev_priv,
			    struct fw_channel *chan, u32 entry)
{
	u32 size, address;
	char buf[512];

	size = FTHD_S2_MEM_READ(entry + FTHD_RINGBUF_REQUEST_SIZE);
	address = FTHD_S2_MEM_READ(entry + FTHD_RINGBUF_ADDRESS_FLAGS) & ~3U;
	if (address && size) {
		size = min_t(u32, size, sizeof(buf));
		if (address > dev_priv->s2_mem_len ||
		    size > dev_priv->s2_mem_len - address)
			return -EINVAL;
		FTHD_S2_MEMCPY_FROMIO(buf, address, size);
		pr_info("FWMSG: %.*s", size, buf);
	}

	return fthd_channel_ringbuf_send(dev_priv, chan, 0, 0, 0, NULL);
}

static int buf_t2h_handler(struct fthd_private *dev_priv,
			   struct fw_channel *chan, u32 entry)
{
	u32 response_size, address, offset;

	response_size = FTHD_S2_MEM_READ(entry + FTHD_RINGBUF_RESPONSE_SIZE);
	address = FTHD_S2_MEM_READ(entry + FTHD_RINGBUF_ADDRESS_FLAGS);
	offset = address & ~3U;
	/* A return packet contains one fixed-size descriptor list. */
	if ((address & 1) || offset > dev_priv->s2_mem_len ||
	    sizeof(struct dma_descriptor_list) > dev_priv->s2_mem_len - offset)
		return -EINVAL;

	if (fthd_buffer_return_handler(dev_priv, offset))
		return -EINVAL;
	return fthd_channel_ringbuf_send(dev_priv, chan,
					 (response_size & 0x10000000) ? address : 0,
					 0, 0x80000000, NULL);
}

static int fthd_handle_irq(struct fthd_private *dev_priv, struct fw_channel *chan)
{
	u32 entry, i;
	int ret;

	if (chan == dev_priv->channel_io || chan == dev_priv->channel_buf_h2t ||
	    chan == dev_priv->channel_debug) {
		wake_up(&chan->wq);
		return 0;
	}

	/* Process at most a full ring per pass, even if the ISP refills it. */
	for (i = 0; i < chan->size; i++) {
		if (!READ_ONCE(dev_priv->irq_enabled))
			break;
		entry = fthd_channel_ringbuf_receive(dev_priv, chan);
		if (entry == (u32)-1)
			break;
		if (chan == dev_priv->channel_shared_malloc)
			ret = sharedmalloc_handler(dev_priv, chan, entry);
		else if (chan == dev_priv->channel_terminal)
			ret = terminal_handler(dev_priv, chan, entry);
		else if (chan == dev_priv->channel_buf_t2h)
			ret = buf_t2h_handler(dev_priv, chan, entry);
		else if (chan == dev_priv->channel_io_t2h)
			ret = fthd_channel_ringbuf_send(dev_priv, chan, 0, 0, 0, NULL);
		else
			break;
		if (ret)
			return ret;
	}
	return 0;
}

void fthd_camera_abort(struct fthd_private *dev_priv)
{
	int i;

	fthd_irq_disable(dev_priv);
	pci_clear_master(dev_priv->pdev);
	for (i = 0; i < dev_priv->num_channels; i++)
		wake_up_all(&dev_priv->channels[i]->wq);
	mutex_lock(&dev_priv->buffer_lock);
	if (dev_priv->stream_live)
		vb2_queue_error(&dev_priv->vb2_queue);
	mutex_unlock(&dev_priv->buffer_lock);
}

static void fthd_irq_uninstall(struct fthd_private *dev_priv)
{
	free_irq(dev_priv->pdev->irq, dev_priv);
	/* The handler can no longer queue work. */
	cancel_work_sync(&dev_priv->irq_work);
}

static void fthd_irq_work(struct work_struct *work)
{
	struct fthd_private *dev_priv = container_of(work, struct fthd_private, irq_work);
	struct fw_channel *chan;
	u32 pending;
	int i, loops, ret;

	for (loops = 0; loops < 500; loops++) {
		spin_lock_irq(&dev_priv->io_lock);
		if (!dev_priv->irq_enabled) {
			spin_unlock_irq(&dev_priv->io_lock);
			return;
		}
		pending = FTHD_ISP_REG_READ(ISP_IRQ_STATUS);
		if (!(pending & 0xf0)) {
			/* Serialize rearming with the mask during teardown. */
			pci_write_config_dword(dev_priv->pdev, 0x94, 0x200);
			spin_unlock_irq(&dev_priv->io_lock);
			return;
		}

		pci_write_config_dword(dev_priv->pdev, 0x94, 0);
		FTHD_ISP_REG_WRITE(pending, ISP_IRQ_CLEAR);
		pci_write_config_dword(dev_priv->pdev, 0x90, 0x200);
		spin_unlock_irq(&dev_priv->io_lock);

		for (i = 0; i < dev_priv->num_channels; i++) {
			chan = dev_priv->channels[i];
			if (!((0x10 << chan->source) & pending))
				continue;
			ret = fthd_handle_irq(dev_priv, chan);
			if (ret) {
				dev_err(&dev_priv->pdev->dev,
					"Failed to service %s (%d)\n", chan->name, ret);
				goto abort;
			}
		}
	}

	dev_err(&dev_priv->pdev->dev, "Stuck camera interrupt\n");
abort:
	/* Only teardown may free the IRQ and wait for this worker. */
	fthd_camera_abort(dev_priv);
}

static irqreturn_t fthd_irq_handler(int irq, void *arg)
{
	struct fthd_private *dev_priv = arg;
	u32 pending = 0;
	unsigned long flags;

	spin_lock_irqsave(&dev_priv->io_lock, flags);
	if (dev_priv->irq_enabled)
		pending = FTHD_ISP_REG_READ(ISP_IRQ_STATUS);
	spin_unlock_irqrestore(&dev_priv->io_lock, flags);

	if (!(pending & 0xf0))
		return IRQ_NONE;

	schedule_work(&dev_priv->irq_work);
	return IRQ_HANDLED;
}

static int fthd_irq_install(struct fthd_private *dev_priv)
{
	int ret;

	ret = request_irq(dev_priv->pdev->irq, fthd_irq_handler, IRQF_SHARED,
			  KBUILD_MODNAME, (void *)dev_priv);

	if (ret)
		dev_err(&dev_priv->pdev->dev, "Failed to request IRQ\n");

	return ret;
}

static int fthd_pci_set_dma_mask(struct fthd_private *dev_priv,
				 unsigned int mask)
{
	int ret;

	ret = dma_set_mask_and_coherent(&dev_priv->pdev->dev, DMA_BIT_MASK(mask));
	if (ret) {
		dev_err(&dev_priv->pdev->dev, "Failed to set %u pci dma mask\n",
			mask);
		return ret;
	}

	dev_priv->dma_mask = mask;

	return 0;
}

static void fthd_stop_firmware(struct fthd_private *dev_priv)
{
	int ret;

	/* A failed transport cannot complete another command. */
	if (!READ_ONCE(dev_priv->irq_enabled))
		return;

	ret = fthd_isp_cmd_stop(dev_priv);
	if (ret) {
		dev_warn(&dev_priv->pdev->dev,
			 "Firmware stop failed (%d), forcing ISP reset\n", ret);
		return;
	}

	ret = isp_powerdown(dev_priv);
	if (ret)
		dev_warn(&dev_priv->pdev->dev,
			 "Firmware power down failed (%d), forcing ISP reset\n", ret);
}

/* Runtime-PM idle delay: power the camera hardware down this many ms after
 * the last V4L2 handle closes.  Short enough to save power between uses, long
 * enough not to thrash when an app quickly reopens the device. */
#define FTHD_AUTOSUSPEND_DELAY_MS 2000

/* Hardware bring-up / tear-down, split out of probe()/remove() so runtime PM
 * can power the camera down and back up while the /dev/video0 node and
 * dev_priv stay registered. */
static int fthd_hw_up(struct fthd_private *dev_priv);
static void fthd_hw_down(struct fthd_private *dev_priv);

/* A resume attempt before removal or shutdown may have failed. */
static void fthd_pci_teardown(struct pci_dev *pdev, struct fthd_private *dev_priv)
{
	/* Drain debugfs users before dropping their driver data. */
	fthd_debugfs_exit(dev_priv);
	fthd_v4l2_unregister(dev_priv);
	pci_set_drvdata(pdev, NULL);
	fthd_hw_down(dev_priv);
	v4l2_device_put(&dev_priv->v4l2_dev);
}

static void fthd_pci_remove(struct pci_dev *pdev)
{
	struct fthd_private *dev_priv;

	dev_priv = pci_get_drvdata(pdev);
	if (!dev_priv)
		return;

	/* Balance the reference dropped in probe, even if resume failed. */
	pm_runtime_get_noresume(&pdev->dev);
	pm_runtime_dont_use_autosuspend(&pdev->dev);

	fthd_pci_teardown(pdev, dev_priv);
}

static void fthd_pci_shutdown(struct pci_dev *pdev)
{
	struct fthd_private *dev_priv;

	dev_priv = pci_get_drvdata(pdev);
	if (!dev_priv)
		return;

	/* get_sync holds a reference even when the resume fails. */
	if (pm_runtime_get_sync(&pdev->dev) < 0)
		dev_warn(&pdev->dev, "Could not resume camera for shutdown\n");
	pm_runtime_dont_use_autosuspend(&pdev->dev);

	fthd_pci_teardown(pdev, dev_priv);
}

static int fthd_pci_init(struct fthd_private *dev_priv)
{
	struct pci_dev *pdev = dev_priv->pdev;
	int ret;


	ret = pci_enable_device(pdev);
	if (ret) {
		dev_err(&pdev->dev, "Failed to enable device\n");
		return ret;
	}

	/* ASPM must be disabled on the device or it hangs while streaming */
	pci_disable_link_state(pdev, PCIE_LINK_STATE_L0S | PCIE_LINK_STATE_L1 |
			       PCIE_LINK_STATE_CLKPM);

	ret = fthd_pci_reserve_mem(dev_priv);
	if (ret)
		goto fail_enable;

	ret = pci_enable_msi(pdev);
	if (ret) {
		dev_err(&pdev->dev, "Failed to enable MSI\n");
		goto fail_reserve;
	}

	ret = fthd_irq_install(dev_priv);
	if (ret)
		goto fail_msi;

	ret = fthd_pci_set_dma_mask(dev_priv, 64);
	if (ret)
		ret = fthd_pci_set_dma_mask(dev_priv, 32);

	if (ret)
		goto fail_irq;

	dev_info(&pdev->dev, "Setting %ubit DMA mask\n", dev_priv->dma_mask);
#if LINUX_VERSION_CODE < KERNEL_VERSION(5,18,0)
	pci_set_consistent_dma_mask(pdev, DMA_BIT_MASK(dev_priv->dma_mask));
#else
	dma_set_coherent_mask(&pdev->dev, DMA_BIT_MASK(dev_priv->dma_mask));
#endif

	pci_set_master(pdev);
	return 0;

fail_irq:
	fthd_irq_uninstall(dev_priv);
fail_msi:
	pci_disable_msi(pdev);
fail_reserve:
	fthd_pci_release_mem(dev_priv);
fail_enable:
	pci_disable_device(pdev);
	return ret;
}

static int fthd_firmware_start(struct fthd_private *dev_priv)
{
	int ret;

	ret = fthd_isp_cmd_start(dev_priv);
	if (ret)
		return ret;

	ret = fthd_isp_cmd_print_enable(dev_priv, 1);
	if (ret)
		return ret;

	ret = fthd_isp_cmd_camera_config(dev_priv);
	if (ret)
		return ret;

	ret = fthd_isp_cmd_channel_info(dev_priv);
	if (ret)
		return ret;

	/* V4L2 can fall back to a default size while the command ring works. */
	ret = fthd_isp_cmd_channel_camera_config(dev_priv);
	if (ret && !READ_ONCE(dev_priv->irq_enabled))
		return ret;

	return fthd_isp_cmd_set_loadfile(dev_priv);
}

/* Shared by failed bring-up and normal suspend after PCI setup. */
static void fthd_hw_release(struct fthd_private *dev_priv)
{
	struct pci_dev *pdev = dev_priv->pdev;

	if (dev_priv->isp_started)
		fthd_irq_disable(dev_priv);
	fthd_irq_uninstall(dev_priv);

	/* Quiesce DMA and reset the ISP even when firmware did not respond. */
	pci_clear_master(pdev);
	if (dev_priv->isp_started) {
		isp_uninit(dev_priv);
		fthd_hw_deinit(dev_priv);
		dev_priv->isp_started = false;
	} else {
		isp_release_resources(dev_priv);
	}
	fthd_buffer_exit(dev_priv);
	pci_disable_msi(pdev);
	fthd_pci_release_mem(dev_priv);
	pci_disable_device(pdev);
}

/* Probe discovers the sensor. Subsequent starts run with a PM reference. */
static int fthd_hw_up(struct fthd_private *dev_priv)
{
	int ret;

	ret = fthd_pci_init(dev_priv);
	if (ret)
		return ret;

	ret = fthd_buffer_init(dev_priv);
	if (ret)
		goto fail;

	ret = fthd_hw_init(dev_priv);
	if (ret)
		goto fail;

	ret = fthd_firmware_start(dev_priv);
	if (ret)
		goto fail;
	if (!READ_ONCE(dev_priv->irq_enabled)) {
		ret = -EIO;
		goto fail;
	}

	dev_priv->hw_active = true;
	return 0;

fail:
	fthd_hw_release(dev_priv);
	return ret;
}

/* Only a completed bring-up can accept firmware stop commands. */
static void fthd_hw_down(struct fthd_private *dev_priv)
{
	if (!dev_priv->hw_active)
		return;

	dev_priv->hw_active = false;
	fthd_stop_firmware(dev_priv);
	fthd_hw_release(dev_priv);
}

/* The caller already owns a PM reference. PCI restores D0, but the ISP
 * stays off until the first hardware access, including on a retained fd.
 */
int fthd_camera_ready(struct fthd_private *dev_priv)
{
	int ret;

	lockdep_assert_held(&dev_priv->vb2_queue_lock);
	if (dev_priv->hw_active && READ_ONCE(dev_priv->irq_enabled))
		return 0;

	if (atomic_read(&dev_priv->users)) {
		/* Never reset a stalled transport under live buffers. */
		if (!dev_priv->sleep_idle || dev_priv->hw_active)
			return -EIO;
	} else {
		fthd_hw_down(dev_priv);
		if (dev_priv->vb2_queue.error)
			vb2_queue_release(&dev_priv->vb2_queue);
	}
	ret = fthd_hw_up(dev_priv);
	if (!ret)
		dev_priv->sleep_idle = false;
	return ret;
}

int fthd_camera_get(struct fthd_private *dev_priv)
{
	struct device *dev = &dev_priv->pdev->dev;
	int ret;

	lockdep_assert_held(&dev_priv->vb2_queue_lock);
	ret = fthd_pm_resume_and_get(dev);
	if (ret < 0)
		return ret;

	ret = fthd_camera_ready(dev_priv);
	if (ret) {
		pm_runtime_mark_last_busy(dev);
		pm_runtime_put_autosuspend(dev);
	}
	return ret;
}

static int fthd_pci_probe(struct pci_dev *pdev,
			  const struct pci_device_id *entry)
{
	struct fthd_private *dev_priv;
	int ret;

	dev_info(&pdev->dev, "Found FaceTime HD camera with device id: %x\n",
		 pdev->device);

	dev_priv = kzalloc(sizeof(struct fthd_private), GFP_KERNEL);
	if (!dev_priv) {
		dev_err(&pdev->dev, "Failed to allocate memory\n");
		return -ENOMEM;
	}

	dev_priv->ddr_model = 4;
	dev_priv->ddr_speed = 450;
	dev_priv->frame_rate = FTHD_FRAME_RATE_MAX;

	spin_lock_init(&dev_priv->io_lock);
	mutex_init(&dev_priv->vb2_queue_lock);

	mutex_init(&dev_priv->buffer_lock);
	atomic_set(&dev_priv->users, 0);
	INIT_LIST_HEAD(&dev_priv->pending_frames);
	INIT_LIST_HEAD(&dev_priv->shared_allocs);
	INIT_LIST_HEAD(&dev_priv->deferred_cmds);
	INIT_WORK(&dev_priv->irq_work, fthd_irq_work);

	dev_priv->pdev = pdev;
	pci_set_drvdata(pdev, dev_priv);

	ret = fthd_hw_up(dev_priv);
	if (ret)
		goto fail_free;

	ret = fthd_v4l2_register(dev_priv);
	if (ret)
		goto fail_hw;

	ret = fthd_debugfs_init(dev_priv);
	if (ret)
		goto fail_v4l2;

	/* The camera is powered up now.  The PCI core enables runtime PM and
	 * holds a reference across probe; release it so the device can
	 * autosuspend (fthd_hw_down) once no V4L2 handle has been open for the
	 * idle delay.  fthd_v4l2_open() resumes it on demand. */
	pm_runtime_set_autosuspend_delay(&pdev->dev, FTHD_AUTOSUSPEND_DELAY_MS);
	pm_runtime_use_autosuspend(&pdev->dev);
	pm_runtime_mark_last_busy(&pdev->dev);
	pm_runtime_put_autosuspend(&pdev->dev);

	return 0;

fail_v4l2:
	fthd_pci_teardown(pdev, dev_priv);
	return ret;
fail_hw:
	fthd_hw_down(dev_priv);
fail_free:
	pci_set_drvdata(pdev, NULL);
	kfree(dev_priv);
	return ret;
}

#ifdef CONFIG_PM
static int fthd_runtime_suspend(struct device *dev)
{
	struct fthd_private *dev_priv = dev_get_drvdata(dev);

	if (!dev_priv)
		return 0;

	if (atomic_read(&dev_priv->users)) {
		if (!dev_priv->system_suspending)
			return -EBUSY;
		dev_priv->sleep_idle = true;
	}

	fthd_hw_down(dev_priv);

	return 0;
}

#ifdef CONFIG_PM_SLEEP
static bool fthd_handles_idle(struct fthd_private *dev_priv)
{
	struct vb2_queue *q = &dev_priv->vb2_queue;
	bool idle;
	int i;

	lockdep_assert_held(&dev_priv->vb2_queue_lock);
	/* QBUF installs ISP descriptors before STREAMON. They can survive
	 * STREAMOFF until the buffers are released.
	 */
	if (vb2_is_busy(q) || vb2_is_streaming(q) || vb2_fileio_is_active(q) ||
	    q->error)
		return false;
	if (!dev_priv->sleep_idle &&
	    (!dev_priv->hw_active || !READ_ONCE(dev_priv->irq_enabled)))
		return false;

	mutex_lock(&dev_priv->buffer_lock);
	idle = !dev_priv->stream_live && list_empty(&dev_priv->pending_frames);
	for (i = 0; idle && i < FTHD_BUFFERS; i++)
		idle = !dev_priv->h2t_bufs[i].vb;
	mutex_unlock(&dev_priv->buffer_lock);
	return idle;
}

static int fthd_suspend(struct device *dev)
{
	struct fthd_private *dev_priv = dev_get_drvdata(dev);
	int ret;

	mutex_lock(&dev_priv->vb2_queue_lock);
	if (atomic_read(&dev_priv->users) && !fthd_handles_idle(dev_priv)) {
		dev_warn(dev, "camera is in use; close video applications before suspend\n");
		ret = -EBUSY;
		goto out;
	}
	dev_priv->system_suspending = true;
	ret = pm_runtime_force_suspend(dev);
	dev_priv->system_suspending = false;
out:
	mutex_unlock(&dev_priv->vb2_queue_lock);
	return ret;
}

static int fthd_resume(struct device *dev)
{
	struct fthd_private *dev_priv = dev_get_drvdata(dev);
	int ret;

	mutex_lock(&dev_priv->vb2_queue_lock);
	ret = pm_runtime_force_resume(dev);
	/* A failed PCI resume must not allow an old fd to touch the device. */
	if (ret)
		dev_priv->sleep_idle = false;
	mutex_unlock(&dev_priv->vb2_queue_lock);
	return ret;
}
#endif

static const struct dev_pm_ops fthd_pm_ops = {
#ifdef CONFIG_PM_SLEEP
	.suspend = fthd_suspend,
	.resume = fthd_resume,
	.freeze = pm_runtime_force_suspend,
	.thaw = pm_runtime_force_resume,
	.poweroff = pm_runtime_force_suspend,
	.restore = pm_runtime_force_resume,
#endif
	SET_RUNTIME_PM_OPS(fthd_runtime_suspend, NULL, NULL)
};
#endif /* CONFIG_PM */

static const struct pci_device_id fthd_pci_id_table[] = {
	{ PCI_DEVICE(0x14e4, 0x1570), 4 },
	{ 0, },
};

static struct pci_driver fthd_pci_driver = {
	.name = KBUILD_MODNAME,
	.probe = fthd_pci_probe,
	.remove = fthd_pci_remove,
	.shutdown = fthd_pci_shutdown,
	.id_table = fthd_pci_id_table,
#ifdef CONFIG_PM
	.driver.pm = &fthd_pm_ops,
#endif
};

module_pci_driver(fthd_pci_driver);

MODULE_FIRMWARE("facetimehd/firmware.bin");
MODULE_FIRMWARE("facetimehd/1222_01XX.dat");
MODULE_FIRMWARE("facetimehd/1571_01XX.dat");
MODULE_FIRMWARE("facetimehd/1575_01XX.dat");
MODULE_FIRMWARE("facetimehd/1671_01XX.dat");
MODULE_FIRMWARE("facetimehd/1674_01XX.dat");
MODULE_FIRMWARE("facetimehd/1675_01XX.dat");
MODULE_FIRMWARE("facetimehd/1771_01XX.dat");
MODULE_FIRMWARE("facetimehd/1871_01XX.dat");
MODULE_FIRMWARE("facetimehd/1874_01XX.dat");
MODULE_FIRMWARE("facetimehd/8221_01XX.dat");
MODULE_FIRMWARE("facetimehd/9112_01XX.dat");
MODULE_DEVICE_TABLE(pci, fthd_pci_id_table);
MODULE_AUTHOR("Patrik Jakobsson <patrik.r.jakobsson@gmail.com>");
MODULE_DESCRIPTION("FacetimeHD camera driver");
MODULE_LICENSE("GPL");
