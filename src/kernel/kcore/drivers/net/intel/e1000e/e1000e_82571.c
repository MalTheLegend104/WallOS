#include <drivers/net/intel/common.h>
#include <drivers/net/intel/e1000e.h>
#include <drivers/serial.h>

#include <endian_bits.h>
#include <system/timer.h>

// There's probably a better way of doing this, but whatever

typedef enum {
	E1000E_UNKNOWN = 0,
	E1000E_82571,
	E1000E_82572,
	E1000E_82573,
	E1000E_82574,
	E1000E_82583,
} e1000e_type_t;

static e1000e_type_t e1000e_type_of(uint16_t id) {
	switch (id) {
		case 0x105E:
		case 0x105F:
		case 0x1060:
		case 0x10A4:
		case 0x10D5:
		case 0x10A5:
		case 0x10BC:
		case 0x10D9:
		case 0x10DA:
			return E1000E_82571;
		case 0x107D:
		case 0x107E:
		case 0x107F:
		case 0x10B9:
			return E1000E_82572;
		case 0x108B:
		case 0x108C:
		case 0x109A:
			return E1000E_82573;
		case 0x10D3:
		case 0x10F6:
			return E1000E_82574;
		case 0x150C:
			return E1000E_82583;
		default:
			return E1000E_UNKNOWN;
	}
}

static bool e1000e_is_82573_family(e1000e_type_t t) {
	return t == E1000E_82573 || t == E1000E_82574 || t == E1000E_82583;
}

// ------------------------------------------------------------------------------------------------
// Reset
// ------------------------------------------------------------------------------------------------

// Wait for the post-reset NVM auto-read to finish. Returns false on timeout.
static bool e1000e_wait_auto_rd(intel_dev_t* dev) {
	for (uint32_t i = 0; i < 100; i++) { // 100ms
		uint32_t eecd = intel_read_reg(dev, E1000_REG_EECD);
		// All ones means the device isn't answering yet, don't mistake that for "done"
		if (eecd != 0xFFFFFFFF && (eecd & E1000E_EECD_AUTO_RD)) return true;
		busy_wait_ms(1);
	}
	return false;
}

static bool e1000e_reset(intel_dev_t* dev) {
	e1000e_type_t type = e1000e_type_of(dev->dev_id);
	if (type == E1000E_UNKNOWN) {
		printf_serial("[%s] Device %04X isn't an 8257x we know how to reset.\r\n", dev->family->name, (unsigned) dev->dev_id);
		return false;
	}

	// Some of the 82573/4/83 parts have their NVM in hardware-managed flash
	bool flash_hw = false;
	if (e1000e_is_82573_family(type)) {
		uint32_t eecd = intel_read_reg(dev, E1000_REG_EECD);
		// EECD field 16:15 (NVADDS) "This field is set at POR by the NVMT strapping pin"
		// If this field has 0b11 set, it has NVM flash
		flash_hw = FIELD_GET(GENMASK(16, 15), eecd);
		if (flash_hw) {
			// Autonomous flash update has to be off on these
			intel_write_reg(dev, E1000_REG_EECD, eecd & ~E1000E_EECD_AUPDEN);
		}
	}

	// Stop PCIe bus mastering and wait for outstanding requests to drain
	uint32_t ctrl = intel_read_reg(dev, E1000_REG_CTRL);
	intel_write_reg(dev, E1000_REG_CTRL, ctrl | E1000E_CTRL_MASTER_DISABLE);
	for (uint32_t i = 0; i < 800; i++) {
		if (!(intel_read_reg(dev, E1000_REG_STATUS) & E1000E_STATUS_MASTER_EN)) break;
		busy_wait_us(100);
	}

	// Mask interrupts and stop RX/TX
	intel_write_reg(dev, E1000_REG_IMC, 0xFFFFFFFF);
	intel_write_reg(dev, E1000_REG_RCTL, 0);
	intel_write_reg(dev, E1000_REG_TCTL, intel_read_reg(dev, E1000_REG_TCTL) & ~E1000_TCTL_EN);
	intel_flush(dev);
	busy_wait_ms(10);

	ctrl = intel_read_reg(dev, E1000_REG_CTRL);
	intel_write_reg(dev, E1000_REG_CTRL, ctrl | E1000_CTRL_RST);

	// Give the device a moment to actually enter reset before we poll anything
	busy_wait_ms(1);

	if (flash_hw) {
		uint32_t ctrl_ext = intel_read_reg(dev, E1000_REG_CTRL_EXT);
		intel_write_reg(dev, E1000_REG_CTRL_EXT, ctrl_ext | E1000E_CTRL_EXT_EE_RST);
		intel_flush(dev);
		busy_wait_ms(1);
	}

	// The NVM auto-read is the completion signal on this family (unlike the e1000, which just has a fixed delay)
	if (!e1000e_wait_auto_rd(dev)) {
		printf_serial("[%s][WARN] Timed out waiting for EECD.AUTO_RD after reset.\r\n", dev->family->name);
		return false;
	}

	if (type == E1000E_82571 || type == E1000E_82572) {
		// REQ and GNT need to be clear when the NVM is auto-read
		uint32_t eecd = intel_read_reg(dev, E1000_REG_EECD);
		intel_write_reg(dev, E1000_REG_EECD, eecd & ~(E1000E_EECD_REQ | E1000E_EECD_GNT));
	} else if (e1000e_is_82573_family(type)) {
		// The PHY config from the NVM starts after AUTO_RD is set
		// Give it time to finish before anything touches the PHY
		busy_wait_ms(25);
	}

	intel_mask_irqs(dev);
	return true;
}

// ------------------------------------------------------------------------------------------------
// Link
// ------------------------------------------------------------------------------------------------

static void e1000e_configure_link(intel_dev_t* dev) {
	uint32_t ctrl = intel_read_reg(dev, E1000_REG_CTRL);

	// Same idea as the e1000:
	// SLU brings the link up, and the PHY's autoneg result is fed to the MAC on its own, so unlike the e1000 we don't touch ASDE
	// Everything that would force or disturb that is cleared
	ctrl |= E1000_CTRL_SLU;
	ctrl &= ~(E1000_CTRL_FRCSPD | E1000_CTRL_FRCDPLX | E1000_CTRL_LRST | E1000_CTRL_PHY_RST | E1000_CTRL_ILOS | E1000_CTRL_VME | E1000_CTRL_RFCE | E1000_CTRL_TFCE);
	intel_write_reg(dev, E1000_REG_CTRL, ctrl);

	// Flow control stays off (RFCE/TFCE clear), but we program the default values anyway
	// The spec tells us to fill them in, and I don't want to chase a bug caused by this not being set
	intel_write_reg(dev, E1000_REG_FCAL, E1000E_FC_ADDR_LOW);
	intel_write_reg(dev, E1000_REG_FCAH, E1000E_FC_ADDR_HIGH);
	intel_write_reg(dev, E1000_REG_FCT, E1000E_FC_TYPE);
	intel_write_reg(dev, E1000_REG_FCTTV, 0);

	intel_clear_filter_tables(dev);

	// Tell the management firmware that a driver is in charge
	// Reset clears this, so it has to be set here
	// It's cleared again in shutdown()
	uint32_t ctrl_ext = intel_read_reg(dev, E1000_REG_CTRL_EXT);
	intel_write_reg(dev, E1000_REG_CTRL_EXT, ctrl_ext | E1000E_CTRL_EXT_DRV_LOAD);

	// ASPM errata
	// We need to set FLAG2_DISABLE_ASPM_L1 on every chip in this family (errata 13) and FLAG2_DISABLE_ASPM_L0S on the 82573/4/83
	// Without this, link power transitions can cause TX timeouts and hangs
	// This only clears the device side
	e1000e_type_t type = e1000e_type_of(dev->dev_id);
	if (!intel_pci_disable_aspm(dev, e1000e_is_82573_family(type), true)) {
		printf_serial("[%s][WARN] No PCIe capability found, couldn't disable ASPM.\r\n", dev->family->name);
	}
}

// ------------------------------------------------------------------------------------------------
// Queues / errata
// ------------------------------------------------------------------------------------------------

static void e1000e_tune_queues(intel_dev_t* dev) {
	e1000e_type_t type = e1000e_type_of(dev->dev_id);
	uint32_t reg;

	// Descriptor write-back policy
	// With the default thresholds the NIC can hold on to completed TX descriptors and not write back DD
	// This would make us think that we aren't actually sending any packets.
	// I could NOT find the true purpose of BIT22, see the header.
	// Other drivers have it listed as "COUNT_DESC", but I couldn't actually find that in a spec.
	// I know we need to write it though, so...
	reg = intel_read_reg(dev, E1000E_REG_TXDCTL0);
	reg = (reg & ~E1000E_TXDCTL_WTHRESH) | E1000E_TXDCTL_DESCRIPTOR_WRITEBACK | E1000E_TXDCTL_BIT22;
	intel_write_reg(dev, E1000E_REG_TXDCTL0, reg);

	// Queue 1
	// 82571/2 get the full write-back policy, everything else only the E1000E_TXDCTL_BIT22 bit
	reg = intel_read_reg(dev, E1000E_REG_TXDCTL1);
	if (type == E1000E_82571 || type == E1000E_82572) {
		reg = (reg & ~E1000E_TXDCTL_WTHRESH) | E1000E_TXDCTL_DESCRIPTOR_WRITEBACK;
	}
	intel_write_reg(dev, E1000E_REG_TXDCTL1, reg | E1000E_TXDCTL_BIT22);

	// TARC0
	reg = intel_read_reg(dev, E1000E_REG_TARC0);
	reg &= ~(0xFu << 27);
	if (type == E1000E_82571 || type == E1000E_82572) {
		reg |= BIT(23) | BIT(24) | BIT(25) | BIT(26);
	} else if (type == E1000E_82574 || type == E1000E_82583) {
		reg |= BIT(26);
	}
	intel_write_reg(dev, E1000E_REG_TARC0, reg);

	// TARC1 (second queue, only the 82571/2 care)
	if (type == E1000E_82571 || type == E1000E_82572) {
		reg = intel_read_reg(dev, E1000E_REG_TARC1);
		reg &= ~(BIT(29) | BIT(30));
		reg |= BIT(22) | BIT(24) | BIT(25) | BIT(26);
		if (intel_read_reg(dev, E1000_REG_TCTL) & E1000E_TCTL_MULR) {
			reg &= ~BIT(28);
		} else {
			reg |= BIT(28);
		}
		intel_write_reg(dev, E1000E_REG_TARC1, reg);
	}

	if (e1000e_is_82573_family(type)) {
		// CTRL bit 29 off, CTRL_EXT bit 23 off and bit 22 on. These are undocumented-ish errata bits.
		reg = intel_read_reg(dev, E1000_REG_CTRL);
		intel_write_reg(dev, E1000_REG_CTRL, reg & ~BIT(29));

		reg = intel_read_reg(dev, E1000_REG_CTRL_EXT);
		reg &= ~BIT(23);
		reg |= BIT(22);
		intel_write_reg(dev, E1000_REG_CTRL_EXT, reg);

		// init_hw does this for these three too
		reg = intel_read_reg(dev, E1000E_REG_GCR);
		intel_write_reg(dev, E1000E_REG_GCR, reg | E1000E_GCR_L1_ACT_WITHOUT_L0S_RX);
	}

	// Some malformed IPv6 extension headers can hang RX on the 82571/2/3, so don't parse them.
	if (type == E1000E_82571 || type == E1000E_82572 || type == E1000E_82573) {
		reg = intel_read_reg(dev, E1000E_REG_RFCTL);
		intel_write_reg(dev, E1000E_REG_RFCTL, reg | E1000E_RFCTL_IPV6_EX_DIS | E1000E_RFCTL_NEW_IPV6_EXT_DIS);
	}

	if (type == E1000E_82571) {
		reg = intel_read_reg(dev, E1000E_REG_PBA_ECC);
		intel_write_reg(dev, E1000E_REG_PBA_ECC, reg | E1000E_PBA_ECC_CORR_EN);
	}

	// Keep DMA dynamic clock gating off (errata)
	if (type == E1000E_82571 || type == E1000E_82572) {
		reg = intel_read_reg(dev, E1000_REG_CTRL_EXT);
		intel_write_reg(dev, E1000_REG_CTRL_EXT, reg & ~E1000E_CTRL_EXT_DMA_DYN_GATING_EN);
	}

	// Receive packet buffer size in KB, the TX side gets the rest. These are Linux's defaults (the e1000_info .pba field).
	uint32_t pba = 32;
	if (type == E1000E_82571 || type == E1000E_82572) pba = 38;
	else if (type == E1000E_82573) pba = 20;
	intel_write_reg(dev, E1000_REG_PBA, pba);

	if (type == E1000E_82574 || type == E1000E_82583) {
		reg = intel_read_reg(dev, E1000E_REG_GCR);
		intel_write_reg(dev, E1000E_REG_GCR, reg | E1000E_GCR_BIT22);

		// Keep DMA clock gating off (hardware errata)
		reg = intel_read_reg(dev, E1000E_REG_GCR2);
		intel_write_reg(dev, E1000E_REG_GCR2, reg | 1);
	}

	// Retransmit on late collision, same as Linux. PSP is already added by tx_enable.
	dev->tctl_extra |= E1000E_TCTL_RTLC;
}

static void e1000e_shutdown(intel_dev_t* dev) {
	uint32_t ctrl_ext = intel_read_reg(dev, E1000_REG_CTRL_EXT);
	intel_write_reg(dev, E1000_REG_CTRL_EXT, ctrl_ext & ~E1000E_CTRL_EXT_DRV_LOAD);
}

const intel_family_t e1000e_82571_family = {
	.name = "E1000E",
	.rar_count = E1000E_RAR_ENTRIES,

	.tipg = E1000_TIPG_COPPER,

	.reset = e1000e_reset,
	.configure_link = e1000e_configure_link,
	// The NVM auto-read has loaded RAL0/RAH0 by the time reset returns, so the common RAL/RAH reader is right.
	.read_mac = NULL,
	.tune_queues = e1000e_tune_queues,
	.shutdown = e1000e_shutdown,
};