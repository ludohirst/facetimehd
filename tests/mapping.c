// SPDX-License-Identifier: GPL-2.0-only
#include "mock.h"

struct sg_table { struct iommu_obj map; };
static struct sg_table planes[2][2];
static struct isp_mem_obj descriptors[2];
static struct fthd_private cam;
static int calls, live, fail_at = -1;
static u32 payload[2];

struct isp_mem_obj *isp_mem_create(struct fthd_private *dev, unsigned int type,
				   resource_size_t size)
{
	assert(dev == &cam && cam.buffer_lock.held);
	assert(type == FTHD_MEM_BUFFER && size == 384);
	if (calls++ == fail_at)
		return NULL;
	for (unsigned int i = 0; i < ARRAY_SIZE(descriptors); i++) {
		if (!descriptors[i].size) {
			descriptors[i].size = size;
			live++;
			return &descriptors[i];
		}
	}
	return NULL;
}

int isp_mem_destroy(struct isp_mem_obj *obj)
{
	assert(cam.buffer_lock.held && obj && obj->size);
	obj->size = 0;
	live--;
	return 0;
}

static struct sg_table *vb2_dma_sg_plane_desc(struct vb2_buffer *vb, int i)
{
	struct sg_table *sg = &planes[vb->index][i];

	assert(!sg->map.size);
	sg->map.offset = 1 + 2 * vb->index + i;
	sg->map.byte_offset = 64 * (i + 1);
	return sg;
}

struct iommu_obj *iommu_allocate_sgtable(struct fthd_private *dev, struct sg_table *sg)
{
	assert(dev == &cam && cam.buffer_lock.held);
	if (calls++ == fail_at)
		return NULL;
	sg->map.size = 1;
	live++;
	return &sg->map;
}

void iommu_free(struct fthd_private *dev, struct iommu_obj *obj)
{
	if (!obj)
		return;
	assert(dev == &cam && cam.buffer_lock.held && obj->size);
	obj->size = 0;
	live--;
}

static void vb2_set_plane_payload(struct vb2_buffer *vb, int plane, u32 size)
{
	assert(plane == 0);
	payload[vb->index] = size;
}

#include "mapping.inc"

static void check_empty(void)
{
	assert(!live && !cam.buffer_lock.held);
	for (int i = 0; i < FTHD_BUFFERS; i++) {
		struct h2t_buf_ctx *ctx = &cam.h2t_bufs[i];

		assert(ctx->state == BUF_FREE && !ctx->vb && !ctx->dma_desc_obj);
		assert(!ctx->plane[0] && !ctx->plane[1]);
	}
}

int main(void)
{
	struct vb2_buffer a = { .vb2_queue = &cam.vb2_queue };
	struct vb2_buffer b = { .vb2_queue = &cam.vb2_queue, .index = 1 };
	struct h2t_buf_ctx *ctx = &cam.h2t_bufs[1];

	cam.vb2_queue.drv_priv = &cam;
	cam.fmt.fmt.sizeimage = 848 * 588 * 2;
	cam.fmt.planes = 1;
	assert(sizeof(struct dma_descriptor_list) == 384);
	assert(!fthd_buffer_prepare(&a) && !fthd_buffer_prepare(&b));
	fthd_buffer_cleanup(&a);

	/* A free slot before b must not hide its existing mapping. */
	payload[1] = 0;
	assert(!fthd_buffer_prepare(&b));
	assert(calls == 4 && live == 2 && ctx->vb == &b);
	assert(payload[1] == cam.fmt.fmt.sizeimage);
	assert(ctx->dma_desc_list.desc[0].addr0 == 0xc0003040);
	ctx->state = BUF_HW_QUEUED;
	assert(fthd_buffer_prepare(&b) == -EBUSY && calls == 4);
	ctx->state = BUF_ALLOC;
	fthd_buffer_cleanup(&b);
	check_empty();

	/* A synthetic second plane exercises unwind after a successful map. */
	cam.fmt.planes = 2;
	for (fail_at = 0; fail_at < 3; fail_at++) {
		calls = 0;
		assert(fthd_buffer_prepare(&a) == -ENOMEM && calls == fail_at + 1);
		check_empty();
		fthd_buffer_cleanup(&a);
		check_empty();
	}
	fail_at = -1;
	assert(!fthd_buffer_prepare(&a) && live == 3);
	assert(cam.h2t_bufs[0].dma_desc_list.desc[0].addr1 == 0xc0002080);
	fthd_buffer_cleanup(&a);
	check_empty();
	puts("PASS DMA mapping reuse, descriptor layout and allocation rollback");
	return 0;
}
