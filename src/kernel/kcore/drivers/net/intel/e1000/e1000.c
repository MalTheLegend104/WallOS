#include <drivers/net/intel/common.h>
#include <drivers/net/intel/e1000.h>

#include <system/timer.h>
#include <wallos_attributes.h>

// We specifically need to do things for this family
// It's a little more strict than others
static uint16_t family_82541x[] = {
	0x1013, // 82541EI
	0x1018, // 82541EI_MOBILE
	0x1014, // 82541ER_LOM
	0x1078, // 82541ER
	0x1076, // 82541GI
	0x1077, // 82541GI_MOBILE
	0x107C, // 82541GI_LF
};
uint16_t family_82541x_size = sizeof(family_82541x) / sizeof(family_82541x[0]);

// Not used yet
// I probably wont come across anything in this family anyway.
// Basically all the e1000 cards are original PCI anyway
// I was initially going to handle these, but really dont want to.
WALLOS_UNUSED static bool is_in_82541x(uint16_t val) {
	for (uint16_t i = 0; i < family_82541x_size; i++) {
		if (family_82541x[i] == val) return true;
	}
	return false;
}

static bool e1000_reset(intel_dev_t* dev) {
	// Has to be read before the reset, the EEPROM present bit is what tells us if the MAC in RAL/RAH is real.
	dev->has_eeprom = (intel_read_reg(dev, E1000_REG_EECD) & E1000_EECD_EE_PRES) != 0;

	intel_prepare_reset(dev);

	uint32_t ctrl = intel_read_reg(dev, E1000_REG_CTRL);
	intel_write_reg(dev, E1000_REG_CTRL, ctrl | E1000_CTRL_RST);

	// There is no completion flag for the EEPROM auto-read on this family.
	// We wait out the reset plus auto-read with a fixed delay (same as Linux).
	busy_wait_ms(5);

	if (!intel_wait_ctrl_rst_clear(dev)) return false;

	intel_mask_irqs(dev);
	return true;
}

/**
 * @brief Configure the link to the default settings that we want.
 * It's all explained in comments in this function
 */
static void e1000_configure_link(intel_dev_t* dev) {
	uint32_t ctrl = intel_read_reg(dev, E1000_REG_CTRL);

	// The spec vaguely tells us to do most of this....

	// SLU (Set Link Up): tells the MAC to bring the link up. Without it the MAC won't talk to the PHY, and we never get link.
	// ASDE (Auto-Speed Detection Enable): once the PHY finishes auto-negotiation, the MAC reads the resolved speed/duplex and configures itself to match.
	// The spec says ASDE should be set together with SLU, so we do both in one write.
	ctrl |= E1000_CTRL_SLU | E1000_CTRL_ASDE;

	// Clear everything we don't want.
	// FRCSPD/FRCDPLX: we don't force speed or duplex. If either is set, ASDE is overridden and the MAC could disagree with what the PHY negotiated.
	// LRST: only meaningful in internal SerDes mode (fiber), where 1b disables auto-negotiation. It's ignored in PHY mode, but the spec says to set it to 0.
	// PHY_RST: setting this holds the PHY in reset, so it must be 0 for the PHY to run.
	// ILOS: inverts the loss-of-signal polarity. This is normally wrong for copper, and doesn't apply to the 82541xx anyway.
	// VME: VLAN mode. We aren't using VLAN tagging, and clearing it means we don't have to manage the VFTA.
	// RFCE/TFCE: flow control. In PHY mode these have to be set explicitly by software, so leaving them clear means flow control stays off.
	ctrl &= ~(E1000_CTRL_FRCSPD | E1000_CTRL_FRCDPLX | E1000_CTRL_LRST | E1000_CTRL_PHY_RST | E1000_CTRL_ILOS | E1000_CTRL_VME | E1000_CTRL_RFCE | E1000_CTRL_TFCE);
	intel_write_reg(dev, E1000_REG_CTRL, ctrl);

	// We aren't using flow control, and the spec says to write these as 0 in that case.
	// This also stops us from advertising or sending pause frames with stale values left over from before reset.
	intel_clear_flow_control(dev);

	// Zero the filter tables (MTA and VFTA)
	intel_clear_filter_tables(dev);
}

static bool e1000_read_mac(intel_dev_t* dev, uint8_t mac[6]) {
	// Without an EEPROM, whatever is in RAL/RAH isn't a real address
	if (!dev->has_eeprom) return false;
	return intel_read_mac_from_ra(dev, mac);
}

const intel_family_t e1000_family = {
	.name = "E1000",
	.rar_count = E1000_RAR_ENTRIES,

	// This is the Linux value for copper
	// The 82542 uses a different value, but it's not bound by this driver anyway
	// Fiber/SerDes would want something else, and I don't really want to deal with them anyway.
	.tipg = E1000_TIPG_COPPER,

	.reset = e1000_reset,
	.configure_link = e1000_configure_link,
	.read_mac = e1000_read_mac,
	// No queue tuning needed, the defaults are fine on this family
	// .tune_queues = NULL,
	// .shutdown = NULL,
};