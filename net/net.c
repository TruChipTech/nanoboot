// SPDX-License-Identifier: MIT
/* Tiny polled network stack: ARP, IPv4/UDP, DHCP client, TFTP client. */
#include <nanoboot.h>

#define ETH_HDR 14
#define IP_HDR 20
#define UDP_HDR 8
#define PAYLOAD (ETH_HDR + IP_HDR + UDP_HDR)
#define TFTP_BLKSIZE 1428

static u8 mac[6], tx[1600] ALIGNED(8), rx[1608] ALIGNED(8);
static u32 my_ip, netmask, gateway, server_ip;
static u32 arp_ip;
static u8 arp_mac[6];
static bool arp_ok;
static const u8 bcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

static u32 parse_ip(const char *s)
{
	u32 ip = 0;

	for (int i = 0; s && i < 4; i++) {
		ip = ip << 8 | (strtoull(s, &s, 10) & 0xff);
		if (*s == '.')
			s++;
	}
	return ip;
}

static void set_ip_env(const char *key, u32 ip)
{
	char b[20];

	snprintf(b, sizeof(b), "%u.%u.%u.%u", ip >> 24, (ip >> 16) & 0xff, (ip >> 8) & 0xff, ip & 0xff);
	if (env_writable(key))
		env_set(key, b);
}

static u16 ip_csum(const u8 *p, int len)
{
	u32 sum = 0;

	for (int i = 0; i < len; i += 2)
		sum += get_be16(p + i);
	while (sum >> 16)
		sum = (sum & 0xffff) + (sum >> 16);
	return ~sum;
}

static int send_udp(const u8 *dmac, u32 dip, u16 sport, u16 dport, u32 len)
{
	u8 *ip = tx + ETH_HDR, *udp = ip + IP_HDR;

	memcpy(tx, dmac, 6);
	memcpy(tx + 6, mac, 6);
	put_be16(tx + 12, 0x0800);
	memset(ip, 0, IP_HDR);
	ip[0] = 0x45;
	put_be16(ip + 2, IP_HDR + UDP_HDR + len);
	ip[8] = 64;
	ip[9] = 17;
	put_be32(ip + 12, my_ip);
	put_be32(ip + 16, dip);
	put_be16(ip + 10, ip_csum(ip, IP_HDR));
	put_be16(udp, sport);
	put_be16(udp + 2, dport);
	put_be16(udp + 4, UDP_HDR + len);
	put_be16(udp + 6, 0);
	return virtio_net_send(tx, PAYLOAD + len);
}

static void send_arp(u16 op, const u8 *tmac, u32 tip)
{
	u8 p[ETH_HDR + 28];

	memcpy(p, op == 1 ? bcast : tmac, 6);
	memcpy(p + 6, mac, 6);
	put_be16(p + 12, 0x0806);
	put_be16(p + 14, 1);
	put_be16(p + 16, 0x0800);
	p[18] = 6;
	p[19] = 4;
	put_be16(p + 20, op);
	memcpy(p + 22, mac, 6);
	put_be32(p + 28, my_ip);
	memcpy(p + 32, op == 1 ? (const u8 *)"\0\0\0\0\0" : tmac, 6);
	put_be32(p + 38, tip);
	virtio_net_send(p, sizeof(p));
}

/*
 * Wait up to @ms for a UDP datagram to @port. Returns the payload length
 * (payload at rx + PAYLOAD) or -1. ARP is serviced on the way.
 */
static int recv_udp(u16 port, u32 ms, u32 *sip, u16 *sport)
{
	u64 end = time_us() + (u64)ms * 1000;

	do {
		int n = virtio_net_recv(rx, 1600);
		const u8 *ip = rx + ETH_HDR, *udp;

		if (serial_tstc() && serial_getc() == 3)
			return -2;
		if (n < ETH_HDR + 28)
			continue;
		if (get_be16(rx + 12) == 0x0806) {
			u16 op = get_be16(rx + 20);

			if (op == 1 && my_ip && get_be32(rx + 38) == my_ip)
				send_arp(2, rx + 22, get_be32(rx + 28));
			if (op == 2 && get_be32(rx + 28) == arp_ip) {
				memcpy(arp_mac, rx + 22, 6);
				arp_ok = true;
			}
			continue;
		}
		if (get_be16(rx + 12) != 0x0800 || n < PAYLOAD || ip[0] != 0x45 || ip[9] != 17)
			continue;
		udp = ip + IP_HDR;
		if (get_be16(udp + 2) != port || get_be16(udp + 4) < UDP_HDR ||
		    get_be16(udp + 4) > n - ETH_HDR - IP_HDR)
			continue;
		if (sip)
			*sip = get_be32(ip + 12);
		if (sport)
			*sport = get_be16(udp);
		return get_be16(udp + 4) - UDP_HDR;
	} while (time_us() < end);
	return -1;
}

static int arp_resolve(u32 ip)
{
	if (arp_ok && arp_ip == ip)
		return 0;
	arp_ip = ip;
	arp_ok = false;
	for (int i = 0; i < 5 && !arp_ok; i++) {
		send_arp(1, NULL, ip);
		recv_udp(0, 500, NULL, NULL);
	}
	return arp_ok ? 0 : -1;
}

static int net_up(void)
{
	if (virtio_net_init(mac)) {
		err("no network device\n");
		return -1;
	}
	return 0;
}

/* ------------------------------------------------------------------ DHCP */
static u32 dhcp_build(u8 type, u32 xid, u32 req_ip, u32 srv_id)
{
	u8 *p = tx + PAYLOAD, *o;

	memset(p, 0, 300);
	p[0] = 1;
	p[1] = 1;
	p[2] = 6;
	put_be32(p + 4, xid);
	put_be16(p + 10, 0x8000); /* ask for a broadcast reply */
	memcpy(p + 28, mac, 6);
	put_be32(p + 236, 0x63825363);
	o = p + 240;
	*o++ = 53; *o++ = 1; *o++ = type;
	if (req_ip) {
		*o++ = 50; *o++ = 4; put_be32(o, req_ip); o += 4;
		*o++ = 54; *o++ = 4; put_be32(o, srv_id); o += 4;
	}
	*o++ = 55; *o++ = 4; *o++ = 1; *o++ = 3; *o++ = 66; *o++ = 67;
	*o++ = 255;
	return 300;
}

int net_dhcp(void)
{
	u32 xid = (u32)arch_timer_ticks() ^ 0x4e42, offer = 0, srv = 0, si = 0;
	char file[128] = "";
	u8 want = 2;

	if (net_up())
		return -1;
	my_ip = 0;
	for (int tries = 0; tries < 8; tries++) {
		const u8 *p = rx + PAYLOAD;
		int n;

		send_udp(bcast, 0xffffffff, 68, 67, dhcp_build(want == 2 ? 1 : 3, xid, offer, srv));
		n = recv_udp(68, 1000, NULL, NULL);
		if (n == -2)
			return -1;
		if (n < 240 || p[0] != 2 || get_be32(p + 4) != xid || get_be32(p + 236) != 0x63825363)
			continue;
		u8 type = 0;
		u32 mask = 0, gw = 0, id = 0;

		for (const u8 *o = p + 240; o + 1 < p + n && *o != 255; o += o[0] ? 2 + o[1] : 1) {
			if (o[0] && o + 2 + o[1] > p + n)
				break; /* truncated option */
			if (o[0] == 53)
				type = o[2];
			else if (o[0] == 1)
				mask = get_be32(o + 2);
			else if (o[0] == 3)
				gw = get_be32(o + 2);
			else if (o[0] == 54)
				id = get_be32(o + 2);
			else if (o[0] == 67)
				strlcpy(file, (const char *)o + 2, MIN((u32)o[1] + 1, sizeof(file)));
		}
		if (type != want)
			continue;
		if (type == 2) {
			offer = get_be32(p + 16);
			srv = id;
			want = 5;
			tries = 0;
			continue;
		}
		my_ip = get_be32(p + 16);
		netmask = mask;
		gateway = gw;
		si = get_be32(p + 20);
		server_ip = si ? si : srv;
		if (!file[0] && p[108])
			strlcpy(file, (const char *)p + 108, sizeof(file));
		set_ip_env("ipaddr", my_ip);
		set_ip_env("netmask", netmask);
		set_ip_env("gatewayip", gateway);
		if (!env_get("serverip"))
			set_ip_env("serverip", server_ip);
		if (file[0] && !env_get("bootfile") && env_writable("bootfile"))
			env_set("bootfile", file);
		printf("DHCP: ip %s", env_get("ipaddr") ?: "?");
		printf(", server %s%s%s\n", env_get("serverip") ?: "?", file[0] ? ", bootfile " : "", file);
		return 0;
	}
	err("DHCP: no answer\n");
	return -1;
}

/* ------------------------------------------------------------------ TFTP */
int net_tftp(const char *file, void *addr, ulong max, ulong *len)
{
	u8 *p = tx + PAYLOAD, *dst = addr;
	const u8 *r = rx + PAYLOAD;
	u16 lport = 1024 + ((u32)arch_timer_ticks() & 0x3fff), sport = 69, block = 0, rport;
	u32 txlen, blksize = 512, hop, sip;
	ulong total = 0;
	int n, retries = 0;

	if (net_up())
		return -1;
	if (env_get("ipaddr") && !my_ip) {
		my_ip = parse_ip(env_get("ipaddr"));
		netmask = parse_ip(env_get("netmask"));
		gateway = parse_ip(env_get("gatewayip"));
	}
	if (!my_ip && net_dhcp())
		return -1;
	if (env_get("serverip"))
		server_ip = parse_ip(env_get("serverip"));
	hop = ((server_ip ^ my_ip) & netmask) && gateway ? gateway : server_ip;
	if (arp_resolve(hop)) {
		err("TFTP: server not reachable (ARP)\n");
		return -1;
	}
	put_be16(p, 1); /* RRQ */
	txlen = 2 + snprintf((char *)p + 2, 200, "%s", file) + 1;
	txlen += snprintf((char *)p + txlen, 16, "octet") + 1;
	txlen += snprintf((char *)p + txlen, 16, "blksize") + 1;
	txlen += snprintf((char *)p + txlen, 16, "%d", TFTP_BLKSIZE) + 1;
	printf("TFTP: %s from %s\n", file, env_get("serverip") ?: "?");
	for (;;) {
		send_udp(arp_mac, server_ip, lport, sport, txlen);
again:
		n = recv_udp(lport, 1000, &sip, &rport);
		if (n == -2)
			return -1;
		if (n < 4 || sip != server_ip || (sport != 69 && rport != sport)) {
			if (n >= 0)
				goto again;
			if (++retries > 10) {
				err("TFTP: timeout\n");
				return -1;
			}
			continue; /* retransmit the last packet */
		}
		retries = 0;
		sport = rport;
		rx[PAYLOAD + n] = 0; /* strings in the packet are now terminated */
		switch (get_be16(r)) {
		case 5:
			err("TFTP: server says: %.*s\n", n - 4, (const char *)r + 4);
			return -1;
		case 6: /* OACK */
			if (block == 0 && n > 10 && !strcasecmp((const char *)r + 2, "blksize"))
				blksize = strtoull((const char *)r + 10, NULL, 10);
			if (blksize < 8 || blksize > TFTP_BLKSIZE)
				return -1;
			break;
		case 3:
			if (get_be16(r + 2) == (u16)(block + 1)) {
				n -= 4;
				if (total + n > max) {
					err("TFTP: file too large\n");
					return -1;
				}
				memcpy(dst + total, r + 4, n);
				total += n;
				block++;
				if ((block & 0x3ff) == 0) {
					putc('#');
					wdt_kick();
				}
			} else {
				n = blksize; /* duplicate: just re-acknowledge */
			}
			break;
		default:
			goto again;
		}
		put_be16(p, 4);
		put_be16(p + 2, block);
		txlen = 4;
		if (get_be16(r) == 3 && (u32)n < blksize) {
			send_udp(arp_mac, server_ip, lport, sport, txlen);
			break;
		}
	}
	printf("\n");
	*len = total;
	return 0;
}
