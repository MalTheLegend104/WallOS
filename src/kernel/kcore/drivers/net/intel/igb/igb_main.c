#include <device/device_manager.h>

#include <drivers/driver_manager.h>
#include <drivers/net/intel/common.h>
#include <drivers/serial.h>

// PCI device IDs handled by this driver, taken from Linux's igb device ID list (drivers/net/ethernet/intel/igc/igc_hw.h).
// Comments are the Linux E1000_DEV_ID_* names.
// Some of these chips may need special handling, they can get broken out into their own specific drivers as needed.
static const wallos_device_id_t igb_ids[] = {
	// 82576
	{PCI_VENDOR_INTEL, 0x10C9}, // 82576
	{PCI_VENDOR_INTEL, 0x10E6}, // 82576_FIBER
	{PCI_VENDOR_INTEL, 0x10E7}, // 82576_SERDES
	{PCI_VENDOR_INTEL, 0x10E8}, // 82576_QUAD_COPPER
	{PCI_VENDOR_INTEL, 0x1526}, // 82576_QUAD_COPPER_ET2
	{PCI_VENDOR_INTEL, 0x150A}, // 82576_NS
	{PCI_VENDOR_INTEL, 0x1518}, // 82576_NS_SERDES
	{PCI_VENDOR_INTEL, 0x150D}, // 82576_SERDES_QUAD

	// 82575
	{PCI_VENDOR_INTEL, 0x10A7}, // 82575EB_COPPER
	{PCI_VENDOR_INTEL, 0x10A9}, // 82575EB_FIBER_SERDES
	{PCI_VENDOR_INTEL, 0x10D6}, // 82575GB_QUAD_COPPER

	// 82580
	{PCI_VENDOR_INTEL, 0x150E}, // 82580_COPPER
	{PCI_VENDOR_INTEL, 0x150F}, // 82580_FIBER
	{PCI_VENDOR_INTEL, 0x1510}, // 82580_SERDES
	{PCI_VENDOR_INTEL, 0x1511}, // 82580_SGMII
	{PCI_VENDOR_INTEL, 0x1516}, // 82580_COPPER_DUAL
	{PCI_VENDOR_INTEL, 0x1527}, // 82580_QUAD_FIBER

	// DH89XXCC
	{PCI_VENDOR_INTEL, 0x0438}, // DH89XXCC_SGMII
	{PCI_VENDOR_INTEL, 0x043A}, // DH89XXCC_SERDES
	{PCI_VENDOR_INTEL, 0x043C}, // DH89XXCC_BACKPLANE
	{PCI_VENDOR_INTEL, 0x0440}, // DH89XXCC_SFP

	// I350
	{PCI_VENDOR_INTEL, 0x1521}, // I350_COPPER
	{PCI_VENDOR_INTEL, 0x1522}, // I350_FIBER
	{PCI_VENDOR_INTEL, 0x1523}, // I350_SERDES
	{PCI_VENDOR_INTEL, 0x1524}, // I350_SGMII

	// I210
	{PCI_VENDOR_INTEL, 0x1533}, // I210_COPPER
	{PCI_VENDOR_INTEL, 0x1536}, // I210_FIBER
	{PCI_VENDOR_INTEL, 0x1537}, // I210_SERDES
	{PCI_VENDOR_INTEL, 0x1538}, // I210_SGMII
	{PCI_VENDOR_INTEL, 0x157B}, // I210_COPPER_FLASHLESS
	{PCI_VENDOR_INTEL, 0x157C}, // I210_SERDES_FLASHLESS

	// I211
	{PCI_VENDOR_INTEL, 0x1539}, // I211_COPPER

	// I354
	{PCI_VENDOR_INTEL, 0x1F40}, // I354_BACKPLANE_1GBPS
	{PCI_VENDOR_INTEL, 0x1F41}, // I354_SGMII
	{PCI_VENDOR_INTEL, 0x1F45}, // I354_BACKPLANE_2_5GBPS
};

int igb_probe(wallos_device_t* dev) {
	(void) dev;
	return 0;
}

static void igb_attach(wallos_device_t* dev) {
	(void) dev;
}

static void igb_detach(wallos_device_t* dev) {
	(void) dev;
}

static wallos_driver_t igb_driver = {
	.name = "igb",

	// Needs to be a PCI device exposing a network MAC
	.match_flags = DEV_INT_PCI | DEV_INT_NET_MAC,
	.match_mask = DEV_INT_PCI | DEV_INT_NET_MAC,

	.id_table = igb_ids,
	.id_table_count = DM_ID_COUNT(igb_ids),

	.ops = {
		.attach = igb_attach,
		.probe = igb_probe,
		.detach = igb_detach
	}
};

void igb_init(void) {
	dm_error_t err = dm_register_driver(&igb_driver);
	if (err != DM_ERROR_NONE) {
		printf_serial("[IGB] Failed to register driver (%d)\r\n", (int) err);
	}
}