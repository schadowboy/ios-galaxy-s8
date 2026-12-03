/* SPDX-License-Identifier: GPL-2.0-only
 *
 * Item #19: the Skywalk form of the Bluetooth serial port. iOS's bluetoothd (H4 transport, "POSIX" serial driver, bt15 / decompile) connects the
 * kernel control "com.apple.uart.sk.bluetooth", hands it a channel specification (setsockopt 0x800c5414: slot size 1024, 63 transmit and 63
 * receive slots), asks for the uuid of a nexus instance (getsockopt 0x40105412) and opens that with os_channel_create(). It then writes the HCI
 * stream into the slots of the transmit ring (os_channel_sync) and reads the chip's bytes from the receive ring (kqueue on the channel).
 * Here: a kernel pipe nexus (modelled on xnu's nx_kpipe_loopback.c) whose two rings are connected to the serial code in bsd/dev/a5xelte_touch.c.
 * Added to the kernel as bsd/dev/s8_bt_skywalk.c.
 */
#include <skywalk/os_skywalk_private.h>
#include <sys/kern_control.h>
#include <sys/kpi_mbuf.h>
#include <pexpert/pexpert.h>

/* the serial side (a5xelte_touch.c) */
void s8bt_line_open(void);
int s8bt_from_host(const uint8_t *p, size_t n);

/* used by the serial side */
void s8sk_register(void);
int s8sk_active(void);
void s8sk_deliver(const uint8_t *p, size_t n);

#define S8SK_IOC_SETCHANNELSPEC 0x800c5414u
#define S8SK_IOC_GETCHANNELUUID 0x40105412u
#define S8SK_RX_BYTES           (32 * 1024)
#define S8SK_SLOTS              64
#define S8SK_BUF_SIZE           2048

static LCK_GRP_DECLARE(s8sk_lock_group, "s8btsk");
static LCK_MTX_DECLARE(s8sk_lock, &s8sk_lock_group);

static nexus_controller_t s8sk_controller;
static uuid_t s8sk_domain_uuid, s8sk_provider_uuid, s8sk_instance_uuid;
static kern_ctl_ref s8sk_ctl_ref;
static int s8sk_ready;                           /* the nexus instance exists */
static volatile int s8sk_connected;              /* a channel is open */
static kern_channel_ring_t s8sk_rx_ring;         /* under s8sk_lock */
static int s8sk_notifying;                       /* under s8sk_lock: ring_fini waits for this */
static kern_pbufpool_t s8sk_rx_pool;
static uint8_t s8sk_rx[S8SK_RX_BYTES];           /* bytes from the chip that have no slot yet */
static unsigned s8sk_rx_head, s8sk_rx_tail, s8sk_rx_lost;
static unsigned s8sk_tx_logged;

int
s8sk_active(void)
{
	return s8sk_connected;
}

/* Bytes for iOS: from the chip, or an answer the kernel made itself. */
void
s8sk_deliver(const uint8_t *p, size_t n)
{
	kern_channel_ring_t ring;

	lck_mtx_lock(&s8sk_lock);
	for (size_t i = 0; i < n; i++) {
		unsigned next = (s8sk_rx_head + 1) % S8SK_RX_BYTES;

		if (next == s8sk_rx_tail) {
			s8sk_rx_lost += (unsigned)(n - i);
			break;
		}
		s8sk_rx[s8sk_rx_head] = p[i];
		s8sk_rx_head = next;
	}
	ring = s8sk_rx_ring;
	if (ring != NULL) {
		s8sk_notifying++;
	}
	lck_mtx_unlock(&s8sk_lock);
	if (ring != NULL) {
		(void)kern_channel_notify(ring, 0);     /* wakes the reader's kqueue; its filter runs s8sk_sync_rx */
		lck_mtx_lock(&s8sk_lock);
		if (--s8sk_notifying == 0) {
			wakeup(&s8sk_notifying);
		}
		lck_mtx_unlock(&s8sk_lock);
	}
}

static errno_t
s8sk_dom_init(__unused kern_nexus_domain_provider_t domprov)
{
	return 0;
}

static void
s8sk_dom_fini(__unused kern_nexus_domain_provider_t domprov)
{
}

static errno_t
s8sk_pre_connect(__unused kern_nexus_provider_t nxprov, proc_t p, kern_nexus_t nexus, __unused nexus_port_t port,
    __unused kern_channel_t channel, void **ch_ctx)
{
	char name[32] = "?";
	kern_pbufpool_t tx = NULL, rx = NULL;
	errno_t err = kern_nexus_get_pbufpool(nexus, &tx, &rx);

	proc_name(proc_pid(p), name, sizeof(name));
	if (err != 0 || rx == NULL) {
		printf("S8BTSK: %s: no packet pool (%d)\n", name, err);
		return err ? err : ENOMEM;
	}
	if (s8sk_connected) {
		printf("S8BTSK: %s refused, the port is already open\n", name);
		return EBUSY;
	}
	s8sk_rx_pool = rx;
	*ch_ctx = NULL;
	printf("S8BTSK: %s[%d] opens the channel\n", name, proc_pid(p));
	return 0;
}

static errno_t
s8sk_connect_done(__unused kern_nexus_provider_t nxprov, __unused kern_nexus_t nexus, __unused kern_channel_t channel)
{
	lck_mtx_lock(&s8sk_lock);
	s8sk_rx_head = s8sk_rx_tail = s8sk_rx_lost = 0;
	lck_mtx_unlock(&s8sk_lock);
	s8bt_line_open();
	s8sk_connected = 1;
	printf("S8BTSK: channel connected\n");
	return 0;
}

static void
s8sk_pre_disconnect(__unused kern_nexus_provider_t nxprov, __unused kern_nexus_t nexus, __unused kern_channel_t channel)
{
	s8sk_connected = 0;
	printf("S8BTSK: channel closing (%u received bytes lost)\n", s8sk_rx_lost);
}

static void
s8sk_disconnected(__unused kern_nexus_provider_t nxprov, __unused kern_nexus_t nexus, __unused kern_channel_t channel)
{
	s8sk_rx_pool = NULL;
}

static errno_t
s8sk_ring_init(__unused kern_nexus_provider_t nxprov, __unused kern_nexus_t nexus, __unused kern_channel_t channel,
    kern_channel_ring_t ring, boolean_t is_tx_ring, void **ring_ctx)
{
	*ring_ctx = NULL;
	if (!is_tx_ring) {
		lck_mtx_lock(&s8sk_lock);
		s8sk_rx_ring = ring;
		lck_mtx_unlock(&s8sk_lock);
	}
	return 0;
}

static void
s8sk_ring_fini(__unused kern_nexus_provider_t nxprov, __unused kern_nexus_t nexus, kern_channel_ring_t ring)
{
	lck_mtx_lock(&s8sk_lock);
	if (ring == s8sk_rx_ring) {
		s8sk_rx_ring = NULL;
		while (s8sk_notifying != 0) {
			(void)msleep(&s8sk_notifying, &s8sk_lock, PWAIT, "s8skfini", NULL);
		}
	}
	lck_mtx_unlock(&s8sk_lock);
}

/* iOS filled transmit slots: send their bytes on and hand the slots back. The slots keep their packets. */
static errno_t
s8sk_sync_tx(__unused kern_nexus_provider_t nxprov, __unused kern_nexus_t nexus, kern_channel_ring_t ring, __unused uint32_t flags)
{
	kern_channel_slot_t slot = kern_channel_get_next_slot(ring, NULL, NULL), last = NULL;

	while (slot != NULL) {
		kern_packet_t ph = kern_channel_slot_get_packet(ring, slot);
		kern_buflet_t buf = ph ? kern_packet_get_next_buflet(ph, NULL) : NULL;

		if (buf != NULL) {
			const uint8_t *base = kern_buflet_get_data_address(buf);
			uint16_t off = kern_buflet_get_data_offset(buf);
			uint16_t len = kern_buflet_get_data_length(buf);

			if (s8sk_tx_logged < 4) {
				s8sk_tx_logged++;
				printf("S8BTSK: tx slot, offset %u length %u\n", off, len);
			}
			if (base != NULL && len != 0 && s8bt_from_host(base + off, len) != 0) {
				printf("S8BTSK: sending %u bytes failed\n", len);
			}
		}
		last = slot;
		slot = kern_channel_get_next_slot(ring, slot, NULL);
	}
	if (last != NULL) {
		kern_channel_advance_slot(ring, last);
		(void)kern_channel_reclaim(ring);
	}
	return 0;
}

/* iOS is waiting for, or has consumed, received data: free what it consumed and fill free slots from the software buffer. */
static errno_t
s8sk_sync_rx(__unused kern_nexus_provider_t nxprov, __unused kern_nexus_t nexus, kern_channel_ring_t ring, __unused uint32_t flags)
{
	kern_pbufpool_t pool = s8sk_rx_pool;
	kern_channel_slot_t slot, last = NULL;

	(void)kern_channel_reclaim(ring);
	if (pool == NULL) {
		return 0;
	}
	slot = kern_channel_get_next_slot(ring, NULL, NULL);
	while (slot != NULL) {
		kern_packet_t ph, old;
		kern_buflet_t buf;
		uint8_t *base;
		uint16_t limit, len = 0;

		lck_mtx_lock(&s8sk_lock);
		if (s8sk_rx_head == s8sk_rx_tail) {
			lck_mtx_unlock(&s8sk_lock);
			break;
		}
		lck_mtx_unlock(&s8sk_lock);

		old = kern_channel_slot_get_packet(ring, slot);
		if (old != 0 && kern_channel_slot_detach_packet(ring, slot, old) == 0) {
			kern_pbufpool_free(pool, old);          /* the packet iOS has finished reading */
		}
		if (kern_pbufpool_alloc(pool, 1, &ph) != 0) {
			printf("S8BTSK: no receive packet\n");
			break;
		}
		buf = kern_packet_get_next_buflet(ph, NULL);
		base = buf ? kern_buflet_get_data_address(buf) : NULL;
		limit = buf ? kern_buflet_get_data_limit(buf) : 0;
		if (limit > 1024) {
			limit = 1024;                           /* the slot size iOS asked for */
		}
		if (base == NULL || limit == 0) {
			kern_pbufpool_free(pool, ph);
			break;
		}
		lck_mtx_lock(&s8sk_lock);
		while (len < limit && s8sk_rx_tail != s8sk_rx_head) {
			base[len++] = s8sk_rx[s8sk_rx_tail];
			s8sk_rx_tail = (s8sk_rx_tail + 1) % S8SK_RX_BYTES;
		}
		lck_mtx_unlock(&s8sk_lock);
		(void)kern_buflet_set_data_offset(buf, 0);
		(void)kern_buflet_set_data_length(buf, len);
		if (kern_packet_finalize(ph) != 0 || kern_channel_slot_attach_packet(ring, slot, ph) != 0) {
			printf("S8BTSK: could not hand %u bytes to the receive ring\n", len);
			kern_pbufpool_free(pool, ph);
			break;
		}
		last = slot;
		slot = kern_channel_get_next_slot(ring, slot, NULL);
	}
	if (last != NULL) {
		kern_channel_advance_slot(ring, last);
	}
	return 0;
}

static errno_t
s8sk_ctl_connect(__unused kern_ctl_ref ref, struct sockaddr_ctl *sac, void **unitinfo)
{
	char name[32] = "?";

	proc_selfname(name, sizeof(name));
	*unitinfo = NULL;
	printf("S8BTSK: %s[%d] connected the control (unit %u)\n", name, proc_selfpid(), sac->sc_unit);
	return 0;
}

static errno_t
s8sk_ctl_disconnect(__unused kern_ctl_ref ref, u_int32_t unit, __unused void *unitinfo)
{
	printf("S8BTSK: control disconnected (unit %u)\n", unit);
	return 0;
}

static errno_t
s8sk_ctl_setopt(__unused kern_ctl_ref ref, __unused u_int32_t unit, __unused void *unitinfo, int opt, void *data, size_t len)
{
	if ((uint32_t)opt == S8SK_IOC_SETCHANNELSPEC && data != NULL && len == 3 * sizeof(uint32_t)) {
		const uint32_t *spec = data;

		printf("S8BTSK: channel spec: slot size %u, %u tx, %u rx\n", spec[0], spec[1], spec[2]);
		return 0;
	}
	printf("S8BTSK: unknown setsockopt %#x (len %zu)\n", (unsigned)opt, len);
	return ENOPROTOOPT;
}

static errno_t
s8sk_ctl_getopt(__unused kern_ctl_ref ref, __unused u_int32_t unit, __unused void *unitinfo, int opt, void *data, size_t *len)
{
	if ((uint32_t)opt == S8SK_IOC_GETCHANNELUUID) {
		if (data != NULL) {
			if (*len < sizeof(uuid_t)) {
				return EINVAL;
			}
			memcpy(data, s8sk_instance_uuid, sizeof(uuid_t));
		}
		*len = sizeof(uuid_t);
		return 0;
	}
	printf("S8BTSK: unknown getsockopt %#x (len %zu)\n", (unsigned)opt, *len);
	return ENOPROTOOPT;
}

static errno_t
s8sk_nexus_create(void)
{
	struct kern_nexus_domain_provider_init dom = {
		.nxdpi_version = KERN_NEXUS_DOMAIN_PROVIDER_CURRENT_VERSION,
		.nxdpi_flags = 0,
		.nxdpi_init = s8sk_dom_init,
		.nxdpi_fini = s8sk_dom_fini,
	};
	struct kern_nexus_provider_init prov = {
		.nxpi_version = KERN_NEXUS_DOMAIN_PROVIDER_CURRENT_VERSION,
		.nxpi_flags = NXPIF_VIRTUAL_DEVICE,
		.nxpi_pre_connect = s8sk_pre_connect,
		.nxpi_connected = s8sk_connect_done,
		.nxpi_pre_disconnect = s8sk_pre_disconnect,
		.nxpi_disconnected = s8sk_disconnected,
		.nxpi_ring_init = s8sk_ring_init,
		.nxpi_ring_fini = s8sk_ring_fini,
		.nxpi_sync_tx = s8sk_sync_tx,
		.nxpi_sync_rx = s8sk_sync_rx,
	};
	struct kern_nexus_init nx = { .nxi_version = KERN_NEXUS_CURRENT_VERSION };
	nexus_attr_t attr = NULL;
	errno_t err;

	err = kern_nexus_register_domain_provider(NEXUS_TYPE_KERNEL_PIPE, (const uint8_t *)"s8btuart", &dom, sizeof(dom), &s8sk_domain_uuid);
	if (err) {
		printf("S8BTSK: register domain provider: %d\n", err);
		return err;
	}
	err = kern_nexus_controller_create(&s8sk_controller);
	if (err) {
		printf("S8BTSK: controller: %d\n", err);
		return err;
	}
	err = kern_nexus_attr_create(&attr);
	if (err) {
		printf("S8BTSK: attributes: %d\n", err);
		return err;
	}
	err = kern_nexus_attr_set(attr, NEXUS_ATTR_ANONYMOUS, 1);
	if (err == 0) {
		err = kern_nexus_attr_set(attr, NEXUS_ATTR_TX_SLOTS, S8SK_SLOTS);
	}
	if (err == 0) {
		err = kern_nexus_attr_set(attr, NEXUS_ATTR_RX_SLOTS, S8SK_SLOTS);
	}
	if (err == 0) {
		err = kern_nexus_attr_set(attr, NEXUS_ATTR_SLOT_BUF_SIZE, S8SK_BUF_SIZE);
	}
	if (err == 0) {
		err = kern_nexus_controller_register_provider(s8sk_controller, s8sk_domain_uuid, (const uint8_t *)"com.apple.uart.sk.bluetooth",
		    &prov, sizeof(prov), attr, &s8sk_provider_uuid);
	}
	kern_nexus_attr_destroy(attr);
	if (err) {
		printf("S8BTSK: register provider: %d\n", err);
		return err;
	}
	err = kern_nexus_controller_alloc_provider_instance(s8sk_controller, s8sk_provider_uuid, NULL, NULL, &s8sk_instance_uuid, &nx);
	if (err) {
		printf("S8BTSK: provider instance: %d\n", err);
	}
	return err;
}

void
s8sk_register(void)
{
	struct kern_ctl_reg reg;
	errno_t err;

	if (s8sk_ready || s8sk_nexus_create() != 0) {
		return;
	}
	s8sk_ready = 1;
	bzero(&reg, sizeof(reg));
	strlcpy(reg.ctl_name, "com.apple.uart.sk.bluetooth", sizeof(reg.ctl_name));
	reg.ctl_flags = CTL_FLAG_REG_SOCK_STREAM;
	reg.ctl_connect = s8sk_ctl_connect;
	reg.ctl_disconnect = s8sk_ctl_disconnect;
	reg.ctl_setopt = s8sk_ctl_setopt;
	reg.ctl_getopt = s8sk_ctl_getopt;
	err = ctl_register(&reg, &s8sk_ctl_ref);
	printf("S8BTSK: nexus ready, register com.apple.uart.sk.bluetooth -> %d\n", err);
}
