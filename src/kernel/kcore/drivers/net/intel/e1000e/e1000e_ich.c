// ===============================================================================================
// DISCLAIMER: This driver was written with very heavy AI use.
// I normally try to avoid using AI in any of my OS code, but due to lack of documentation, it felt impossible to reasonably do without it.
// I have isolated all the AI work to only this and the header file (e1000e_ich.h).
// If things seem out of place or weird, this is why.
// ===============================================================================================
// Most of the PCH/ICH implementation details are virtually impossible to find. See drivers/net/intel/e1000e_ich.h.
// ===============================================================================================

#include <drivers/net/intel/common.h>
#include <drivers/net/intel/e1000e.h>
#include <drivers/net/intel/e1000e_ich.h>
#include <drivers/serial.h>

#include <memory/kernel_alloc.h>
#include <stdio.h>
#include <system/timer.h>

// Order matters: generations are compared with < and >=
typedef enum {
	ICH_UNKNOWN = 0,
	ICH_ICH8,
	ICH_ICH9,
	ICH_ICH10,
	ICH_PCH,
	ICH_PCH2,
	ICH_PCH_LPT,
	ICH_PCH_SPT,
	ICH_PCH_CNP,
	ICH_PCH_TGP,
	ICH_PCH_ADP,
	ICH_PCH_MTP,
	ICH_PCH_LNP,
	ICH_PCH_PTP,
	ICH_PCH_NVP,
} ich_type_t;

typedef struct {
	ich_type_t type;
	uint32_t phy_id; // read during the accessibility check
	bool phy_inited; // the LANPHYPC/ULP/SMBus flow has run (once only, not on every reset)
} ich_priv_t;

// ------------------------------------------------------------------------------------------------
// Device ID -> generation
// ------------------------------------------------------------------------------------------------

static ich_type_t ich_type_of(uint16_t id) {
	switch (id) {
		case 0x1501:
		case 0x1049:
		case 0x104A:
		case 0x104B:
		case 0x104C:
		case 0x10C4:
		case 0x10C5:
		case 0x104D:
			return ICH_ICH8;
		case 0x10BD:
		case 0x10E5:
		case 0x10F5:
		case 0x10BF:
		case 0x10CB:
		case 0x294C:
		case 0x10C0:
		case 0x10C3:
		case 0x10C2:
		case 0x10CC:
		case 0x10CD:
		case 0x10CE: // ICH10 "R" BM parts, treated as ICH9
			return ICH_ICH9;
		case 0x10DE:
		case 0x10DF:
		case 0x1525:
			return ICH_ICH10;

			// ICH_PCH (0x10EA 0x10EB 0x10EF 0x10F0) and ICH_PCH2 (0x1502 0x1503) are deliberately unsupported.

		case 0x153A:
		case 0x153B:
		case 0x155A:
		case 0x1559:
		case 0x15A0:
		case 0x15A1:
		case 0x15A2:
		case 0x15A3:
			return ICH_PCH_LPT;
		case 0x156F:
		case 0x1570:
		case 0x15B7:
		case 0x15B8:
		case 0x15B9:
		case 0x15D7:
		case 0x15D8:
		case 0x15E3:
		case 0x15D6:
		case 0x0D53:
		case 0x0D55: // CMP I219 LM12/V12, treated as SPT
			return ICH_PCH_SPT;
		case 0x15BD:
		case 0x15BE:
		case 0x15BB:
		case 0x15BC: // CNP
		case 0x15DF:
		case 0x15E0:
		case 0x15E1:
		case 0x15E2: // ICP
		case 0x0D4E:
		case 0x0D4F:
		case 0x0D4C:
		case 0x0D4D: // CMP (LM10/V10/LM11/V11)
			return ICH_PCH_CNP;
		case 0x15FB:
		case 0x15FC:
		case 0x15F9:
		case 0x15FA:
		case 0x15F4:
		case 0x15F5:
			return ICH_PCH_TGP;
		case 0x1A1E:
		case 0x1A1F:
		case 0x1A1C:
		case 0x1A1D:
		case 0x0DC7:
		case 0x0DC8:
		case 0x0DC5:
		case 0x0DC6:
		case 0x550C:
		case 0x550D:
			return ICH_PCH_ADP;
		case 0x550A:
		case 0x550B:
		case 0x550E:
		case 0x550F:
		case 0x5510:
		case 0x5511: // LNP
		case 0x57A0:
		case 0x57A1: // ARL
			return ICH_PCH_MTP;
		case 0x57B3:
		case 0x57B4:
		case 0x57B7:
		case 0x57B8:
		case 0x57B9:
		case 0x57BA: // NVL
			return ICH_PCH_PTP;
		default:
			return ICH_UNKNOWN;
	}
}

bool e1000e_ich_lan_supports(uint16_t dev_id) {
	return ich_type_of(dev_id) != ICH_UNKNOWN;
}

// ------------------------------------------------------------------------------------------------
// SWFLAG: software ownership of the PHY and shared CSRs
// ------------------------------------------------------------------------------------------------

static bool ich_swflag_acquire(intel_dev_t* dev) {
	uint32_t extcnf = 0;
	uint32_t timeout = E1000_SWFLAG_ACQUIRE_TIMEOUT_MS;

	// Wait for any other software to let go of it
	while (timeout) {
		extcnf = intel_read_reg(dev, E1000E_REG_EXTCNF_CTRL);
		if (!(extcnf & E1000_EXTCNF_CTRL_SWFLAG)) break;
		busy_wait_ms(1);
		timeout--;
	}
	if (!timeout) return false;

	// Take it, then wait for the hardware to confirm we actually have it (firmware can win the race)
	intel_write_reg(dev, E1000E_REG_EXTCNF_CTRL, extcnf | E1000_EXTCNF_CTRL_SWFLAG);

	timeout = E1000_SWFLAG_TAKE_TIMEOUT_MS;
	while (timeout) {
		extcnf = intel_read_reg(dev, E1000E_REG_EXTCNF_CTRL);
		if (extcnf & E1000_EXTCNF_CTRL_SWFLAG) return true;
		busy_wait_ms(1);
		timeout--;
	}

	// FW or HW has it. Back out.
	intel_write_reg(dev, E1000E_REG_EXTCNF_CTRL, extcnf & ~E1000_EXTCNF_CTRL_SWFLAG);
	return false;
}

static void ich_swflag_release(intel_dev_t* dev) {
	uint32_t extcnf = intel_read_reg(dev, E1000E_REG_EXTCNF_CTRL);
	if (extcnf & E1000_EXTCNF_CTRL_SWFLAG) {
		intel_write_reg(dev, E1000E_REG_EXTCNF_CTRL, extcnf & ~E1000_EXTCNF_CTRL_SWFLAG);
	}
}

// ------------------------------------------------------------------------------------------------
// PHY access (HV-style paged registers). The caller holds the SWFLAG.
// ------------------------------------------------------------------------------------------------

static bool ich_phy_access(intel_dev_t* dev, uint32_t phy_reg, uint16_t* data, bool read) {
	uint32_t page = phy_reg >> 5;
	uint8_t reg = phy_reg & 0x1F;

	// Pages at or above 768 are reached at MDIO address 1, everything else at address 2
	uint8_t phy_addr = (page >= ICH_PHY_HV_PAGE_START) ? 1 : 2;

	// Page 800 (wakeup registers) needs its own access sequence, and pages 1..767 are debug registers. Neither is
	// implemented, so refuse: a plain page-select access would silently hit the wrong thing.
	if (page == ICH_PHY_WUC_PAGE || (page > 0 && page < ICH_PHY_HV_PAGE_START)) return false;

	// Page 768 is the "page 0" alias for the registers that sit at address 1
	if (page == ICH_PHY_HV_PAGE_START) page = 0;

	// The first 16 registers are visible on every page, the rest need the page selected first
	if (reg > ICH_PHY_MULTI_PAGE_MAX) {
		if (!intel_mdi_write(dev, (uint16_t) (page << 5), ICH_PHY_PAGE_SELECT, phy_addr, true)) return false;
	}

	if (read) return intel_mdi_read(dev, reg, phy_addr, data);
	return intel_mdi_write(dev, *data, reg, phy_addr, true);
}

static inline bool ich_phy_read(intel_dev_t* dev, uint32_t phy_reg, uint16_t* out) {
	return ich_phy_access(dev, phy_reg, out, true);
}

static inline bool ich_phy_write(intel_dev_t* dev, uint32_t phy_reg, uint16_t value) {
	return ich_phy_access(dev, phy_reg, &value, false);
}

// ------------------------------------------------------------------------------------------------
// Reset blocking, PHY reset
// ------------------------------------------------------------------------------------------------

// True if the ME is blocking PHY resets.
static bool ich_reset_blocked(intel_dev_t* dev) {
	for (int i = 0; i < 30; i++) {
		if (intel_read_reg(dev, E1000E_REG_FWSM) & E1000_FWSM_RSPCIPHY) return false;
		busy_wait_ms(10);
	}
	return true;
}

static void ich_get_cfg_done(intel_dev_t* dev, ich_type_t type);

// e1000e_phy_hw_reset_generic: pulse CTRL.PHY_RST under the SWFLAG, then wait for config-done.
// Does nothing if the ME is blocking PHY resets.
static void ich_phy_hw_reset(intel_dev_t* dev, ich_type_t type) {
	if (ich_reset_blocked(dev)) return;

	// The ME can touch the PHY too, so hold the SWFLAG across the pulse. Give up on the reset if we can't get it.
	if (!ich_swflag_acquire(dev)) return;

	uint32_t ctrl = intel_read_reg(dev, E1000_REG_CTRL);
	intel_write_reg(dev, E1000_REG_CTRL, ctrl | E1000_CTRL_PHY_RST);
	intel_flush(dev);
	busy_wait_us(100); // phy->reset_delay_us on these parts

	intel_write_reg(dev, E1000_REG_CTRL, ctrl);
	intel_flush(dev);
	busy_wait_us(300);

	ich_swflag_release(dev);

	// The ICH-specific wait (LAN_INIT_DONE or auto-read, then clear PHYRA), not the generic 10ms sleep
	ich_get_cfg_done(dev, type);
}

// ------------------------------------------------------------------------------------------------
// PCH PHY bring-up: accessibility, LANPHYPC, ULP
// ------------------------------------------------------------------------------------------------

// Caller holds the SWFLAG.
static bool ich_phy_is_accessible(intel_dev_t* dev, ich_priv_t* p) {
	uint16_t id1 = 0, id2 = 0;
	uint32_t phy_id = 0;

	for (int retry = 0; retry < 2; retry++) {
		if (!ich_phy_read(dev, MII_PHYSID1, &id1) || id1 == 0xFFFF) continue;
		phy_id = (uint32_t) id1 << 16;

		if (!ich_phy_read(dev, MII_PHYSID2, &id2) || id2 == 0xFFFF) {
			phy_id = 0;
			continue;
		}
		phy_id |= (uint32_t) id2 & E1000_PHY_REVISION_MASK;
		break;
	}

	// First time through we accept any valid ID, after that it has to match
	if (p->phy_id) {
		if (p->phy_id != phy_id) return false;
	} else if (phy_id) {
		p->phy_id = phy_id;
	} else {
		return false;
	}

	if (p->type >= ICH_PCH_LPT) {
		// Only unforce SMBus if the ME is not active
		if (!(intel_read_reg(dev, E1000E_REG_FWSM) & E1000_FWSM_FW_VALID)) {
			// Unforce SMBus mode in the PHY. Switching the interface always errors the MDI, so the result is ignored.
			uint16_t smb = 0;
			ich_phy_read(dev, CV_SMB_CTRL, &smb);
			smb &= ~CV_SMB_CTRL_FORCE_SMBUS;
			ich_phy_write(dev, CV_SMB_CTRL, smb);

			// Unforce SMBus mode in the MAC
			uint32_t ctrl_ext = intel_read_reg(dev, E1000_REG_CTRL_EXT);
			intel_write_reg(dev, E1000_REG_CTRL_EXT, ctrl_ext & ~E1000_CTRL_EXT_FORCE_SMBUS);
		}
	}

	return true;
}

// Power-cycles the PHY. Caller holds the SWFLAG.
static void ich_toggle_lanphypc(intel_dev_t* dev, ich_type_t type) {
	// Set Phy Config Counter to 50msec
	uint32_t fextnvm3 = intel_read_reg(dev, E1000E_REG_FEXTNVM3);
	fextnvm3 &= ~E1000_FEXTNVM3_PHY_CFG_COUNTER_MASK;
	fextnvm3 |= E1000_FEXTNVM3_PHY_CFG_COUNTER_50MSEC;
	intel_write_reg(dev, E1000E_REG_FEXTNVM3, fextnvm3);

	// Toggle the LANPHYPC value bit
	uint32_t ctrl = intel_read_reg(dev, E1000_REG_CTRL);
	ctrl |= E1000_CTRL_LANPHYPC_OVERRIDE;
	ctrl &= ~E1000_CTRL_LANPHYPC_VALUE;
	intel_write_reg(dev, E1000_REG_CTRL, ctrl);
	intel_flush(dev);
	busy_wait_us(15);
	ctrl &= ~E1000_CTRL_LANPHYPC_OVERRIDE;
	intel_write_reg(dev, E1000_REG_CTRL, ctrl);
	intel_flush(dev);

	if (type < ICH_PCH_LPT) {
		busy_wait_ms(50);
	} else {
		// Wait for the "LANPHYPC complete" indication (up to ~100ms), then the PHY needs a moment to settle
		uint16_t count = 20;
		do {
			busy_wait_ms(5);
		} while (!(intel_read_reg(dev, E1000_REG_CTRL_EXT) & E1000_CTRL_EXT_LPCD) && count--);
		busy_wait_ms(30);
	}
}

// Only for MTP and newer only. Caller holds the SWFLAG.
// K1 is enabled by default after a MAC reset. This switches its power-down state from P0s to P1 and lengthens the
// exit timeout.
static bool ich_reconfigure_k1(intel_dev_t* dev, ich_type_t type) {
	if (type < ICH_PCH_MTP) return true;

	uint32_t fextnvm12 = intel_read_reg(dev, E1000E_REG_FEXTNVM12);
	fextnvm12 &= ~E1000_FEXTNVM12_PHYPD_CTRL_MASK;
	fextnvm12 |= E1000_FEXTNVM12_PHYPD_CTRL_P1;
	intel_write_reg(dev, E1000E_REG_FEXTNVM12, fextnvm12);
	busy_wait_ms(1); // let the interface settle

	uint16_t timeout = 0;
	if (!ich_phy_read(dev, I217_PHY_TIMEOUTS_REG, &timeout)) return false;
	timeout &= ~I217_PHY_TIMEOUTS_K1_EXIT_TO_MASK;
	timeout |= 0xF00;
	return ich_phy_write(dev, I217_PHY_TIMEOUTS_REG, timeout);
}

// The I217 and I218 v1/v2 don't have ULP. Returns false on failure.
static bool ich_disable_ulp(intel_dev_t* dev, ich_priv_t* p, bool force) {
	if (p->type < ICH_PCH_LPT) return true;
	switch (dev->dev_id) {
		case 0x153A:
		case 0x153B:
		case 0x15A0:
		case 0x15A1: // I217 LM/V, I218 LM2/V2
			return true;
		default:
			break;
	}

	uint32_t mac_reg;
	uint16_t phy_reg;
	bool ok = true;

	if (intel_read_reg(dev, E1000E_REG_FWSM) & E1000_FWSM_FW_VALID) {
		// The ME owns ULP, ask it to leave ULP mode in the PHY
		if (force) {
			mac_reg = intel_read_reg(dev, E1000E_REG_H2ME);
			mac_reg &= ~E1000_H2ME_ULP;
			mac_reg |= E1000_H2ME_ENFORCE_SETTINGS;
			intel_write_reg(dev, E1000E_REG_H2ME, mac_reg);
		}

		// Poll up to 2.5 seconds for the ME to clear ULP_CFG_DONE
		int i = 0;
		while (intel_read_reg(dev, E1000E_REG_FWSM) & E1000_FWSM_ULP_CFG_DONE) {
			if (i++ == 250) {
				ok = false;
				break;
			}
			busy_wait_ms(10);
		}

		if (ok) {
			mac_reg = intel_read_reg(dev, E1000E_REG_H2ME);
			mac_reg &= force ? ~E1000_H2ME_ENFORCE_SETTINGS : ~E1000_H2ME_ULP;
			intel_write_reg(dev, E1000E_REG_H2ME, mac_reg);
		}
		return ok;
	}

	// No ME, do it ourselves through the PHY
	if (!ich_swflag_acquire(dev)) return false;

	if (force) ich_toggle_lanphypc(dev, p->type);

	// Unforce SMBus mode in the PHY
	if (!ich_phy_read(dev, CV_SMB_CTRL, &phy_reg)) {
		// The MAC might be in PCIe mode, so temporarily force SMBus mode in order to access the PHY
		mac_reg = intel_read_reg(dev, E1000_REG_CTRL_EXT);
		intel_write_reg(dev, E1000_REG_CTRL_EXT, mac_reg | E1000_CTRL_EXT_FORCE_SMBUS);
		busy_wait_ms(50);

		if (!ich_phy_read(dev, CV_SMB_CTRL, &phy_reg)) {
			ok = false;
			goto release;
		}
	}
	phy_reg &= ~CV_SMB_CTRL_FORCE_SMBUS;
	ich_phy_write(dev, CV_SMB_CTRL, phy_reg);

	// Unforce SMBus mode in the MAC
	mac_reg = intel_read_reg(dev, E1000_REG_CTRL_EXT);
	intel_write_reg(dev, E1000_REG_CTRL_EXT, mac_reg & ~E1000_CTRL_EXT_FORCE_SMBUS);

	// When ULP mode was previously entered, K1 was disabled by the hardware. Re-enable K1 in the PHY.
	if (!ich_phy_read(dev, HV_PM_CTRL, &phy_reg)) {
		ok = false;
		goto release;
	}
	phy_reg |= HV_PM_CTRL_K1_ENABLE;
	ich_phy_write(dev, HV_PM_CTRL, phy_reg);

	// Clear the ULP enabled configuration
	if (!ich_phy_read(dev, I218_ULP_CONFIG1, &phy_reg)) {
		ok = false;
		goto release;
	}
	phy_reg &= ~(I218_ULP_CONFIG1_IND | I218_ULP_CONFIG1_STICKY_ULP | I218_ULP_CONFIG1_RESET_TO_SMBUS | I218_ULP_CONFIG1_WOL_HOST | I218_ULP_CONFIG1_INBAND_EXIT | I218_ULP_CONFIG1_EN_ULP_LANPHYPC | I218_ULP_CONFIG1_DIS_CLR_STICKY_ON_PERST | I218_ULP_CONFIG1_DISABLE_SMB_PERST);
	ich_phy_write(dev, I218_ULP_CONFIG1, phy_reg);

	// Commit the ULP changes by starting auto ULP configuration
	phy_reg |= I218_ULP_CONFIG1_START;
	ich_phy_write(dev, I218_ULP_CONFIG1, phy_reg);

	// Clear "disable SMBus release on PERST#" in the MAC
	mac_reg = intel_read_reg(dev, E1000E_REG_FEXTNVM7);
	intel_write_reg(dev, E1000E_REG_FEXTNVM7, mac_reg & ~E1000_FEXTNVM7_DISABLE_SMB_PERST);

release:
	ich_swflag_release(dev);
	if (force) {
		ich_phy_hw_reset(dev, p->type);
		busy_wait_ms(50);
	}
	return ok;
}

// For the LPT and newer parts. Returns false if the PHY couldn't be reached.
static bool ich_init_phy_workarounds(intel_dev_t* dev, ich_priv_t* p) {
	// ULP state is unknowable at this point, so force it off
	if (!ich_disable_ulp(dev, p, true)) {
		printf_serial("[%s][WARN] Failed to disable ULP.\r\n", dev->family->name);
	}

	if (!ich_swflag_acquire(dev)) {
		printf_serial("[%s][WARN] Couldn't take PHY ownership for the init flow.\r\n", dev->family->name);
		return false;
	}

	bool ok = true;

	// K1 first (MTP and newer). The PHY might not be accessible yet, so ignore failure.
	(void) ich_reconfigure_k1(dev, p->type);

	// The MAC-PHY interconnect may be in SMBus mode. If the PHY is inaccessible and resetting it isn't blocked,
	// toggle LANPHYPC to force the interconnect back to PCIe mode.
	if (!ich_phy_is_accessible(dev, p)) {
		// Before toggling LANPHYPC, see if the PHY is accessible by forcing the MAC to SMBus mode first
		uint32_t ctrl_ext = intel_read_reg(dev, E1000_REG_CTRL_EXT);
		intel_write_reg(dev, E1000_REG_CTRL_EXT, ctrl_ext | E1000_CTRL_EXT_FORCE_SMBUS);

		// Give the MAC time to finish any retries from earlier PHY read attempts
		busy_wait_ms(50);

		if (!ich_phy_is_accessible(dev, p)) {
			if (ich_reset_blocked(dev)) {
				printf_serial("[%s][WARN] LANPHYPC toggle blocked by the ME.\r\n", dev->family->name);
				ok = false;
			} else {
				ich_toggle_lanphypc(dev, p->type);

				if (!ich_phy_is_accessible(dev, p)) {
					// Toggling LANPHYPC brings the PHY out of SMBus mode, so make sure the MAC is out of it as well
					ctrl_ext = intel_read_reg(dev, E1000_REG_CTRL_EXT);
					intel_write_reg(dev, E1000_REG_CTRL_EXT, ctrl_ext & ~E1000_CTRL_EXT_FORCE_SMBUS);

					if (!ich_phy_is_accessible(dev, p)) ok = false;
				}
			}
		}
	}

	ich_swflag_release(dev);

	if (ok) {
		// Reset the PHY before anything else touches it, so it's in a known good state
		if (ich_reset_blocked(dev)) {
			printf_serial("[%s][WARN] PHY reset is blocked by the ME.\r\n", dev->family->name);
		} else {
			ich_phy_hw_reset(dev, p->type);
			if (ich_reset_blocked(dev)) {
				printf_serial("[%s][WARN] The ME blocked access to the PHY after reset.\r\n", dev->family->name);
			} else if (p->type >= ICH_PCH_MTP) {
				// The PHY reset put K1 back to its defaults
				if (ich_swflag_acquire(dev)) {
					if (!ich_reconfigure_k1(dev, p->type)) {
						printf_serial("[%s][WARN] Failed to reconfigure K1 parameters.\r\n", dev->family->name);
					}
					ich_swflag_release(dev);
				}
			}
		}
	}

	return ok;
}

// ------------------------------------------------------------------------------------------------
// Reset
// ------------------------------------------------------------------------------------------------

static void ich_get_cfg_done(intel_dev_t* dev, ich_type_t type) {
	if (type >= ICH_ICH10) {
		// Wait for the hardware to say it has finished the basic PHY config, then clear it for the next time
		uint32_t loop = 1500;
		uint32_t data;
		do {
			data = intel_read_reg(dev, E1000_REG_STATUS) & E1000_STATUS_LAN_INIT_DONE;
			busy_wait_us(150);
		} while (!data && --loop);

		if (loop == 0) {
			printf_serial("[%s][WARN] LAN_INIT_DONE never set.\r\n", dev->family->name);
		}

		intel_write_reg(dev, E1000_REG_STATUS, intel_read_reg(dev, E1000_REG_STATUS) & ~E1000_STATUS_LAN_INIT_DONE);
	} else {
		// ICH8/9 use the NVM auto-read. Not completing is not an error here, it happens with no EEPROM and
		// returning an error would prevent link.
		for (uint32_t i = 0; i < 100; i++) {
			if (intel_read_reg(dev, E1000_REG_EECD) & E1000E_EECD_AUTO_RD) break;
			busy_wait_ms(1);
		}
	}

	// Clear the "PHY reset asserted" bit
	uint32_t status = intel_read_reg(dev, E1000_REG_STATUS);
	if (status & E1000_STATUS_PHYRA) {
		intel_write_reg(dev, E1000_REG_STATUS, status & ~E1000_STATUS_PHYRA);
	}
}

static bool ich_reset(intel_dev_t* dev) {
	ich_priv_t* p = (ich_priv_t*) dev->family_data;
	if (!p) {
		p = kcalloc(1, sizeof(ich_priv_t));
		if (!p) return false;
		dev->family_data = p;
	}

	p->type = ich_type_of(dev->dev_id);
	if (p->type == ICH_UNKNOWN) {
		printf_serial("[%s] Device %04X isn't an ICH/PCH we support.\r\n", dev->family->name, (unsigned) dev->dev_id);
		kfree(p);
		dev->family_data = NULL;
		return false;
	}

	// On I217 and newer the PHY may be hidden behind SMBus or ULP, so sort that out before anything else.
	// Failure isn't fatal for the MAC, we just won't get a link.
	// Only done on the first reset.
	if (p->type >= ICH_PCH_LPT && !p->phy_inited) {
		p->phy_inited = true;
		if (!ich_init_phy_workarounds(dev, p)) {
			printf_serial("[%s][WARN] PHY isn't accessible, link is unlikely to come up.\r\n", dev->family->name);
		}
	}

	// SPT+: disable the MULR fix in FEXTNVM11 on every reset
	// The ring flush itself isn't done (it needs PCI config access to the DESCRING status), see the header.
	if (p->type >= ICH_PCH_SPT) {
		uint32_t fextnvm11 = intel_read_reg(dev, E1000E_REG_FEXTNVM11);
		intel_write_reg(dev, E1000E_REG_FEXTNVM11, fextnvm11 | E1000_FEXTNVM11_DISABLE_MULR_FIX);
	}

	e1000e_disable_pcie_master(dev);

	intel_write_reg(dev, E1000_REG_IMC, 0xFFFFFFFF);
	intel_write_reg(dev, E1000_REG_RCTL, 0);
	intel_write_reg(dev, E1000_REG_TCTL, E1000_TCTL_PSP);
	intel_flush(dev);
	busy_wait_ms(10);

	// Workaround for ICH8 bit corruption issue in FIFO memory
	if (p->type == ICH_ICH8) {
		intel_write_reg(dev, E1000_REG_PBA, E1000_PBA_8K);
		intel_write_reg(dev, E1000E_REG_PBS, E1000_PBS_16K);
	}

	uint32_t ctrl = intel_read_reg(dev, E1000_REG_CTRL);

	// Reset the MAC and PHY together so the interface between them is reset too, unless the ME is blocking PHY resets.
	bool phy_reset = !ich_reset_blocked(dev);
	if (phy_reset) ctrl |= E1000_CTRL_PHY_RST;

	// Own the PHY across the reset. The hardware drops the flag itself when it resets.
	(void) ich_swflag_acquire(dev);

	intel_write_reg(dev, E1000_REG_CTRL, ctrl | E1000_CTRL_RST);
	// No flush here
	// Linux notes that it hangs the hardware
	busy_wait_ms(20);

	if (phy_reset) {
		ich_get_cfg_done(dev, p->type);

		// Let the hardware settle after the PHY reset
		busy_wait_ms(10);

		// Clear the host wakeup bit. The ICH8-10 PHYs (IGP3/IFE/BM) don't have this register, and ich_phy_access()
		// only does HV-style access anyway.
		if (p->type >= ICH_PCH_LPT) {
			uint16_t reg = 0;
			if (ich_swflag_acquire(dev)) {
				if (ich_phy_read(dev, BM_PORT_GEN_CFG, &reg)) {
					reg &= ~BM_WUC_HOST_WU_BIT;
					ich_phy_write(dev, BM_PORT_GEN_CFG, reg);
				}
				ich_swflag_release(dev);
			}
		}
	}

	intel_mask_irqs(dev);

	uint32_t kabgtxd = intel_read_reg(dev, E1000E_REG_KABGTXD);
	intel_write_reg(dev, E1000E_REG_KABGTXD, kabgtxd | E1000_KABGTXD_BGSQLBIAS);

	// The reset value of DPG_EN is 1, clear it to prevent unexpected autonomous power gating
	if (p->type >= ICH_PCH_PTP) {
		uint32_t ctrl_ext = intel_read_reg(dev, E1000_REG_CTRL_EXT);
		intel_write_reg(dev, E1000_REG_CTRL_EXT, ctrl_ext & ~E1000_CTRL_EXT_DPG_EN);
	}

	return true;
}

// ------------------------------------------------------------------------------------------------
// Kumeran (the MAC-to-PHY link on ICH8-10), needs the SWFLAG
// ------------------------------------------------------------------------------------------------

static bool ich_kmrn_write(intel_dev_t* dev, uint32_t offset, uint16_t data) {
	if (!ich_swflag_acquire(dev)) return false;
	intel_write_reg(dev, E1000E_REG_KMRNCTRLSTA, ((offset << E1000_KMRNCTRLSTA_OFFSET_SHIFT) & E1000_KMRNCTRLSTA_OFFSET) | data);
	intel_flush(dev);
	busy_wait_us(2);
	ich_swflag_release(dev);
	return true;
}

static bool ich_kmrn_read(intel_dev_t* dev, uint32_t offset, uint16_t* data) {
	if (!ich_swflag_acquire(dev)) return false;
	intel_write_reg(dev, E1000E_REG_KMRNCTRLSTA, ((offset << E1000_KMRNCTRLSTA_OFFSET_SHIFT) & E1000_KMRNCTRLSTA_OFFSET) | E1000_KMRNCTRLSTA_REN);
	intel_flush(dev);
	busy_wait_us(2);
	*data = (uint16_t) (intel_read_reg(dev, E1000E_REG_KMRNCTRLSTA) & 0xFFFF);
	ich_swflag_release(dev);
	return true;
}

// ------------------------------------------------------------------------------------------------
// Link
// ------------------------------------------------------------------------------------------------

// Like intel_clear_filter_tables(), but takes the entry counts
// These parts only have 32 MTA entries, not 128 (the registers after them are reserved).
static void ich_clear_filter_tables(intel_dev_t* dev, uint32_t mta_entries, uint32_t vfta_entries) {
	for (uint32_t i = 0; i < mta_entries; i++) intel_write_reg(dev, E1000_REG_MTA + i * 4, 0);
	for (uint32_t i = 0; i < vfta_entries; i++) intel_write_reg(dev, E1000_REG_VFTA + i * 4, 0);
}

static void ich_configure_link(intel_dev_t* dev) {
	ich_priv_t* p = (ich_priv_t*) dev->family_data;

	uint32_t ctrl = intel_read_reg(dev, E1000_REG_CTRL);
	ctrl |= E1000_CTRL_SLU;
	// No forced speed/duplex or VLAN mode. Flow control stays off.
	ctrl &= ~(E1000_CTRL_FRCSPD | E1000_CTRL_FRCDPLX | E1000_CTRL_PHY_RST | E1000_CTRL_VME | E1000_CTRL_RFCE | E1000_CTRL_TFCE);
	intel_write_reg(dev, E1000_REG_CTRL, ctrl);

	// If the ME is blocking PHY resets, it owns the PHY, so skip the MAC-PHY setup
	bool phy_blocked = ich_reset_blocked(dev);

	// ICH8-10 only: make the MAC wait longer and retry more when polling the PHY.
	// Fixes erroneous timeouts at 10 Mb/s.
	if (p->type < ICH_PCH && !phy_blocked) {
		uint16_t inband = 0;
		if (ich_kmrn_write(dev, E1000_KMRNCTRLSTA_TIMEOUTS, 0xFFFF) && ich_kmrn_read(dev, E1000_KMRNCTRLSTA_INBAND_PARAM, &inband)) {
			ich_kmrn_write(dev, E1000_KMRNCTRLSTA_INBAND_PARAM, inband | 0x3F);
		} else {
			printf_serial("[%s][WARN] Couldn't program the Kumeran timeouts.\r\n", dev->family->name);
		}
	}

	if (p->type >= ICH_PCH_LPT && !phy_blocked) {
		if (ich_swflag_acquire(dev)) {
			uint16_t phy = 0;

			// CRS on TX (needed for half duplex) and auto downshift
			if (ich_phy_read(dev, I82577_CFG_REG, &phy)) {
				phy |= I82577_CFG_ASSERT_CRS_ON_TX | I82577_CFG_ENABLE_DOWNSHIFT;
				ich_phy_write(dev, I82577_CFG_REG, phy);
			}

			// Auto MDI/MDI-X (phy->mdix == 0, the default)
			if (ich_phy_read(dev, I82577_PHY_CTRL_2, &phy)) {
				phy &= ~I82577_PHY_CTRL2_MDIX_CFG_MASK;
				phy |= I82577_PHY_CTRL2_AUTO_MDI_MDIX;
				ich_phy_write(dev, I82577_PHY_CTRL_2, phy);
			}

			// Apply the NVM's D0 OEM bits to the PHY.
			// In low power link up (LPLU) the PHY negotiates the lowest speed, so 10 Mb/s even on a gigabit switch.
			uint32_t phy_ctrl = intel_read_reg(dev, E1000E_REG_PHY_CTRL);
			if (ich_phy_read(dev, HV_OEM_BITS, &phy)) {
				phy &= ~(HV_OEM_BITS_LPLU | HV_OEM_BITS_GBE_DIS);
				if (phy_ctrl & E1000_PHY_CTRL_D0A_LPLU) phy |= HV_OEM_BITS_LPLU;
				if (phy_ctrl & E1000_PHY_CTRL_GBE_DISABLE) phy |= HV_OEM_BITS_GBE_DIS;
				phy |= HV_OEM_BITS_RESTART_AN;
				ich_phy_write(dev, HV_OEM_BITS, phy);
			}

			// Advertise every speed (except 1000 half) with flow control off, power up the PHY and restart autoneg.
			if (ich_phy_read(dev, MII_ADVERTISE, &phy)) {
				phy &= ~(ADVERTISE_ALL_10_100 | ADVERTISE_PAUSE_BITS);
				phy |= ADVERTISE_ALL_10_100;
				ich_phy_write(dev, MII_ADVERTISE, phy);
			}
			if (ich_phy_read(dev, MII_CTRL1000, &phy)) {
				phy &= ~(ADVERTISE_1000HALF_BIT | ADVERTISE_1000FULL_BIT);
				phy |= ADVERTISE_1000FULL_BIT; // 1000 half is never advertised
				ich_phy_write(dev, MII_CTRL1000, phy);
			}
			if (ich_phy_read(dev, MII_BMCR, &phy)) {
				phy &= ~BMCR_PDOWN;
				phy |= BMCR_ANENABLE | BMCR_ANRESTART;
				ich_phy_write(dev, MII_BMCR, phy);
			}

			// K1 has to be reconfigured after every MAC reset (MTP and newer only)
			if (!ich_reconfigure_k1(dev, p->type)) {
				printf_serial("[%s][WARN] Failed to reconfigure K1 parameters.\r\n", dev->family->name);
			}
			ich_swflag_release(dev);
		} else {
			printf_serial("[%s][WARN] Couldn't take PHY ownership for the link setup.\r\n", dev->family->name);
		}
	}

	// 32 MTA entries, 128 VFTA entries
	ich_clear_filter_tables(dev, 32, 128);

	uint32_t ctrl_ext = intel_read_reg(dev, E1000_REG_CTRL_EXT);
	intel_write_reg(dev, E1000_REG_CTRL_EXT, ctrl_ext | E1000E_CTRL_EXT_DRV_LOAD);
}

// ------------------------------------------------------------------------------------------------
// Queues / errata
// ------------------------------------------------------------------------------------------------

static void ich_tune_queues(intel_dev_t* dev) {
	ich_priv_t* p = (ich_priv_t*) dev->family_data;
	ich_type_t type = p->type;
	uint32_t reg;

	reg = intel_read_reg(dev, E1000_REG_CTRL_EXT);
	reg |= BIT(22);
	if (type >= ICH_PCH) reg |= E1000_CTRL_EXT_PHYPDEN; // PHY low-power state when the MAC is in D3 without WoL
	intel_write_reg(dev, E1000_REG_CTRL_EXT, reg);

	// TXDCTL for both queues: BIT(22), then the write-back policy.
	// FULL_TX_DESC_WB writes back every descriptor, without it DD can be held back.
	for (uint32_t q = 0; q < 2; q++) {
		uint32_t off = E1000E_REG_TXDCTL0 + q * 0x100;
		reg = intel_read_reg(dev, off);
		reg |= BIT(22);
		reg = (reg & ~E1000E_TXDCTL_WTHRESH) | E1000E_TXDCTL_DESCRIPTOR_WRITEBACK;
		reg = (reg & ~E1000_TXDCTL_PTHRESH) | E1000_TXDCTL_MAX_TX_DESC_PREFETCH;
		intel_write_reg(dev, off, reg);
	}

	reg = intel_read_reg(dev, E1000E_REG_TARC0);
	if (type == ICH_ICH8) reg |= BIT(28) | BIT(29);
	reg |= BIT(23) | BIT(24) | BIT(26) | BIT(27);
	intel_write_reg(dev, E1000E_REG_TARC0, reg);

	reg = intel_read_reg(dev, E1000E_REG_TARC1);
	if (intel_read_reg(dev, E1000_REG_TCTL) & E1000E_TCTL_MULR) {
		reg &= ~BIT(28);
	} else {
		reg |= BIT(28);
	}
	reg |= BIT(24) | BIT(26) | BIT(30);
	intel_write_reg(dev, E1000E_REG_TARC1, reg);

	if (type == ICH_ICH8) {
		reg = intel_read_reg(dev, E1000_REG_STATUS);
		intel_write_reg(dev, E1000_REG_STATUS, reg & ~BIT(31));
	}

	// Work around descriptor data corruption during NFS v2 UDP traffic by disabling the NFS filtering
	reg = intel_read_reg(dev, E1000E_REG_RFCTL);
	reg |= E1000_RFCTL_NFSW_DIS | E1000_RFCTL_NFSR_DIS;
	// Malformed IPv6 extension headers can hang RX
	if (type == ICH_ICH8) reg |= E1000E_RFCTL_IPV6_EX_DIS | E1000E_RFCTL_NEW_IPV6_EXT_DIS;
	intel_write_reg(dev, E1000E_REG_RFCTL, reg);

	if (type >= ICH_PCH_LPT) {
		// Enable ECC on Lynxpoint
		reg = intel_read_reg(dev, E1000E_REG_PBECCSTS);
		intel_write_reg(dev, E1000E_REG_PBECCSTS, reg | E1000_PBECCSTS_ECC_ENABLE);

		reg = intel_read_reg(dev, E1000_REG_CTRL);
		intel_write_reg(dev, E1000_REG_CTRL, reg | E1000_CTRL_MEHE);
	}

	// Packet loss workaround on TGP and newer: don't gate the DMA clock from the modPHY block
	if (type >= ICH_PCH_TGP) {
		reg = intel_read_reg(dev, E1000E_REG_FFLT_DBG);
		intel_write_reg(dev, E1000E_REG_FFLT_DBG, reg | E1000_FFLT_DBG_DONT_GATE_WAKE_DMA_CLK);
	}

	reg = intel_read_reg(dev, E1000_REG_CTRL_EXT);
	intel_write_reg(dev, E1000_REG_CTRL_EXT, reg | E1000_CTRL_EXT_RO_DIS);

	// SPT/KBL silicon errata: data corruption, and a TX hang (fixed by dropping outstanding requests from 3 to 2).
	// SPT only, not CNP and newer.
	if (type == ICH_PCH_SPT) {
		reg = intel_read_reg(dev, E1000E_REG_IOSFPC);
		intel_write_reg(dev, E1000E_REG_IOSFPC, reg | E1000_RCTL_RDMTS_HEX);

		reg = intel_read_reg(dev, E1000E_REG_TARC0);
		reg &= ~E1000_TARC0_CB_MULTIQ_3_REQ;
		reg |= E1000_TARC0_CB_MULTIQ_2_REQ;
		intel_write_reg(dev, E1000E_REG_TARC0, reg);
	}

	// SPT+ with legacy (INTx) interrupts: ungate the side clock and disable IOSFSB clock gating/requests
	// The OS polls and doesn't use MSI, so this always applies.
	if (type >= ICH_PCH_SPT) {
		reg = intel_read_reg(dev, E1000E_REG_FEXTNVM7);
		intel_write_reg(dev, E1000E_REG_FEXTNVM7, reg | E1000_FEXTNVM7_SIDE_CLK_UNGATE);

		reg = intel_read_reg(dev, E1000E_REG_FEXTNVM9);
		intel_write_reg(dev, E1000E_REG_FEXTNVM9, reg | E1000_FEXTNVM9_IOSFSB_CLKGATE_DIS | E1000_FEXTNVM9_IOSFSB_CLKREQ_DIS);
	}

	// snoop is PCIE_NO_SNOOP_ALL on ICH8 (opposite polarity) and ~PCIE_NO_SNOOP_ALL elsewhere.
	// The latter clears the no-snoop bits (snooping) but sets every other GCR bit, which is odd, but it's what Linux writes.
	{
		uint32_t snoop = (type == ICH_ICH8) ? E1000_GCR_NO_SNOOP_ALL : ~E1000_GCR_NO_SNOOP_ALL;
		reg = intel_read_reg(dev, E1000E_REG_GCR);
		intel_write_reg(dev, E1000E_REG_GCR, (reg & ~E1000_GCR_NO_SNOOP_ALL) | snoop);
	}

	// Receive packet buffer size in KB
	uint32_t pba = (type >= ICH_PCH) ? 26 : (type == ICH_ICH8 ? 8 : 18);
	intel_write_reg(dev, E1000_REG_PBA, pba);

	dev->tctl_extra |= E1000E_TCTL_RTLC;
}

// ------------------------------------------------------------------------------------------------
// Receive addresses
// ------------------------------------------------------------------------------------------------

// Runs when the link comes up, before TX is enabled. I217 and newer only.
static void ich_link_up(intel_dev_t* dev) {
	ich_priv_t* p = (ich_priv_t*) dev->family_data;
	if (!p || p->type < ICH_PCH_LPT) return;

	uint32_t status = intel_read_reg(dev, E1000_REG_STATUS);
	bool full = (status & E1000_STATUS_FD) != 0;
	uint32_t spd = status & E1000_STATUS_SPEED_MASK;
	bool gig = spd >= 0x80; // 1x = 1000 Mb/s
	bool ten = spd == 0x00;

	// TIPG.IPGT depends on speed and duplex: 0xFF for 10 half, 0xC for non-gigabit full duplex on SPT+, otherwise 8.
	// The common code only programs 8, once, at init.
	uint32_t tipg = intel_read_reg(dev, E1000_REG_TIPG) & ~E1000_TIPG_IPGT_MASK;
	if (!full && ten) tipg |= 0xFF;
	else if (p->type >= ICH_PCH_SPT && full && !gig) tipg |= 0xC;
	else tipg |= 0x08;
	intel_write_reg(dev, E1000_REG_TIPG, tipg);

	// SPT and newer: adjust the PHY's pointer gap, which sets the elastic buffer on the MAC<->PHY TX path.
	if (p->type >= ICH_PCH_SPT) {
		if (!ich_swflag_acquire(dev)) {
			printf_serial("[%s][WARN] Couldn't take PHY ownership to set the pointer gap.\r\n", dev->family->name);
			return;
		}
		uint16_t data = 0;
		if (gig) {
			if (ich_phy_read(dev, I219_PHY_PTR_GAP, &data)) {
				uint16_t gap = (uint16_t) ((data & I219_PHY_PTR_GAP_MASK) >> 2);
				if (gap < I219_PHY_PTR_GAP_MIN) {
					data &= (uint16_t) ~I219_PHY_PTR_GAP_MASK;
					data |= (uint16_t) (I219_PHY_PTR_GAP_MIN << 2);
					ich_phy_write(dev, I219_PHY_PTR_GAP, data);
				}
			}
		} else {
			data = I219_PHY_PTR_GAP_SLOW;
			ich_phy_write(dev, I219_PHY_PTR_GAP, data);
		}
		ich_swflag_release(dev);
	}
}

static void ich_shutdown(intel_dev_t* dev) {
	uint32_t ctrl_ext = intel_read_reg(dev, E1000_REG_CTRL_EXT);
	intel_write_reg(dev, E1000_REG_CTRL_EXT, ctrl_ext & ~E1000E_CTRL_EXT_DRV_LOAD);

	kfree(dev->family_data);
	dev->family_data = NULL;
}

const intel_family_t e1000e_ich_lan_family = {
	.name = "E1000E",
	// Only RAR[0] is ours. On I217 and newer the rest are SHRAs, shared with the ME, and programming them needs the
	// SWFLAG and FWSM write-lock checks. On ICH8-10 the NVM-loaded entries are left alone, which is fine for basic RX/TX.
	.rar_count = 1,

	// Same copper value as the other families
	.tipg = E1000_TIPG_COPPER,

	.reset = ich_reset,
	.configure_link = ich_configure_link,
	// Hardware loads the MAC address into RAL0/RAH0 at reset, so the common reader works
	.read_mac = NULL,
	.tune_queues = ich_tune_queues,
	.shutdown = ich_shutdown,
	.link_up = ich_link_up,
};