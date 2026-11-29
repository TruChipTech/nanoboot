// SPDX-License-Identifier: MIT
/* virtio over MMIO, legacy (v1) and modern (v2) transports, polled. */
#include <virtio.h>
#include <board.h>

#define R_MAGIC 0x000
#define R_VERSION 0x004
#define R_DEVICE_ID 0x008
#define R_DEV_FEATURES 0x010
#define R_DEV_FEATURES_SEL 0x014
#define R_DRV_FEATURES 0x020
#define R_DRV_FEATURES_SEL 0x024
#define R_GUEST_PAGE_SIZE 0x028
#define R_QUEUE_SEL 0x030
#define R_QUEUE_NUM_MAX 0x034
#define R_QUEUE_NUM 0x038
#define R_QUEUE_ALIGN 0x03c
#define R_QUEUE_PFN 0x040
#define R_QUEUE_READY 0x044
#define R_QUEUE_NOTIFY 0x050
#define R_INT_STATUS 0x060
#define R_INT_ACK 0x064
#define R_STATUS 0x070
#define R_QUEUE_DESC 0x080
#define R_QUEUE_AVAIL 0x090
#define R_QUEUE_USED 0x0a0
#define R_CONFIG 0x100

#define S_ACK 1
#define S_DRIVER 2
#define S_DRIVER_OK 4
#define S_FEATURES_OK 8

static ulong slot(int i)
{
	return BOARD_VIRTIO_BASE + (ulong)i * BOARD_VIRTIO_STEP;
}

int virtio_find(u32 device_id, int index, struct virtio_dev *vd)
{
	for (int i = 0; i < BOARD_VIRTIO_COUNT; i++) {
		if (readl(slot(i) + R_MAGIC) != 0x74726976 || readl(slot(i) + R_DEVICE_ID) != device_id)
			continue;
		if (index--)
			continue;
		memset(vd, 0, sizeof(*vd));
		vd->base = slot(i);
		vd->version = readl(vd->base + R_VERSION);
		vd->modern = vd->version >= 2;
		return 0;
	}
	return -1;
}

void virtio_reset_all(void)
{
	for (int i = 0; i < BOARD_VIRTIO_COUNT; i++)
		if (readl(slot(i) + R_MAGIC) == 0x74726976 && readl(slot(i) + R_DEVICE_ID))
			writel(0, slot(i) + R_STATUS);
}

int virtio_start(struct virtio_dev *vd, u32 want)
{
	u32 feat;

	writel(0, vd->base + R_STATUS);
	writel(S_ACK, vd->base + R_STATUS);
	writel(S_ACK | S_DRIVER, vd->base + R_STATUS);
	writel(0, vd->base + R_DEV_FEATURES_SEL);
	feat = readl(vd->base + R_DEV_FEATURES) & want;
	writel(0, vd->base + R_DRV_FEATURES_SEL);
	writel(feat, vd->base + R_DRV_FEATURES);
	if (vd->modern) {
		writel(1, vd->base + R_DRV_FEATURES_SEL);
		writel(1, vd->base + R_DRV_FEATURES); /* VIRTIO_F_VERSION_1 */
		writel(S_ACK | S_DRIVER | S_FEATURES_OK, vd->base + R_STATUS);
		if (!(readl(vd->base + R_STATUS) & S_FEATURES_OK))
			return -1;
	} else {
		writel(4096, vd->base + R_GUEST_PAGE_SIZE);
	}
	return 0;
}

int virtio_queue_setup(struct virtio_dev *vd, int q, void *mem)
{
	struct virtq *vq = &vd->vq[q];
	u64 a = (ulong)mem;

	writel(q, vd->base + R_QUEUE_SEL);
	if (readl(vd->base + R_QUEUE_NUM_MAX) < VQ_NUM)
		return -1;
	memset(mem, 0, VQ_MEM_SIZE);
	vq->desc = mem;
	vq->avail = (u16 *)((u8 *)mem + VQ_NUM * sizeof(struct vq_desc));
	vq->used = (u16 *)((u8 *)mem + 4096);
	vq->last_used = 0;
	vq->index = q;
	writel(VQ_NUM, vd->base + R_QUEUE_NUM);
	if (vd->modern) {
		writel(a, vd->base + R_QUEUE_DESC);
		writel(a >> 32, vd->base + R_QUEUE_DESC + 4);
		writel((ulong)vq->avail, vd->base + R_QUEUE_AVAIL);
		writel(a >> 32, vd->base + R_QUEUE_AVAIL + 4);
		writel((ulong)vq->used, vd->base + R_QUEUE_USED);
		writel(a >> 32, vd->base + R_QUEUE_USED + 4);
		writel(1, vd->base + R_QUEUE_READY);
	} else {
		writel(4096, vd->base + R_QUEUE_ALIGN);
		writel(a >> 12, vd->base + R_QUEUE_PFN);
	}
	return 0;
}

void virtio_ready(struct virtio_dev *vd)
{
	writel(readl(vd->base + R_STATUS) | S_DRIVER_OK, vd->base + R_STATUS);
}

u32 virtio_cfg_read32(struct virtio_dev *vd, u32 off)
{
	return readl(vd->base + R_CONFIG + off);
}

u8 virtio_cfg_read8(struct virtio_dev *vd, u32 off)
{
	return readb(vd->base + R_CONFIG + off);
}

void virtq_submit(struct virtio_dev *vd, int q, u16 head, const struct vq_buf *bufs, int n)
{
	struct virtq *vq = &vd->vq[q];
	u16 idx = vq->avail[1];

	for (int i = 0; i < n; i++) {
		struct vq_desc *d = &vq->desc[head + i];

		d->addr = (ulong)bufs[i].addr;
		d->len = bufs[i].len;
		d->flags = (bufs[i].device_writes ? VQ_DESC_WRITE : 0) | (i + 1 < n ? VQ_DESC_NEXT : 0);
		d->next = head + i + 1;
	}
	vq->avail[2 + idx % VQ_NUM] = head;
	__sync_synchronize();
	vq->avail[1] = idx + 1;
	__sync_synchronize();
	writel(q, vd->base + R_QUEUE_NOTIFY);
}

int virtq_poll(struct virtio_dev *vd, int q, u32 *len)
{
	struct virtq *vq = &vd->vq[q];
	u32 *e;

	__sync_synchronize();
	if (vq->used[1] == vq->last_used)
		return -1;
	e = (u32 *)(vq->used + 2) + 2 * (vq->last_used % VQ_NUM);
	vq->last_used++;
	if (len)
		*len = e[1];
	writel(readl(vd->base + R_INT_STATUS), vd->base + R_INT_ACK);
	return e[0];
}
