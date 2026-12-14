#ifndef WALLOS_E1000E_H
#define WALLOS_E1000E_H

#include <drivers/net/intel/common.h>
#include <system/timer.h>

#ifdef __cplusplus
extern "C" {
#endif

	// I have had to scour all sorts of documents from too many sources to figure out all of the documentation for this
	// I have tried to comment everything *not* in the regular spec with where it came from.
	//
	// For reference in all the comments: (<my_name> - <doc_name> - <link>)
	//   82571 - Intel® 82571EB/82572EI Ethernet Controller (https://static.datasheets.com/doc/15982460-intel-jl82571eb875303-ds.pdf)
	//   82574 -  Intel® 82574 Family Gigabit Ethernet Controller Specification Update - https://www.intel.com/content/www/us/en/content-details/320709/specification-update-intel-82574-gbe-controller-family.html
	//   82574 Family - Intel® 82574 GbE Controller Family - https://www.mouser.com/datasheet/2/612/82574l-gbe-controller-datasheet-257697.pdf
	//   Main - PCIe* GbE Controllers Open Source Software Developer’s Manual - https :// www.intel.com/content/dam/www/public/us/en/documents/manuals/pcie-gbe-controllers-open-source-manual.pdf
	//
	// This header is everything shared between the two backends, plus the 8257x-specific definitions, all of which can be traced to a document above.
	// The ICH8-10/I217/I218/I219 definitions are in e1000e_ich.h, which has a disclaimer about how little of that code can be traced to any documentation.

	// ------------------------------------------------------------------------------------------------
	// Families
	// ------------------------------------------------------------------------------------------------

	// 82571 / 82572 / 82573 / 82574 / 82583 (copper)
	extern const intel_family_t e1000e_82571_family;

	// ICH8-10 and the I217/I218/I219 (LPT and newer).
	// See e1000e_ich.h before touching it.
	// PCH (82577/8) and PCH2 (82579) are not supported yet.
	extern const intel_family_t e1000e_ich_lan_family;

	// True if this PCI device ID is one the ich_lan family handles.
	bool e1000e_ich_lan_supports(uint16_t dev_id);

	// ------------------------------------------------------------------------------------------------
	// Registers (e1000e-only)
	// ------------------------------------------------------------------------------------------------

#define E1000E_REG_PBA_ECC 0x01100 //< Packet Buffer ECC (82571)
#define E1000E_REG_RFCTL   0x05008 //< Receive Filter Control
#define E1000E_REG_GCR     0x05B00 //< PCIe Control
#define E1000E_REG_GCR2    0x05B64 //< PCIe Control 2
#define E1000E_REG_TARC0   0x03840 //< Transmit Arbitration Count 0
#define E1000E_REG_TARC1   0x03940 //< Transmit Arbitration Count 1
#define E1000E_REG_TXDCTL0 0x03828 //< Transmit Descriptor Control, queue 0 (same as E1000_REG_TXDCTL)
#define E1000E_REG_TXDCTL1 0x03928 //< Transmit Descriptor Control, queue 1

// ------------------------------------------------------------------------------------------------
// Bits
// ------------------------------------------------------------------------------------------------

#define E1000E_CTRL_MASTER_DISABLE BIT(2)  // stop PCIe bus mastering (before reset)
#define E1000E_STATUS_MASTER_EN    BIT(19) // 1 while the device still has PCIe requests outstanding

#define E1000E_EECD_AUTO_RD BIT(9)  // auto-read of the NVM after reset has completed
#define E1000E_EECD_AUPDEN  BIT(20) // autonomous flash update enable
#define E1000E_EECD_REQ     BIT(6)  // NVM access request
#define E1000E_EECD_GNT     BIT(7)  // NVM access grant

#define E1000E_CTRL_EXT_EE_RST            BIT(13) // reload NVM (flash-backed parts)
#define E1000E_CTRL_EXT_DRV_LOAD          BIT(28) // tells management firmware the driver owns the NIC
#define E1000E_CTRL_EXT_DMA_DYN_GATING_EN BIT(19) // Enables dynamic clock gating of the DMA and MAC

#define E1000E_TCTL_RTLC BIT(24) // retransmit on late collision
#define E1000E_TCTL_MULR BIT(28) // multiple request support (82571/2)

#define E1000E_TXDCTL_WTHRESH              GENMASK(21, 16)
#define E1000E_TXDCTL_DESCRIPTOR_WRITEBACK 0x01010000 // GRAN = 1 (descriptors) and WTHRESH = 1 (write back every descriptor)

// Standard pause frame values
#define E1000E_FC_ADDR_LOW  0x00C28001
#define E1000E_FC_ADDR_HIGH 0x00000100
#define E1000E_FC_TYPE      0x8808

#define E1000E_RAR_ENTRIES 15 // RAL0..RAL14. The 16th slot is left alone, management firmware may use it.

// Everything below this came from a weird spot

// Bit 22 (COUNT_DESC) is reserved in the datasheet I was using, but the spec says to write 1b on the 82571/2 (Section 13.3.68)
// Linux, FreeBSD, and NetBSD all set it on every 8257x and ICH/PCH part, and I couldn't really figure out why
// I assume that if the Linux driver has been working for 20+ years, this is probably fine to always set
#define E1000E_TXDCTL_BIT22 BIT(22)

// I couldn't find these in actual spec sheet anywhere other than the "82571EB/82572EI Ethernet Controller Specification Update"
#define E1000E_RFCTL_IPV6_EX_DIS      BIT(16)
#define E1000E_RFCTL_NEW_IPV6_EXT_DIS BIT(17)

// 82574 Family - I could ONLY find this revision of the doc on Mouser, it was very annoying
// Section 4.6.2 states "GCR bit 22 should be set to 1b by software during initialization"
// It's a reserved bit. The docs list it as a reserve bit. I don't question it.
#define E1000E_GCR_BIT22 BIT(22)

// 82574 - Errata 25 tells us to disable this
#define E1000E_GCR_L1_ACT_WITHOUT_L0S_RX BIT(27)

// Section 6.4 of 82571 - "Intel recommends that this bit be enabled"
// Who am I to not listen?
#define E1000E_PBA_ECC_CORR_EN BIT(0)

	// Shared by both backends (the ICH one uses it too, see e1000e_ich.h).
	// Stops PCIe bus mastering and waits (up to 80ms) for outstanding requests to drain. Non-fatal on timeout.
	static inline void e1000e_disable_pcie_master(intel_dev_t* dev) {
		intel_write_reg(dev, E1000_REG_CTRL, intel_read_reg(dev, E1000_REG_CTRL) | E1000E_CTRL_MASTER_DISABLE);
		for (uint32_t i = 0; i < 800; i++) {
			if (!(intel_read_reg(dev, E1000_REG_STATUS) & E1000E_STATUS_MASTER_EN)) break;
			busy_wait_us(100);
		}
	}

#ifdef __cplusplus
}
#endif

#endif // WALLOS_E1000E_H