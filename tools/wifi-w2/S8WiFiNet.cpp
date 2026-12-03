/* SPDX-License-Identifier: GPL-2.0-only
 *
 * S8WiFiNet: an IOEthernetController (Apple's IONetworkingFamily, built into this kernel) over the kernel's own Wi-Fi data path (bsd/dev/s8_wifi.c,
 * boot-arg s8wifi=6). This is what makes the link visible to iOS: configd finds the IOEthernetInterface in the registry, names it (en0) through
 * IONetworkStack and configures it itself (IPConfiguration: DHCP over BPF). The join (WPA2, keys) has already happened when this starts.
 * Added to the kernel as iokit/IOKit/network/S8WiFiNet.cpp by xnu/patches/0242.
 */
#include "s8_ionet_prefix.h"
#include <IOKit/IOLib.h>
#include <pexpert/pexpert.h>
#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/network/IONetworkMedium.h>
#include <IOKit/network/IOOutputQueue.h>
#include <sys/kpi_mbuf.h>
#include <sys/kern_event.h>
#include "s8_apple80211.h"

/* kern_event.h declares kev_post_msg (the form allowed to post under Apple's vendor code) without C linkage: name the C symbol here */
extern "C" int s8_kev_post(struct kev_msg *event) __asm__("_kev_post_msg");

/* An Apple80211 event for en0 (patch 0273): IO80211.framework reads them from a kernel event socket (vendor Apple, class IEEE 802.11, subclass 1);
 * after the header: the interface name, 16 bytes. */
extern "C" void
s8net_event(unsigned int code)
{
	static char ifname[16] = "en0";
	static uint32_t status;
	struct kev_msg m;

	bzero(&m, sizeof(m));
	m.vendor_code = KEV_VENDOR_APPLE;
	m.kev_class = KEV_IEEE80211_CLASS;
	m.kev_subclass = 1;
	m.event_code = code;
	m.dv[0].data_length = sizeof(ifname);
	m.dv[0].data_ptr = ifname;
	m.dv[1].data_length = sizeof(status);
	m.dv[1].data_ptr = &status;
	IOLog("S8NET: Apple80211 event %u posted -> %d\n", code, s8_kev_post(&m));
}

/* en0 with the Apple80211 request interface in front of the ordinary Ethernet one (item #18, native Wi-Fi; patch 0269). */
class S8WiFiInterface : public IOEthernetInterface
{
	OSDeclareDefaultStructors(S8WiFiInterface)

public:
	virtual SInt32 performCommand(IONetworkController *controller, unsigned long cmd, void *arg0, void *arg1) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(S8WiFiInterface, IOEthernetInterface)

SInt32
S8WiFiInterface::performCommand(IONetworkController *controller, unsigned long cmd, void *arg0, void *arg1)
{
	if ((cmd == S8A_GET || cmd == S8A_SET) && arg1 != NULL) {
		return s8a_ioctl(cmd, arg1);
	}
	return IOEthernetInterface::performCommand(controller, cmd, arg0, arg1);
}

extern "C" {
void s8wl_mac(unsigned char *mac);			/* s8_wifi.c: our station address */
int s8wl_tx_mbuf(mbuf_t m);				/* s8_wifi.c: one Ethernet frame to the access point; 0 = queued; does not free m */
int s8net_start(void);
void s8net_input(const unsigned char *frame, unsigned int len);
void s8net_status(void);
}

#define S8NET_SPEED	(100ULL * 1000000ULL)

/* Patch 0278: iOS tells a Wi-Fi interface from a wired one by its controller's class (SystemConfiguration looks for "IO80211Controller";
 * with a plain Ethernet controller wifid logs "network interface Ethernet with matching BSD name en0"). */
class IO80211Controller : public IOEthernetController
{
	OSDeclareAbstractStructors(IO80211Controller)
};

OSDefineMetaClassAndAbstractStructors(IO80211Controller, IOEthernetController)

class S8WiFiNet : public IO80211Controller
{
	OSDeclareDefaultStructors(S8WiFiNet)

public:
	IOEthernetInterface *netif;
	IONetworkMedium *med;
	bool relinked;		/* the link was reported again after the interface got its BSD side */
	void relink(void);
	bool active;		/* patch 0282: what en0 reports now, following the association */
	void link(bool on);
	volatile bool up;	/* between enable() and disable(): only then does the interface have its BSD side (gl108: inputPacket before that panics, "_backingIfnet") */
	uint32_t early;		/* frames dropped because the system had not enabled the interface yet */

	virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	virtual IOReturn getHardwareAddress(IOEthernetAddress *addr) APPLE_KEXT_OVERRIDE;
	virtual IOReturn enable(IONetworkInterface *interface) APPLE_KEXT_OVERRIDE;
	virtual IOReturn disable(IONetworkInterface *interface) APPLE_KEXT_OVERRIDE;
	virtual UInt32 outputPacket(mbuf_t m, void *param) APPLE_KEXT_OVERRIDE;
	virtual IOReturn setPromiscuousMode(bool active) APPLE_KEXT_OVERRIDE;
	virtual IOReturn setMulticastMode(bool active) APPLE_KEXT_OVERRIDE;
	virtual IOReturn setMulticastList(IOEthernetAddress *addrs, UInt32 count) APPLE_KEXT_OVERRIDE;
	virtual IONetworkInterface *createInterface(void) APPLE_KEXT_OVERRIDE;
	virtual const OSString *newVendorString() const APPLE_KEXT_OVERRIDE;
	virtual const OSString *newModelString() const APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(S8WiFiNet, IO80211Controller)

static S8WiFiNet *gS8Net;

bool
S8WiFiNet::start(IOService *provider)
{
	OSDictionary *media;
	IONetworkMedium *medium;

	if (!IOEthernetController::start(provider)) {
		IOLog("S8NET: IOEthernetController::start failed\n");
		return false;
	}
	media = OSDictionary::withCapacity(1);
	/* an IEEE 802.11 medium: wifid takes an interface only when SIOCGIFMEDIA says so (ifm_current & 0xe0 == IFM_IEEE80211; patch 0271) */
	medium = IONetworkMedium::medium(kIOMediumIEEE80211Auto, S8NET_SPEED);
	if (media == NULL || medium == NULL) {
		return false;
	}
	IONetworkMedium::addMedium(media, medium);
	publishMediumDictionary(media);
	setCurrentMedium(medium);
	if (!attachInterface((IONetworkInterface **)&netif, false)) {
		IOLog("S8NET: attachInterface failed\n");
		return false;
	}
	netif->setProperty("IOBuiltin", kOSBooleanTrue);
	/* how wifid and IO80211.framework find the Wi-Fi interface (matching on these two); the first built-in Ethernet interface becomes en0 */
	netif->setProperty("IO80211InterfaceRole", "Infrastructure");
	netif->setProperty("IOInterfaceName", "en0");
	setLinkStatus(kIONetworkLinkValid, medium, 0);		/* no link until the radio reports an association */
	med = medium;		/* kept for link() and relink() */
	media->release();
	netif->registerService();
	registerService();
	IOLog("S8NET: controller and Ethernet interface registered, link down until associated\n");
	return true;
}

/* The link was set active before the system had attached the interface to its network stack: report down and up again once it has a name, so that
 * the link events reach whoever listens there (gl113: named en0, never enabled). */
void
S8WiFiNet::relink(void)
{
	relinked = true;
	setLinkStatus(kIONetworkLinkValid, med, 0);
	IOSleep(500);
	if (active) {
		setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, med, S8NET_SPEED);
	}
	IOLog("S8NET: link reported again (%s)\n", active ? "up" : "down");
}

void
S8WiFiNet::link(bool on)
{
	if (on == active) {
		return;
	}
	active = on;
	setLinkStatus(on ? kIONetworkLinkValid | kIONetworkLinkActive : kIONetworkLinkValid, med, on ? S8NET_SPEED : 0);
	IOLog("S8NET: link %s\n", on ? "up" : "down");
}

IOReturn
S8WiFiNet::getHardwareAddress(IOEthernetAddress *addr)
{
	s8wl_mac(addr->bytes);
	return kIOReturnSuccess;
}

IOReturn
S8WiFiNet::enable(IONetworkInterface *interface)
{
	IOLog("S8NET: interface enabled by the system\n");
	up = true;
	return kIOReturnSuccess;
}

IOReturn
S8WiFiNet::disable(IONetworkInterface *interface)
{
	up = false;
	IOLog("S8NET: interface disabled by the system\n");
	return kIOReturnSuccess;
}

UInt32
S8WiFiNet::outputPacket(mbuf_t m, void *param)
{
	int rc = s8wl_tx_mbuf(m);

	freePacket(m);
	return rc == 0 ? kIOReturnOutputSuccess : kIOReturnOutputDropped;
}

IOReturn
S8WiFiNet::setPromiscuousMode(bool active)
{
	return kIOReturnSuccess;
}

IOReturn
S8WiFiNet::setMulticastMode(bool active)
{
	return kIOReturnSuccess;
}

IOReturn
S8WiFiNet::setMulticastList(IOEthernetAddress *addrs, UInt32 count)
{
	return kIOReturnSuccess;
}

IONetworkInterface *
S8WiFiNet::createInterface(void)
{
	S8WiFiInterface *i = new S8WiFiInterface;

	if (i != NULL && !i->init(this)) {
		i->release();
		i = NULL;
	}
	return i;
}

const OSString *
S8WiFiNet::newVendorString() const
{
	return OSString::withCString("Broadcom");
}

const OSString *
S8WiFiNet::newModelString() const
{
	return OSString::withCString("BCM4361 (S8 kernel Wi-Fi)");
}

int
s8net_start(void)
{
	IOService *res = IOService::getResourceService();
	S8WiFiNet *c = new S8WiFiNet;

	if (c == NULL || res == NULL || !c->init((OSDictionary *)NULL)) {
		return -1;
	}
	if (!c->attach(res)) {
		return -2;
	}
	if (!c->start(res)) {
		c->detach(res);
		return -3;
	}
	gS8Net = c;
	{
		/* This macOS-style kernel keeps the registry "busy" until an IOKit daemon reports in, which iOS never does. Release that hold here, now
		 * that the Ethernet interface exists: iOS's configd creates its first network configuration exactly once, when the registry first becomes
		 * quiet (gl115: with the registry quiet before the interface existed it found nothing to add and never tried again). */
		int q = 0;

		if (!(PE_parse_boot_argn("s8iokitquiet", &q, sizeof(q)) && q)) {
			IOService::iokitDaemonLaunched();
			IOLog("S8NET: registry hold released (the interface is registered: the system may now see a quiet registry)\n");
		}
	}
	return 0;
}

void
s8net_input(const unsigned char *frame, unsigned int len)
{
	mbuf_t m;

	if (gS8Net == NULL || gS8Net->netif == NULL) {
		return;
	}
	if (!gS8Net->up) {
		gS8Net->early++;
		return;
	}
	m = gS8Net->allocatePacket(len);
	if (m == NULL) {
		return;
	}
	if (mbuf_len(m) < len) {
		gS8Net->freePacket(m);
		return;
	}
	memcpy(mbuf_data(m), frame, len);
	gS8Net->netif->inputPacket(m, len);
}

void
s8net_relink(void)
{
	if (gS8Net != NULL && gS8Net->netif != NULL) {
		gS8Net->relink();
	}
}

void
s8net_link(int on)
{
	if (gS8Net != NULL && gS8Net->netif != NULL) {
		gS8Net->link(on != 0);
	}
}

void
s8net_status(void)
{
	OSObject *o;
	OSString *name;

	if (gS8Net == NULL || gS8Net->netif == NULL) {
		return;
	}
	o = gS8Net->netif->copyProperty("BSD Name");
	name = OSDynamicCast(OSString, o);
	if (name && !gS8Net->relinked) {
		gS8Net->relink();
	}
	IOLog("S8NET: BSD name %s, unit %u, interface state 0x%x, enabled %d, frames dropped before that %u\n", name ? name->getCStringNoCopy() : "(not named yet)",
	    (unsigned)gS8Net->netif->getUnitNumber(), (unsigned)gS8Net->netif->getInterfaceState(), (int)gS8Net->up, gS8Net->early);
	{
		OSDictionary *match = IOService::serviceMatching("IONetworkStack");
		IOService *stack = match ? IOService::copyMatchingService(match) : NULL;

		IOLog("S8NET: IONetworkStack %s\n", stack ? "is running" : "is NOT running");
		if (stack) {
			stack->release();
		}
		if (match) {
			match->release();
		}
	}
	{	/* iOS's interface namer waits for the registry to become quiet: say what is still busy */
		IORegistryIterator *it = IORegistryIterator::iterateOver(gIOServicePlane, kIORegistryIterateRecursively);
		IORegistryEntry *e;
		unsigned shown = 0, busy = 0;

		IOLog("S8NET: registry busy state of the root %u\n", (unsigned)IOService::getServiceRoot()->getBusyState());
		while (it && (e = it->getNextObject())) {
			IOService *s = OSDynamicCast(IOService, e);

			if (s && s->getBusyState()) {
				IOService *p = s->getProvider();

				busy++;
				if (shown < 24) {
					shown++;
					IOLog("S8NET:   busy %u: %s (%s) under %s\n", (unsigned)s->getBusyState(), s->getName(), s->getMetaClass()->getClassName(),
					    p ? p->getName() : "-");
				}
			}
		}
		IOLog("S8NET: busy registry entries: %u\n", busy);
		if (it) {
			it->release();
		}
	}
	if (o) {
		o->release();
	}
}
