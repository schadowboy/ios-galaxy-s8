/* SPDX-License-Identifier: GPL-2.0-only
 *
 * Item #19: the registry entry iOS's Bluetooth daemon looks for. bt3 trace: bluetoothd asks for a service with IONameMatch "marconi-bt" and then
 * "bluetooth", finds neither and exits with status 0. This publishes a service named "bluetooth" (on real iPhones: the ADT node under uart1) next to
 * the kernel's /dev/uart.bluetooth, and logs what the daemon asks of it next (user client, properties). Nothing is implemented behind it yet.
 * Added to the kernel as iokit/Kernel/arm/S8Bluetooth.cpp; started by the UART tty setup in bsd/dev/a5xelte_touch.c (boot-arg s8bt).
 */
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOLib.h>
#include <sys/proc.h>

class S8Bluetooth : public IOService
{
	OSDeclareDefaultStructors(S8Bluetooth)

public:
	virtual IOReturn newUserClient(task_t task, void *securityID, UInt32 type, OSDictionary *properties, IOUserClient **handler) APPLE_KEXT_OVERRIDE;
	virtual IOReturn setProperties(OSObject *properties) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(S8Bluetooth, IOService)

IOReturn
S8Bluetooth::newUserClient(task_t task, void *securityID, UInt32 type, OSDictionary *properties, IOUserClient **handler)
{
	char name[32];

	proc_selfname(name, sizeof(name));
	IOLog("S8BTNUB: %s asks for a user client, type 0x%x (not implemented yet)\n", name, (unsigned)type);
	return kIOReturnUnsupported;
}

IOReturn
S8Bluetooth::setProperties(OSObject *properties)
{
	char name[32];
	OSDictionary *d = OSDynamicCast(OSDictionary, properties);

	proc_selfname(name, sizeof(name));
	IOLog("S8BTNUB: %s sets properties (%u keys, not implemented yet)\n", name, d ? d->getCount() : 0u);
	return kIOReturnUnsupported;
}

/*
 * The Wi-Fi/Bluetooth combo chip's HAL node. Before it runs a boot script BlueTool asks MobileGestalt for "WifiVendor", which reads "vendor-id"
 * from a service of class AppleOLYHAL (libMobileGestalt: "failed to fetch wifi vendor (no AppleOLYHAL node)") and waits for that class five times;
 * BlueTool's 30 s watchdog ends it first (bt12). The name selects the boot script: BlueTool's iPhone X entries exist only for "MUR" (Murata) and
 * "USI", so the S8's real maker (Semco) matched none (bt13) and "Murata" is reported. The kernel keeps the iPhone's firmware away from the chip
 * (a5xelte_touch.c, s8hci_answered_here). Only this property exists: user clients are refused and logged.
 */
class AppleOLYHAL : public IOService
{
	OSDeclareDefaultStructors(AppleOLYHAL)

public:
	virtual IOReturn newUserClient(task_t task, void *securityID, UInt32 type, OSDictionary *properties, IOUserClient **handler) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(AppleOLYHAL, IOService)

IOReturn
AppleOLYHAL::newUserClient(task_t task, void *securityID, UInt32 type, OSDictionary *properties, IOUserClient **handler)
{
	char name[32];

	proc_selfname(name, sizeof(name));
	IOLog("S8BTNUB: %s asks AppleOLYHAL for a user client, type 0x%x (not implemented)\n", name, (unsigned)type);
	return kIOReturnUnsupported;
}

static void
s8bt_publish_olyhal(void)
{
	AppleOLYHAL *h = new AppleOLYHAL;
	OSString *v = OSString::withCString("Murata");

	if (h == NULL || !h->init()) {
		IOLog("S8BTNUB: could not create AppleOLYHAL\n");
		return;
	}
	h->setName("AppleOLYHAL");
	if (v) {
		h->setProperty("vendor-id", v);
		v->release();
	}
	if (!h->attach(IOService::getResourceService())) {
		IOLog("S8BTNUB: AppleOLYHAL attach failed\n");
		return;
	}
	h->registerService();
	IOLog("S8BTNUB: AppleOLYHAL published (vendor-id Murata)\n");
}

extern "C" void s8bt_publish(void);

extern "C" void
s8bt_publish(void)
{
	static const char compatible[] = "bluetooth,n88";
	S8Bluetooth *n = new S8Bluetooth;
	OSData *c = OSData::withBytes(compatible, sizeof(compatible));

	if (n == NULL || !n->init()) {
		IOLog("S8BTNUB: could not create the entry\n");
		return;
	}
	n->setName("bluetooth");
	if (c) {
		n->setProperty("compatible", c);
		c->release();
	}
	{	/* bluetoothd (FindLocalMacAddress) reads the device address from "local-mac-address" and exits with "No bluetooth on this device" when it
		 * is missing or all zero (bt4). A locally administered stand-in address; the phone's own one stays untouched on its EFS partition. */
		static const uint8_t addr[6] = { 0x02, 0x53, 0x38, 0x42, 0x54, 0x01 };
		OSData *a = OSData::withBytes(addr, sizeof(addr));

		if (a) {
			n->setProperty("local-mac-address", a);
			a->release();
		}
	}
	{	/* BlueTool and bluetoothd pick their driver from "transport-encoding" (0 USB, 1 H4, 4 H5, 6 AppleBT, 7 PCIe, from bluetoothd's own switch);
		 * without it BlueTool took the PCIe path and waited for AppleOLYHAL (bt9). "transport-speed" is what "device -D -S" configures. */
		static const uint32_t encoding = 1, speed = 115200;
		OSData *e = OSData::withBytes(&encoding, sizeof(encoding));
		OSData *s = OSData::withBytes(&speed, sizeof(speed));

		if (e) {
			n->setProperty("transport-encoding", e);
			e->release();
		}
		if (s) {
			n->setProperty("transport-speed", s);
			s->release();
		}
	}
	if (!n->attach(IOService::getResourceService())) {
		IOLog("S8BTNUB: attach failed\n");
		return;
	}
	s8bt_publish_olyhal();          /* first: the daemons start once they see "bluetooth" */
	n->registerService();
	IOLog("S8BTNUB: registry entry \"bluetooth\" published\n");
}
