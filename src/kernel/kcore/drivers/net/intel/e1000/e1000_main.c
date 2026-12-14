#include <device/device_manager.h>

#include <drivers/driver_manager.h>
#include <drivers/net/intel/common.h>
#include <drivers/net/intel/e1000.h>
#include <drivers/serial.h>

// PCI device IDs handled by this driver, taken from Linux's e1000 device ID list (drivers/net/ethernet/intel/e1000/e1000_hw.h).
// Comments are the Linux E1000_DEV_ID_* names.
// Some of these chips may need special handling, they can get broken out into their own specific drivers as needed.
static const wallos_device_id_t e1000_ids[] = {
	{PCI_VENDOR_INTEL, 0x1001}, // 82543GC_FIBER
	{PCI_VENDOR_INTEL, 0x1004}, // 82543GC_COPPER
	{PCI_VENDOR_INTEL, 0x100E}, // 82540EM (most common virtualization target)
	{PCI_VENDOR_INTEL, 0x1015}, // 82540EM_LOM
	{PCI_VENDOR_INTEL, 0x1016}, // 82540EP_LOM
	{PCI_VENDOR_INTEL, 0x1017}, // 82540EP
	{PCI_VENDOR_INTEL, 0x101E}, // 82540EP_LP

	{PCI_VENDOR_INTEL, 0x100F}, // 82545EM_COPPER
	{PCI_VENDOR_INTEL, 0x1011}, // 82545EM_FIBER

	// The 82541 tend to have more rules around them, and are more strict.
	// Shouldn't be *awful* to implement, just wanted to note it.
	{PCI_VENDOR_INTEL, 0x1013}, // 82541EI
	{PCI_VENDOR_INTEL, 0x1018}, // 82541EI_MOBILE
	{PCI_VENDOR_INTEL, 0x1014}, // 82541ER_LOM
	{PCI_VENDOR_INTEL, 0x1078}, // 82541ER
	{PCI_VENDOR_INTEL, 0x1076}, // 82541GI
	{PCI_VENDOR_INTEL, 0x1077}, // 82541GI_MOBILE
	{PCI_VENDOR_INTEL, 0x107C}, // 82541GI_LF

	{PCI_VENDOR_INTEL, 0x1026}, // 82545GM_COPPER
	{PCI_VENDOR_INTEL, 0x1027}, // 82545GM_FIBER
	{PCI_VENDOR_INTEL, 0x1028}, // 82545GM_SERDES

	{PCI_VENDOR_INTEL, 0x1010}, // 82546EB_COPPER
	{PCI_VENDOR_INTEL, 0x1012}, // 82546EB_FIBER
	{PCI_VENDOR_INTEL, 0x101D}, // 82546EB_QUAD_COPPER
	{PCI_VENDOR_INTEL, 0x1079}, // 82546GB_COPPER
	{PCI_VENDOR_INTEL, 0x107A}, // 82546GB_FIBER
	{PCI_VENDOR_INTEL, 0x107B}, // 82546GB_SERDES
	{PCI_VENDOR_INTEL, 0x108A}, // 82546GB_PCIE
	{PCI_VENDOR_INTEL, 0x1099}, // 82546GB_QUAD_COPPER
	{PCI_VENDOR_INTEL, 0x10B5}, // 82546GB_QUAD_COPPER_KSP3

	// Everything below this should be commented out.
	// They are known e1000 devices that are intentionally not implemented.
	// They are all commented with a reason.

	// Has quirks around RCTL/PCI MWI that I dont want to deal with
	// {PCI_VENDOR_INTEL, 0x1000}, // 82542

	// Looking at the spec, these may be really annoying to implement
	// They have a TON of stipulations around them, 300ish references in the 400 page doc doesn't bode well...
	// {PCI_VENDOR_INTEL, 0x1008}, // 82544EI_COPPER
	// {PCI_VENDOR_INTEL, 0x1009}, // 82544EI_FIBER
	// {PCI_VENDOR_INTEL, 0x100C}, // 82544GC_COPPER
	// {PCI_VENDOR_INTEL, 0x100D}, // 82544GC_LOM

	// The 82547GI/EI is constantly referenced in the implementation doc, and it's very annoying
	// it requires a ton of workarounds and doesnt support 64 bit addressing.
	// I'm going to pretend this doesnt exist for now (and likely forever)
	// {PCI_VENDOR_INTEL, 0x1075}, // 82547GI
	// {PCI_VENDOR_INTEL, 0x1019}, // 82547EI
	// {PCI_VENDOR_INTEL, 0x101A}, // 82547EI_MOBILE

	// This is a weird SoC (Intel Atom CE4100, 7w 1c1t 1.2GHz from 2009).
	// Likely wont come across it, and it needs special handling anyway.
	// {PCI_VENDOR_INTEL, 0x2E6E}, // INTEL_CE4100_GBE
};

static int e1000_probe(wallos_device_t* dev) {
	(void) dev;

	// If it attached here, it's an e1000 device.
	// We could probe to make sure it's functional, but we'll discover that in attach anyway.

	return 0;
}

static void e1000_attach(wallos_device_t* dev) {
	intel_attach(dev, &e1000_family);
}

static void e1000_detach(wallos_device_t* dev) {
	intel_detach(dev);
}

static wallos_driver_t e1000_driver = {
	.name = "e1000",

	// Needs to be a PCI device exposing a network MAC
	.match_flags = DEV_INT_PCI | DEV_INT_NET_MAC,
	.match_mask = DEV_INT_PCI | DEV_INT_NET_MAC,

	.id_table = e1000_ids,
	.id_table_count = DM_ID_COUNT(e1000_ids),

	.ops = {
		.attach = e1000_attach,
		.probe = e1000_probe,
		.detach = e1000_detach
	}
};

void e1000_init(void) {
	dm_error_t err = dm_register_driver(&e1000_driver);
	if (err != DM_ERROR_NONE) {
		printf_serial("[E1000] Failed to register driver (%d)\r\n", (int) err);
	}
}