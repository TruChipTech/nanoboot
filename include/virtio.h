/* SPDX-License-Identifier: MIT */
#ifndef VIRTIO_H
#define VIRTIO_H
#include <nanoboot.h>

#define VIRTIO_ID_NET 1
#define VIRTIO_ID_BLK 2
#define VQ_NUM 16
#define VQ_MEM_SIZE 8192 /* legacy layout: descriptors+avail in page 0, used in page 1 */

struct vq_desc {
	u64 addr;
	u32 len;
	u16 flags, next;
};
#define VQ_DESC_NEXT 1
#define VQ_DESC_WRITE 2

struct virtq {
	struct vq_desc *desc;
	u16 *avail;      /* flags, idx, ring[] */
	u16 *used;       /* flags, idx, then {u32 id, u32 len}[] */
	u16 last_used;
	u16 index;
};

struct virtio_dev {
	ulong base;
	u32 version;
	bool modern;
	struct virtq vq[2];
};

struct vq_buf {
	void *addr;
	u32 len;
	bool device_writes;
};

int virtio_find(u32 device_id, int index, struct virtio_dev *vd);
int virtio_start(struct virtio_dev *vd, u32 want_features);
int virtio_queue_setup(struct virtio_dev *vd, int q, void *mem);
void virtio_ready(struct virtio_dev *vd);
u32 virtio_cfg_read32(struct virtio_dev *vd, u32 off);
u8 virtio_cfg_read8(struct virtio_dev *vd, u32 off);
/* Queue a descriptor chain starting at descriptor @head (caller owns the indices). */
void virtq_submit(struct virtio_dev *vd, int q, u16 head, const struct vq_buf *bufs, int n);
/* Returns the head id of a completed chain or -1; *len = bytes written by the device. */
int virtq_poll(struct virtio_dev *vd, int q, u32 *len);

#endif
