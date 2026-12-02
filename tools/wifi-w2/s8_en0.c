/* SPDX-License-Identifier: GPL-2.0-only
 *
 * en0 on the kernel's Wi-Fi link (kernel only: mk-kernel.sh puts this into bsd/dev/s8_wifi.c behind wifi_w4.c; boot-arg s8wifi=5).
 * A BSD network interface through the ifnet KPI: output = one frame on the TX flow ring, input = RX completions turned into mbufs, one thread
 * that owns the chip's rings (events, receive, transmit status). The DHCP lease of W7 is set on the interface and a default route added, then
 * the router is pinged through the ordinary socket layer as an end to end check. iOS userland's view of the interface (IOKit) is not covered here.
 */
#include <sys/mbuf.h>
#include <sys/kpi_mbuf.h>
#include <sys/socket.h>
#include <sys/kpi_socket.h>
#include <sys/sockio.h>
#include <sys/uio.h>
#include <net/if.h>
#include <net/if_types.h>
#include <net/if_dl.h>
#include <net/kpi_interface.h>
#include <net/ethernet.h>
#include <net/if_ether.h>
#include <net/route.h>
#include <netinet/in.h>
#include <netinet/in_var.h>
#include <kern/locks.h>

extern void IOSleep(unsigned int milliseconds);

#define S8EN_QLEN	32
#define S8EN_FRAME	1600
#define S8EN_FRAME_MAX	S8EN_FRAME

/* s8wifi=6: the IOKit driver on top of the same data path (S8WiFiNet.cpp) instead of the plain ifnet below */
extern int s8net_start(void);
extern void s8net_input(const unsigned char *frame, unsigned int len);
extern void s8net_status(void);
void s8wl_mac(unsigned char *mac);
int s8wl_tx_mbuf(mbuf_t m);

#define S8IO_QLEN	16
static int s8en_io;				/* 1: frames go to the IOKit driver */
static uint8_t s8io_q[S8IO_QLEN][S8EN_FRAME_MAX];
static uint16_t s8io_len[S8IO_QLEN];
static uint32_t s8io_tx_arp, s8io_tx_ip4, s8io_tx_ip6, s8io_tx_dhcp;	/* what the system itself sends: the evidence that iOS uses the interface */

static ifnet_t s8en_if;
static lck_grp_t *s8en_grp;
static lck_mtx_t *s8en_lock;			/* owns the chip's rings and the two frame buffers */
static uint8_t s8en_rxb[S8EN_FRAME + 2], s8en_txb[S8EN_FRAME];
static mbuf_t s8en_q[S8EN_QLEN];
static uint32_t s8en_nq, s8en_rx, s8en_rxdrop, s8en_tx, s8en_txdrop;

/* called by w5_rx_poll (lock held): one received Ethernet frame in chip memory */
static void
s8en_sink(uintptr_t b, uint32_t len)
{
	mbuf_t m = NULL;
	unsigned int chunks = 1;
	uint32_t i;

	if (s8en_io) {
		if (len < 14 || len > S8EN_FRAME || s8en_nq >= S8IO_QLEN) {
			s8en_rxdrop++;
			return;
		}
		for (i = 0; i < len; i++) {
			s8io_q[s8en_nq][i] = w3_b(b + i);
		}
		s8io_len[s8en_nq++] = (uint16_t)len;
		return;
	}
	if (len < 14 || len > S8EN_FRAME || s8en_nq >= S8EN_QLEN) {
		s8en_rxdrop++;
		return;
	}
	s8en_rxb[0] = s8en_rxb[1] = 0;		/* two bytes in front: the IP header behind the 14 byte Ethernet header is then aligned */
	for (i = 0; i < len; i++) {
		s8en_rxb[2 + i] = w3_b(b + i);
	}
	if (mbuf_allocpacket(MBUF_DONTWAIT, len + 2, &chunks, &m) != 0) {
		s8en_rxdrop++;
		return;
	}
	if (mbuf_copyback(m, 0, len + 2, s8en_rxb, MBUF_DONTWAIT) != 0) {
		mbuf_freem(m);
		s8en_rxdrop++;
		return;
	}
	mbuf_adj(m, 2);
	mbuf_pkthdr_setrcvif(m, s8en_if);
	mbuf_pkthdr_setheader(m, mbuf_data(m));
	mbuf_adj(m, 14);
	s8en_q[s8en_nq++] = m;
}

void
s8wl_mac(unsigned char *mac)
{
	bcopy(w6_mac, mac, 6);
}

/* one outgoing Ethernet frame (either front end); does not free m */
int
s8wl_tx_mbuf(mbuf_t m)
{
	size_t len = mbuf_pkthdr_len(m);
	int rc = -1, tries;
	uint32_t et;

	if (len >= 14 && len <= S8EN_FRAME) {
		lck_mtx_lock(s8en_lock);
		if (mbuf_copydata(m, 0, len, s8en_txb) == 0) {
			et = ((uint32_t)s8en_txb[12] << 8) | s8en_txb[13];
			if (et == 0x0806) {
				s8io_tx_arp++;
			} else if (et == 0x86dd) {
				s8io_tx_ip6++;
			} else if (et == 0x0800) {
				s8io_tx_ip4++;
				if (len > 42 && s8en_txb[23] == 17 && s8en_txb[36] == 0 && s8en_txb[37] == 67) {
					s8io_tx_dhcp++;
				}
			}
			for (tries = 0; tries < 200; tries++) {
				w6_tx_poll();
				rc = w6_tx_frame(s8en_txb, ((uint32_t)s8en_txb[12] << 8) | s8en_txb[13], s8en_txb + 14, (uint32_t)len - 14);
				if (rc != -4) {
					break;
				}
				delay(50);
			}
		}
		if (rc == 0) {
			s8en_tx++;
		} else {
			s8en_txdrop++;
		}
		lck_mtx_unlock(s8en_lock);
	}
	return rc;
}

static errno_t
s8en_output(ifnet_t ifp, mbuf_t m)
{
	u_int32_t len = (u_int32_t)mbuf_pkthdr_len(m);
	int rc = s8wl_tx_mbuf(m);

	ifnet_stat_increment_out(ifp, rc == 0 ? 1 : 0, rc == 0 ? len : 0, rc == 0 ? 0 : 1);
	mbuf_freem(m);
	return 0;
}

static errno_t
s8en_ioctl(ifnet_t ifp, unsigned long cmd, void *data)
{
	switch (cmd) {
	case SIOCSIFFLAGS:
	case SIOCADDMULTI:
	case SIOCDELMULTI:
		return 0;
	default:
		return ether_ioctl(ifp, (u_int32_t)cmd, data);
	}
}

static int
s8en_attach(void)
{
	static const uint8_t bcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
	struct ifnet_init_eparams p;
	struct sockaddr_dl sdl;
	errno_t e;

	bzero(&p, sizeof(p));
	p.ver = IFNET_INIT_CURRENT_VERSION;
	p.len = sizeof(p);
	p.flags = IFNET_INIT_LEGACY;
	p.name = "en";
	p.unit = 0;
	p.family = IFNET_FAMILY_ETHERNET;
	p.type = IFT_ETHER;
	p.output = s8en_output;
	p.demux = ether_demux;
	p.add_proto = ether_add_proto;
	p.del_proto = ether_del_proto;
	p.check_multi = ether_check_multi;
	p.framer_extended = ether_frameout_extended;
	p.ioctl = s8en_ioctl;
	p.broadcast_addr = bcast;
	p.broadcast_len = 6;
	e = ifnet_allocate_extended(&p, &s8en_if);
	printf("S8EN0: ifnet_allocate %d\n", e);
	if (e) {
		return -1;
	}
	ifnet_set_mtu(s8en_if, 1500);
	ifnet_set_hdrlen(s8en_if, 14);
	ifnet_set_flags(s8en_if, IFF_UP | IFF_RUNNING | IFF_BROADCAST | IFF_SIMPLEX | IFF_MULTICAST, 0xffff);
	bzero(&sdl, sizeof(sdl));
	sdl.sdl_len = sizeof(sdl);
	sdl.sdl_family = AF_LINK;
	sdl.sdl_type = IFT_ETHER;
	sdl.sdl_alen = 6;
	bcopy(w6_mac, LLADDR(&sdl), 6);
	e = ifnet_attach(s8en_if, &sdl);
	printf("S8EN0: ifnet_attach %d\n", e);
	return e ? -1 : 0;
}

static void
s8en_sin(struct sockaddr_in *s, const uint8_t ip[4])
{
	bzero(s, sizeof(*s));
	s->sin_len = sizeof(*s);
	s->sin_family = AF_INET;
	bcopy(ip, &s->sin_addr, 4);
}

/* the lease of W7 on the interface, and the default route */
static void
s8en_config(void)
{
	socket_t so = NULL;
	struct ifreq ifr;
	struct in_aliasreq ifra;
	struct sockaddr_in dst, gw, mask;
	uint8_t ip[4], nm[4], rt[4], bc[4], zero[4] = { 0, 0, 0, 0 };
	errno_t e;
	int i;

	for (i = 0; i < 4; i++) {
		ip[i] = w7_rep.yiaddr[i];
		nm[i] = w7_rep.mask[i];
		rt[i] = w7_rep.router[i];
		bc[i] = (uint8_t)(ip[i] | (uint8_t) ~nm[i]);
	}
	e = sock_socket(PF_INET, SOCK_DGRAM, 0, NULL, NULL, &so);
	printf("S8EN0: control socket %d\n", e);
	if (e) {
		return;
	}
	bzero(&ifr, sizeof(ifr));
	strlcpy(ifr.ifr_name, "en0", sizeof(ifr.ifr_name));
	e = sock_ioctl(so, SIOCPROTOATTACH, &ifr);
	printf("S8EN0: SIOCPROTOATTACH %d\n", e);
	bzero(&ifra, sizeof(ifra));
	strlcpy(ifra.ifra_name, "en0", sizeof(ifra.ifra_name));
	s8en_sin(&ifra.ifra_addr, ip);
	s8en_sin(&ifra.ifra_broadaddr, bc);
	s8en_sin(&ifra.ifra_mask, nm);
	e = sock_ioctl(so, SIOCAIFADDR, &ifra);
	printf("S8EN0: SIOCAIFADDR %d\n", e);
	sock_close(so);
	s8en_sin(&dst, zero);
	s8en_sin(&gw, rt);
	s8en_sin(&mask, zero);
	e = rtrequest(RTM_ADD, (struct sockaddr *)&dst, (struct sockaddr *)&gw, (struct sockaddr *)&mask, RTF_UP | RTF_GATEWAY | RTF_STATIC, NULL);
	printf("S8EN0: default route %d\n", e);
}

/* ping of the router through the socket layer: proves ARP, output, input and the route without any userland */
static socket_t s8en_ping_so;
static uint32_t s8en_ping_sent, s8en_ping_got;

static void
s8en_ping_send(void)
{
	uint8_t pkt[24], rt[4];
	struct sockaddr_in to;
	struct msghdr msg;
	struct iovec iov;
	size_t sent = 0;
	uint16_t cs;
	errno_t e;
	int i;

	if (s8en_ping_so == NULL) {
		e = sock_socket(PF_INET, SOCK_RAW, IPPROTO_ICMP, NULL, NULL, &s8en_ping_so);
		if (e) {
			printf("S8EN0: ping socket %d\n", e);
			s8en_ping_so = NULL;
			return;
		}
	}
	for (i = 0; i < 4; i++) {
		rt[i] = w7_rep.router[i];
	}
	bzero(pkt, sizeof(pkt));
	pkt[0] = 8;			/* echo request */
	pkt[4] = 0x58;
	pkt[5] = 0x31;			/* id */
	pkt[7] = (uint8_t)(++s8en_ping_sent);
	cs = dhcp_csum(pkt, sizeof(pkt));
	pkt[2] = (uint8_t)(cs >> 8);
	pkt[3] = (uint8_t)cs;
	s8en_sin(&to, rt);
	bzero(&msg, sizeof(msg));
	msg.msg_name = &to;
	msg.msg_namelen = sizeof(to);
	iov.iov_base = pkt;
	iov.iov_len = sizeof(pkt);
	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;
	e = sock_send(s8en_ping_so, &msg, MSG_DONTWAIT, &sent);
	printf("S8EN0: ping %u to the router: send %d (%zu bytes)\n", s8en_ping_sent, e, sent);
}

static void
s8en_ping_poll(void)
{
	uint8_t buf[96];
	struct msghdr msg;
	struct iovec iov;
	size_t got = 0;
	uint32_t ihl;

	if (s8en_ping_so == NULL) {
		return;
	}
	bzero(&msg, sizeof(msg));
	iov.iov_base = buf;
	iov.iov_len = sizeof(buf);
	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;
	if (sock_receive(s8en_ping_so, &msg, MSG_DONTWAIT, &got) != 0 || got < 28) {
		return;
	}
	ihl = (uint32_t)(buf[0] & 15) * 4;
	if (ihl + 8 <= got && buf[ihl] == 0 && buf[ihl + 4] == 0x58 && buf[ihl + 5] == 0x31) {
		s8en_ping_got++;
		printf("S8EN0: ping reply %u from the router (seq %u)\n", s8en_ping_got, buf[ihl + 7]);
	}
}

/* what the network stack says about en0: interface flags (0x1 up, 0x40 running) and the IPv4 addresses the system set */
static void
s8en_state(void)
{
	ifnet_t i = NULL;
	ifaddr_t *list = NULL;
	struct sockaddr_in sin;
	uint32_t k, n = 0;

	if (ifnet_find_by_name("en0", &i) != 0) {
		printf("S8NET: the network stack has no en0\n");
		return;
	}
	if (ifnet_get_address_list_family(i, &list, AF_INET) == 0) {
		for (k = 0; list[k] != NULL; k++) {
			bzero(&sin, sizeof(sin));
			if (ifaddr_address(list[k], (struct sockaddr *)&sin, sizeof(sin)) == 0) {
				n++;
				printf("S8NET: en0 IPv4 address 0x%08x\n", (unsigned)ntohl(sin.sin_addr.s_addr));
			}
		}
		ifnet_free_address_list(list);
	}
	printf("S8NET: en0 flags 0x%x, IPv4 addresses %u\n", (unsigned)ifnet_flags(i), n);
	ifnet_release(i);
}

/* never returns. io = 0: the plain BSD interface, configured here and pinged; io = 1: the IOKit driver, configured by the system */
static void
s8en_run(int io)
{
	uint64_t t_start, t_last = 0;
	uint32_t n, i, pings = 0;
	mbuf_t q[S8EN_QLEN];
	uintptr_t d;
	int rc;

	IOSleep(5000);			/* the network stack is long up by now; this thread started during IOKit matching */
	s8en_io = io;
	s8en_grp = lck_grp_alloc_init("s8wifi", LCK_GRP_ATTR_NULL);
	s8en_lock = lck_mtx_alloc_init(s8en_grp, LCK_ATTR_NULL);
	if (io) {
		w6_quiet = 1;
		s8wk_quiet = 1;
		w5_sink = s8en_sink;
		rc = s8net_start();
		printf("S8NET: driver start %d\n", rc);
		if (rc != 0) {
			return;
		}
	} else {
		if (s8en_attach() != 0) {
			return;
		}
		w6_quiet = 1;
		s8wk_quiet = 1;
		w5_sink = s8en_sink;
		s8en_config();
	}
	t_start = w2_ticks();
	for (;;) {
		lck_mtx_lock(s8en_lock);
		while ((d = w2_d2h_peek(&w2_rg[2])) != 0) {
			if ((w2_rd(d) & 0xff) == MT_WL_EVENT) {
				w4_on_event(d);
			}
			w2_d2h_done(&w2_rg[2]);
		}
		w5_rx_poll();
		w6_service();
		n = s8en_nq;
		if (!io) {
			for (i = 0; i < n; i++) {
				q[i] = s8en_q[i];
			}
			s8en_nq = 0;
		}
		lck_mtx_unlock(s8en_lock);
		if (io) {		/* only this thread fills the frame queue (s8en_sink runs from w5_rx_poll above): safe to read it unlocked */
			for (i = 0; i < n; i++) {
				s8net_input(s8io_q[i], s8io_len[i]);
				s8en_rx++;
			}
			s8en_nq = 0;
		}
		for (i = 0; !io && i < n; i++) {	/* outside the lock: the stack may transmit from inside ifnet_input */
			u_int32_t l = (u_int32_t)mbuf_pkthdr_len(q[i]);

			if (ifnet_input(s8en_if, q[i], NULL) == 0) {
				s8en_rx++;
				ifnet_stat_increment_in(s8en_if, 1, l + 14, 0);
			} else {
				s8en_rxdrop++;
			}
		}
		if (!io && pings < 5 && w2_ms_since(t_start) > 2000u + pings * 1000u) {
			pings++;
			s8en_ping_send();
		}
		s8en_ping_poll();
		if (w2_ms_since(t_start) > t_last + 10000u) {
			t_last = w2_ms_since(t_start);
			printf("S8EN0: %llu s: rx %u (dropped %u) tx %u (dropped %u) ping %u/%u deauth %u\n", t_last / 1000, s8en_rx, s8en_rxdrop,
			    s8en_tx, s8en_txdrop, s8en_ping_got, s8en_ping_sent, w4_down);
			if (io) {
				printf("S8NET: sent by the system: ARP %u, IPv4 %u (DHCP %u), IPv6 %u\n", s8io_tx_arp, s8io_tx_ip4, s8io_tx_dhcp, s8io_tx_ip6);
				s8net_status();
				s8en_state();
			}
		}
		if (n == 0) {
			IOSleep(2);
		}
	}
}
