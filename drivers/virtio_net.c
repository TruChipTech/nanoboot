// SPDX-License-Identifier: MIT
#include <virtio.h>

#define RX_BUFS 8
#define BUF_SIZE 1600
#define F_MAC (1 << 5)

static struct virtio_dev vd;
static u8 rxq[VQ_MEM_SIZE] ALIGNED(4096), txq[VQ_MEM_SIZE] ALIGNED(4096);
static u8 rxbuf[RX_BUFS][BUF_SIZE] ALIGNED(8), txbuf[BUF_SIZE] ALIGNED(8);
static u32 hdr_len;
static bool up;

static void post_rx(int i)
{
	struct vq_buf b = { rxbuf[i], BUF_SIZE, true };

	virtq_submit(&vd, 0, i, &b, 1);
}

int virtio_net_init(u8 mac[6])
{
	if (up)
		return 0;
	if (virtio_find(VIRTIO_ID_NET, 0, &vd) || virtio_start(&vd, F_MAC) ||
	    virtio_queue_setup(&vd, 0, rxq) || virtio_queue_setup(&vd, 1, txq))
		return -1;
	/* virtio 1.0 always carries num_buffers in the header, legacy only with MRG_RXBUF */
	hdr_len = vd.modern ? 12 : 10;
	virtio_ready(&vd);
	for (int i = 0; i < 6; i++)
		mac[i] = virtio_cfg_read8(&vd, i);
	for (int i = 0; i < RX_BUFS; i++)
		post_rx(i);
	up = true;
	return 0;
}

void virtio_net_stop(void)
{
	up = false;
}

int virtio_net_send(const void *pkt, u32 len)
{
	struct vq_buf b = { txbuf, hdr_len + len, false };
	u64 end = time_us() + 1000000;

	if (len > BUF_SIZE - hdr_len)
		return -1;
	memset(txbuf, 0, hdr_len);
	memcpy(txbuf + hdr_len, pkt, len);
	virtq_submit(&vd, 1, 0, &b, 1);
	while (virtq_poll(&vd, 1, NULL) < 0)
		if (time_us() > end)
			return -1;
	return 0;
}

int virtio_net_recv(void *pkt, u32 max)
{
	u32 len;
	int id = virtq_poll(&vd, 0, &len);

	if (id < 0)
		return 0;
	len = len > hdr_len ? len - hdr_len : 0;
	if (len > max)
		len = 0;
	memcpy(pkt, rxbuf[id] + hdr_len, len);
	post_rx(id);
	return len;
}
