/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * FacetimeHD camera driver
 *
 * Copyright (C) 2015 Sven Schnelle <svens@stackframe.org>
 *
 */

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/io.h>
#include <linux/delay.h>
#include "fthd_drv.h"
#include "fthd_hw.h"
#include "fthd_ringbuf.h"
#include "fthd_isp.h"

u32 get_entry_addr(struct fthd_private *dev_priv,
			  struct fw_channel *chan, int num)
{
	return chan->offset + num * FTHD_RINGBUF_ENTRY_SIZE;
}

static bool fthd_ringbuf_ready(struct fthd_private *dev_priv,
			       struct fw_channel *chan, u32 entry)
{
	u32 flags = FTHD_S2_MEM_READ(entry + FTHD_RINGBUF_ADDRESS_FLAGS);

	/* Bit zero is set for a free H2T slot and clear for a T2H reply. */
	return (flags & 1) == (chan->type == RINGBUF_TYPE_H2T);
}

void fthd_channel_ringbuf_dump(struct fthd_private *dev_priv, struct fw_channel *chan)
{
	u32 entry;
	char pos;
	int i;

	for( i = 0; i < chan->size; i++) {
		if (chan->ringbuf.idx == i)
			pos = '*';
		else
			pos = ' ';
		entry = get_entry_addr(dev_priv, chan, i);
	    pr_debug("%s: %c%3.3d: ADDRESS %08x REQUEST_SIZE %08x RESPONSE_SIZE %08x\n",
		     chan->name, pos, i,
		     FTHD_S2_MEM_READ(entry + FTHD_RINGBUF_ADDRESS_FLAGS),
		     FTHD_S2_MEM_READ(entry + FTHD_RINGBUF_REQUEST_SIZE),
		     FTHD_S2_MEM_READ(entry + FTHD_RINGBUF_RESPONSE_SIZE));
	}
}

void fthd_channel_ringbuf_init(struct fthd_private *dev_priv, struct fw_channel *chan)
{
	u32 entry;
	int i;

	chan->ringbuf.idx = 0;

	if (chan->type == RINGBUF_TYPE_H2T) {
		pr_debug("clearing ringbuf %s at %08x (size %d)\n",
			 chan->name, chan->offset, chan->size);

		spin_lock_irq(&chan->lock);
		for(i = 0; i < chan->size; i++) {
			entry = get_entry_addr(dev_priv, chan, i);
			FTHD_S2_MEM_WRITE(1, entry + FTHD_RINGBUF_ADDRESS_FLAGS);
			FTHD_S2_MEM_WRITE(0, entry + FTHD_RINGBUF_REQUEST_SIZE);
			FTHD_S2_MEM_WRITE(0, entry + FTHD_RINGBUF_RESPONSE_SIZE);
			entry += FTHD_RINGBUF_ENTRY_SIZE;
		}
		spin_unlock_irq(&chan->lock);
	}
}

int fthd_channel_ringbuf_send(struct fthd_private *dev_priv, struct fw_channel *chan,
			      u32 data_offset, u32 request_size, u32 response_size, u32 *entryp)
{
	u32 entry;

	pr_debug("send %08x\n", data_offset);

	spin_lock_irq(&chan->lock);
	entry = get_entry_addr(dev_priv, chan, chan->ringbuf.idx);

	if (!fthd_ringbuf_ready(dev_priv, chan, entry)) {
		spin_unlock_irq(&chan->lock);
		return -EAGAIN;
	}

	/* Publish the entry and ring the doorbell only while the ISP is live. */
	spin_lock(&dev_priv->io_lock);
	if (!dev_priv->irq_enabled) {
		spin_unlock(&dev_priv->io_lock);
		spin_unlock_irq(&chan->lock);
		return -EIO;
	}
	FTHD_S2_MEM_WRITE(request_size, entry + FTHD_RINGBUF_REQUEST_SIZE);
	FTHD_S2_MEM_WRITE(response_size, entry + FTHD_RINGBUF_RESPONSE_SIZE);
	wmb();
	FTHD_S2_MEM_WRITE(data_offset | (chan->type != RINGBUF_TYPE_H2T),
			  entry + FTHD_RINGBUF_ADDRESS_FLAGS);
	if (++chan->ringbuf.idx >= chan->size)
		chan->ringbuf.idx = 0;
	FTHD_ISP_REG_WRITE(0x10 << chan->source, ISP_REG_41020);
	spin_unlock(&dev_priv->io_lock);
	spin_unlock_irq(&chan->lock);
	if (entryp)
		*entryp = entry;
	return 0;
}

u32 fthd_channel_ringbuf_receive(struct fthd_private *dev_priv,
							struct fw_channel *chan)
{
	u32 entry, ret = (u32)-1;

	spin_lock_irq(&chan->lock);

	entry = get_entry_addr(dev_priv, chan, chan->ringbuf.idx);

	if (!fthd_ringbuf_ready(dev_priv, chan, entry))
		goto out;

	ret = entry;

	if (chan->type == FW_CHAN_TYPE_OUT && ++chan->ringbuf.idx >= chan->size)
		chan->ringbuf.idx = 0;

out:
	spin_unlock_irq(&chan->lock);
	return ret;
}

int fthd_channel_wait_ready(struct fthd_private *dev_priv, struct fw_channel *chan, u32 entry, int timeout)
{
	long ret;

	/* Once posted, wait for ownership to return even on ordinary signals. */
	ret = wait_event_killable_timeout(chan->wq,
					  !READ_ONCE(dev_priv->irq_enabled) ||
					  fthd_ringbuf_ready(dev_priv, chan, entry),
					  msecs_to_jiffies(timeout));
	if (!READ_ONCE(dev_priv->irq_enabled))
		return -EIO;
	if (ret < 0)
		return ret;
	if (!ret) {
		dev_err(&dev_priv->pdev->dev, "%s: timeout\n", chan->name);
		fthd_channel_ringbuf_dump(dev_priv, chan);
		return -ETIMEDOUT;
	}
	return 0;
}
