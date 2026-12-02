/* SPDX-License-Identifier: GPL-2.0-only
 *
 * A minimal DHCP client for the Wi-Fi host path, freestanding (byte accesses only). It builds the IPv4 packets (the 14 byte Ethernet header is added by the
 * transmit code: da = ff:ff:ff:ff:ff:ff, ethertype 0x0800) and parses the server's replies. Host-tested by tools/dhcp-test.c.
 *
 *   dhcp_build(out, DHCP_DISCOVER, mac, xid, 0, 0)            -> DHCPDISCOVER, length returned
 *   dhcp_parse(ip_packet, len, xid, &reply) == 0              -> reply.type (2 offer, 5 ack, 6 nak), yiaddr, server id, mask, router, dns, lease
 *   dhcp_build(out, DHCP_REQUEST, mac, xid, offered, server)  -> DHCPREQUEST for the offered address
 * Addresses are kept as four bytes in network order.
 */
#ifndef DHCP_H
#define DHCP_H

#include <stdint.h>

#define DHCP_DISCOVER	1
#define DHCP_OFFER	2
#define DHCP_REQUEST	3
#define DHCP_ACK	5
#define DHCP_NAK	6

struct dhcp_reply {
	uint8_t type;
	uint8_t yiaddr[4], server[4], mask[4], router[4], dns[4];
	uint32_t lease;		/* seconds */
	int has_mask, has_router, has_dns;
};

static uint16_t dhcp_csum(const volatile uint8_t *p, uint32_t n)
{
	uint32_t s = 0, i;

	for (i = 0; i + 1 < n; i += 2)
		s += ((uint32_t)p[i] << 8) | p[i + 1];
	if (n & 1)
		s += (uint32_t)p[n - 1] << 8;
	while (s >> 16)
		s = (s & 0xffff) + (s >> 16);
	return (uint16_t)~s;
}

/* IPv4 + UDP + BOOTP + options; returns the IP packet length. want_ip/server (4 bytes each, network order) only for DHCP_REQUEST, else pass 0 */
static uint32_t dhcp_build(volatile uint8_t *o, int type, const volatile uint8_t *mac, uint32_t xid, const volatile uint8_t *want_ip, const volatile uint8_t *server)
{
	uint32_t i, n, opt = 20 + 8 + 236, total;
	uint16_t cs;

	for (i = 0; i < 600; i++)
		o[i] = 0;
	/* BOOTP at 28 */
	o[28] = 1;			/* op: request */
	o[29] = 1;			/* htype ethernet */
	o[30] = 6;			/* hlen */
	o[32] = (uint8_t)(xid >> 24); o[33] = (uint8_t)(xid >> 16); o[34] = (uint8_t)(xid >> 8); o[35] = (uint8_t)xid;
	o[38] = 0x80;			/* flags: broadcast (the reply to a client without an address must be broadcast) */
	for (i = 0; i < 6; i++)
		o[28 + 28 + i] = mac[i];	/* chaddr at BOOTP offset 28 */
	n = opt;
	o[n++] = 99; o[n++] = 130; o[n++] = 83; o[n++] = 99;	/* magic cookie */
	o[n++] = 53; o[n++] = 1; o[n++] = (uint8_t)type;
	if (type == DHCP_REQUEST && want_ip && server) {
		o[n++] = 50; o[n++] = 4;
		for (i = 0; i < 4; i++)
			o[n++] = want_ip[i];
		o[n++] = 54; o[n++] = 4;
		for (i = 0; i < 4; i++)
			o[n++] = server[i];
	}
	o[n++] = 55; o[n++] = 4; o[n++] = 1; o[n++] = 3; o[n++] = 6; o[n++] = 51;	/* parameter request list: mask, router, dns, lease time */
	o[n++] = 255;
	while ((n - 28) < 300)		/* BOOTP minimum size */
		o[n++] = 0;
	total = n;
	/* UDP at 20 */
	o[20] = 0; o[21] = 68; o[22] = 0; o[23] = 67;
	o[24] = (uint8_t)((total - 20) >> 8); o[25] = (uint8_t)(total - 20);
	/* UDP checksum 0 = none (allowed in IPv4) */
	/* IP at 0 */
	o[0] = 0x45;
	o[2] = (uint8_t)(total >> 8); o[3] = (uint8_t)total;
	o[8] = 64;			/* ttl */
	o[9] = 17;			/* udp */
	o[16] = o[17] = o[18] = o[19] = 255;	/* dst 255.255.255.255, src 0.0.0.0 */
	cs = dhcp_csum(o, 20);
	o[10] = (uint8_t)(cs >> 8); o[11] = (uint8_t)cs;
	return total;
}

/* parse an IPv4 packet that should be a DHCP reply to our xid; 0 = a usable reply, <0 = not for us / malformed */
static int dhcp_parse(const volatile uint8_t *p, uint32_t len, uint32_t xid, volatile struct dhcp_reply *r)
{
	uint32_t ihl, o, i, bx;

	for (i = 0; i < sizeof(*r); i++)
		((volatile uint8_t *)r)[i] = 0;
	if (len < 20 + 8 + 240 || (p[0] >> 4) != 4)
		return -1;
	ihl = (uint32_t)(p[0] & 15) * 4;
	if (ihl < 20 || p[9] != 17 || len < ihl + 8 + 240)
		return -2;
	if (p[ihl] != 0 || p[ihl + 1] != 67 || p[ihl + 2] != 0 || p[ihl + 3] != 68)
		return -3;			/* server port 67 -> client port 68 */
	o = ihl + 8;			/* BOOTP */
	if (p[o] != 2)
		return -4;
	bx = ((uint32_t)p[o + 4] << 24) | ((uint32_t)p[o + 5] << 16) | ((uint32_t)p[o + 6] << 8) | p[o + 7];
	if (bx != xid)
		return -5;
	for (i = 0; i < 4; i++)
		r->yiaddr[i] = p[o + 16 + i];
	if (p[o + 236] != 99 || p[o + 237] != 130 || p[o + 238] != 83 || p[o + 239] != 99)
		return -6;
	for (i = o + 240; i < len;) {
		uint32_t t = p[i], l;

		if (t == 255)
			break;
		if (t == 0) {
			i++;
			continue;
		}
		if (i + 2 > len)
			return -7;
		l = p[i + 1];
		if (i + 2 + l > len)
			return -7;
		if (t == 53 && l == 1)
			r->type = p[i + 2];
		else if (t == 54 && l == 4)
			for (uint32_t k = 0; k < 4; k++) r->server[k] = p[i + 2 + k];
		else if (t == 1 && l == 4) {
			for (uint32_t k = 0; k < 4; k++) r->mask[k] = p[i + 2 + k];
			r->has_mask = 1;
		} else if (t == 3 && l >= 4) {
			for (uint32_t k = 0; k < 4; k++) r->router[k] = p[i + 2 + k];
			r->has_router = 1;
		} else if (t == 6 && l >= 4) {
			for (uint32_t k = 0; k < 4; k++) r->dns[k] = p[i + 2 + k];
			r->has_dns = 1;
		} else if (t == 51 && l == 4) {
			r->lease = ((uint32_t)p[i + 2] << 24) | ((uint32_t)p[i + 3] << 16) | ((uint32_t)p[i + 4] << 8) | p[i + 5];
		}
		i += 2 + l;
	}
	return r->type ? 0 : -8;
}

#endif
