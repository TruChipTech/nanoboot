// SPDX-License-Identifier: MIT
#include <virtio.h>

#define MAX_DISKS 2

struct vblk {
	struct virtio_dev vd;
	struct blk_dev blk;
	u8 qmem[VQ_MEM_SIZE] ALIGNED(4096);
	char name[12];
};
static struct vblk disks[MAX_DISKS];

static int vblk_rw(struct blk_dev *d, u64 lba, u32 n, void *buf, bool write)
{
	struct vblk *v = d->priv;
	struct {
		u32 type, reserved;
		u64 sector;
	} req = { write ? 1 : 0, 0, lba };
	u8 status = 0xff;
	struct vq_buf bufs[3] = {
		{ &req, sizeof(req), false },
		{ buf, n * 512, !write },
		{ &status, 1, true },
	};
	u64 end = time_us() + 10000000;

	virtq_submit(&v->vd, 0, 0, bufs, 3);
	while (virtq_poll(&v->vd, 0, NULL) < 0) {
		if (time_us() > end) {
			err("%s: request timed out\n", d->name);
			return -1;
		}
	}
	return status ? -1 : 0;
}

static int vblk_read(struct blk_dev *d, u64 lba, u32 n, void *buf)
{
	return vblk_rw(d, lba, n, buf, false);
}

static int vblk_write(struct blk_dev *d, u64 lba, u32 n, const void *buf)
{
	return vblk_rw(d, lba, n, (void *)buf, true);
}

void virtio_blk_probe(void)
{
	for (int i = 0; i < MAX_DISKS; i++) {
		struct vblk *v = &disks[i];

		if (virtio_find(VIRTIO_ID_BLK, i, &v->vd))
			break;
		if (virtio_start(&v->vd, 0) || virtio_queue_setup(&v->vd, 0, v->qmem))
			continue;
		virtio_ready(&v->vd);
		snprintf(v->name, sizeof(v->name), "virtio%d", i);
		v->blk.name = v->name;
		v->blk.lba_count = virtio_cfg_read32(&v->vd, 0) | (u64)virtio_cfg_read32(&v->vd, 4) << 32;
		v->blk.read = vblk_read;
		v->blk.write = vblk_write;
		v->blk.priv = v;
		blk_register(&v->blk);
	}
}
