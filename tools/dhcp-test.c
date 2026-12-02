/* Host test of tools/wifi-w2/dhcp.h: the packets it builds are checked field by field (IP checksum, ports, BOOTP, options), a hand-built OFFER and ACK are parsed,
 * and wrong xid / wrong ports / truncated packets are rejected. Build: gcc -O2 -Wall -Wextra -Werror -o dhcp-test dhcp-test.c */
#include <stdio.h>
#include <string.h>
#include "wifi-w2/dhcp.h"

static int bad;

static void expect(const char *name, int cond)
{
	printf("%s %s\n", cond ? "ok  " : "FAIL", name);
	bad += !cond;
}

/* the server side: a reply to xid with the given type and options */
static uint32_t server_reply(uint8_t *o, int type, uint32_t xid, const uint8_t yi[4])
{
	uint32_t n = 20 + 8 + 240;

	memset(o, 0, 600);
	o[0] = 0x45; o[8] = 64; o[9] = 17;
	o[20] = 0; o[21] = 67; o[22] = 0; o[23] = 68;
	o[28] = 2; o[29] = 1; o[30] = 6;
	o[32] = (uint8_t)(xid >> 24); o[33] = (uint8_t)(xid >> 16); o[34] = (uint8_t)(xid >> 8); o[35] = (uint8_t)xid;
	memcpy(o + 28 + 16, yi, 4);
	o[28 + 236] = 99; o[28 + 237] = 130; o[28 + 238] = 83; o[28 + 239] = 99;
	o[n++] = 53; o[n++] = 1; o[n++] = (uint8_t)type;
	o[n++] = 54; o[n++] = 4; o[n++] = 192; o[n++] = 168; o[n++] = 1; o[n++] = 1;
	o[n++] = 1; o[n++] = 4; o[n++] = 255; o[n++] = 255; o[n++] = 255; o[n++] = 0;
	o[n++] = 3; o[n++] = 4; o[n++] = 192; o[n++] = 168; o[n++] = 1; o[n++] = 1;
	o[n++] = 6; o[n++] = 8; o[n++] = 192; o[n++] = 168; o[n++] = 1; o[n++] = 1; o[n++] = 8; o[n++] = 8; o[n++] = 8; o[n++] = 8;
	o[n++] = 51; o[n++] = 4; o[n++] = 0; o[n++] = 0; o[n++] = 0x0e; o[n++] = 0x10;	/* 3600 s */
	o[n++] = 255;
	o[2] = (uint8_t)(n >> 8); o[3] = (uint8_t)n;
	return n;
}

int main(void)
{
	static const uint8_t mac[6] = { 0x04, 0xd6, 0xaa, 0x49, 0x74, 0x0d }, yi[4] = { 192, 168, 1, 77 }, srv[4] = { 192, 168, 1, 1 };
	uint8_t p[640], r[640];
	struct dhcp_reply rep;
	uint32_t n;
	const uint32_t xid = 0x12345678u;

	n = dhcp_build(p, DHCP_DISCOVER, mac, xid, 0, 0);
	expect("discover: IPv4 header checksum verifies", dhcp_csum(p, 20) == 0);
	expect("discover: total length field matches", (((uint32_t)p[2] << 8) | p[3]) == n);
	expect("discover: UDP 68 -> 67, protocol 17, dst 255.255.255.255", p[9] == 17 && p[21] == 68 && p[23] == 67 && p[16] == 255 && p[19] == 255);
	expect("discover: BOOTP request, ethernet, xid", p[28] == 1 && p[29] == 1 && p[30] == 6 && p[32] == 0x12 && p[35] == 0x78);
	expect("discover: broadcast flag", p[38] == 0x80);
	expect("discover: chaddr is our MAC", memcmp(p + 28 + 28, mac, 6) == 0);
	expect("discover: magic cookie then option 53 = 1", p[28 + 236] == 99 && p[28 + 239] == 99 && p[28 + 240] == 53 && p[28 + 242] == 1);
	expect("discover: at least the 300 byte BOOTP minimum", n - 28 >= 300);

	n = server_reply(r, DHCP_OFFER, xid, yi);
	expect("offer parsed", dhcp_parse(r, n, xid, &rep) == 0);
	expect("offer: type, address, server", rep.type == DHCP_OFFER && memcmp(rep.yiaddr, yi, 4) == 0 && memcmp(rep.server, srv, 4) == 0);
	expect("offer: mask, router, first dns, lease", rep.has_mask && rep.has_router && rep.has_dns && rep.mask[0] == 255 && rep.mask[3] == 0 &&
	       memcmp(rep.router, srv, 4) == 0 && memcmp(rep.dns, srv, 4) == 0 && rep.lease == 3600);
	expect("wrong xid is rejected", dhcp_parse(r, n, xid + 1, &rep) < 0);
	r[23] = 99;
	expect("wrong client port is rejected", dhcp_parse(r, n, xid, &rep) < 0);
	r[23] = 68;
	expect("a truncated packet is rejected", dhcp_parse(r, 100, xid, &rep) < 0);
	r[28] = 1;
	expect("a BOOTP request (not a reply) is rejected", dhcp_parse(r, n, xid, &rep) < 0);

	n = dhcp_build(p, DHCP_REQUEST, mac, xid, yi, srv);
	{
		uint32_t i, got50 = 0, got54 = 0, t53 = 0;

		for (i = 28 + 240; i < n && p[i] != 255;) {
			if (p[i] == 53) t53 = p[i + 2];
			if (p[i] == 50 && memcmp(p + i + 2, yi, 4) == 0) got50 = 1;
			if (p[i] == 54 && memcmp(p + i + 2, srv, 4) == 0) got54 = 1;
			i += 2 + p[i + 1];
		}
		expect("request: type 3, requested address and server id", t53 == DHCP_REQUEST && got50 && got54);
	}
	n = server_reply(r, DHCP_ACK, xid, yi);
	expect("ack parsed", dhcp_parse(r, n, xid, &rep) == 0 && rep.type == DHCP_ACK);
	printf(bad ? "RESULT: %d FAILED\n" : "RESULT: ALL OK\n", bad);
	return bad != 0;
}
