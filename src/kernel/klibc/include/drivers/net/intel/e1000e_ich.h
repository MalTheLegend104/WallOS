#ifndef WALLOS_E1000E_ICH_H
#define WALLOS_E1000E_ICH_H

#include <drivers/net/intel/e1000e.h>

// ================================================================================================
// ICH8-10 / I217 / I218 / I219 (e1000e "ich8lan" family)
// ================================================================================================
//
// This is by far the most common NIC in my testing devices, so leaving it out wasn't really an option.
// I tried to write this driver from scratch, like the other two (e1000/e1000e), but it's virtually impossible to do:
//   - Intel publishes no register-level documentation for the ICH/PCH LAN MAC.
//     The I217/I218/I219 datasheets cover the PHY and the system side.
//     The chipset datasheets describe the integrated GbE generically, and the register definitions are in a design sheet that isn't public.
//   - The Linux, FreeBSD and NetBSD drivers were (as far as I can tell) committed mostly by Intel, and the register writes in them are almost never explained.
//
// All the documentation I could find:
//   - Someone asking for MAC registers, no useful responses: https://community.intel.com/t/is-there-any-software-developers-manual-for-the-i219-v/37799
//   - I217 datasheet (Mouser): https://www.mouser.com/datasheet/2/612/INTLS05423_1-2573694.pdf
//   - I218 datasheet (Mouser): https://www.mouser.com/datasheet/2/612/INTLS05428_1-2573682.pdf
//   - I219 datasheet: https://www.intel.com/content/www/us/en/content-details/612523/intel-ethernet-connection-i219-datasheet.html
// The I217-I219 docs are basically identical.
//
// Tested working on real hardware (I217-LM and I219-LM). Things that had to be fixed to get there:
//   - TCTL must keep its hardware reset-default bits (29:28, MULR).
//     Writing it from scratch left TARC1 bit 28 set and the TX engine never fetched a descriptor (TDH stayed 0).
//   - The PHY wakes with low-power-link-up and gigabit disabled, which negotiated 10 Mb/s on a gigabit link.
//     Writing HV_OEM_BITS (page 768, address 1) and the autoneg advertisement fixes it.
//
// QEMU doesn't model any of this, so testing is limited to the real hardware I have.
// Missing workarounds usually show up as a hang under load, rather than not working at all.
//
// Not implemented (but present in other OSes' drivers):
//   - LTR
//   - the I218 K1 workaround
//   - EEE
//   - the EMI/PLL-clock-gate PHY writes on link-up
//   - the TX/RX descriptor ring flush before reset on SPT+
//   - the NVM extended PHY configuration
//   - PCH and PCH2 (82577/8/9)
//   - half-duplex TCTL.COLD
//   - flow control
//
// Other OS driver sources:
//   - Linux: https://github.com/torvalds/linux/tree/master/drivers/net/ethernet/intel/e1000e
//   - NetBSD: https://github.com/NetBSD/src/blob/trunk/sys/dev/pci/if_wmreg.h
//   - Haiku: https://github.com/haiku/haiku/tree/9f2d872bd619f286e76025c78114c8bed3894db2/src/add-ons/kernel/drivers/network/ether/ipro1000/dev/e1000
//   - FreeBSD: https://github.com/freebsd/freebsd-src/tree/main/sys/dev/e1000
// ===============================================================================================
// DISCLAIMER: This driver was written with very heavy AI use.
// I normally try to avoid using AI in any of my OS code, but due to lack of documentation, it felt impossible to reasonably do without it.
// I have isolated all the AI work to only this and the header file (e1000e_ich.h).
// If things seem out of place or weird, this is why.
// ===============================================================================================

// ------------------------------------------------------------------------------------------------
// ICH8 / PCH registers and bits
// ------------------------------------------------------------------------------------------------

#define E1000E_REG_FEXTNVM3    0x0003C
#define E1000E_REG_FEXTNVM7    0x000E4
#define E1000E_REG_KMRNCTRLSTA 0x00034
#define E1000E_REG_PBS         0x01008
#define E1000E_REG_EXTCNF_CTRL 0x00F00
#define E1000E_REG_IOSFPC      0x00F28
#define E1000E_REG_KABGTXD     0x03004
#define E1000E_REG_PBECCSTS    0x0100C
#define E1000E_REG_FFLT_DBG    0x05F04
#define E1000E_REG_H2ME        0x05B50
#define E1000E_REG_FWSM        0x05B54
#define E1000E_REG_FEXTNVM9    0x05BB4
#define E1000E_REG_FEXTNVM11   0x05BBC
#define E1000E_REG_FEXTNVM12   0x05BC0

#define E1000_EXTCNF_CTRL_SWFLAG        BIT(5) // software owns PHY/shared CSRs
#define E1000_SWFLAG_ACQUIRE_TIMEOUT_MS 100
#define E1000_SWFLAG_TAKE_TIMEOUT_MS    1000

#define E1000_FWSM_RSPCIPHY     0x00000040 // 0 means the ME blocks PHY reset
#define E1000_FWSM_FW_VALID     0x00008000 // management firmware is alive
#define E1000_FWSM_ULP_CFG_DONE 0x00000400

#define E1000_H2ME_ULP              0x00000800
#define E1000_H2ME_ENFORCE_SETTINGS 0x00001000

#define E1000_CTRL_LANPHYPC_OVERRIDE BIT(16)
#define E1000_CTRL_LANPHYPC_VALUE    BIT(17)
#define E1000_CTRL_MEHE              BIT(19)
#define E1000_CTRL_EXT_FORCE_SMBUS   BIT(11)
#define E1000_CTRL_EXT_LPCD          BIT(2)
#define E1000_CTRL_EXT_RO_DIS        BIT(17)
#define E1000_CTRL_EXT_PHYPDEN       BIT(20)
#define E1000_CTRL_EXT_DPG_EN        BIT(3)

#define E1000_STATUS_LAN_INIT_DONE BIT(9)
#define E1000_STATUS_PHYRA         BIT(10)

#define E1000_FEXTNVM3_PHY_CFG_COUNTER_MASK   0x0C000000
#define E1000_FEXTNVM3_PHY_CFG_COUNTER_50MSEC 0x08000000
#define E1000_FEXTNVM7_DISABLE_SMB_PERST      0x00000020
#define E1000_FEXTNVM7_SIDE_CLK_UNGATE        0x00000004
#define E1000_FEXTNVM11_DISABLE_MULR_FIX      0x00002000
#define E1000_FEXTNVM12_PHYPD_CTRL_MASK       0x00C00000
#define E1000_FEXTNVM12_PHYPD_CTRL_P1         0x00800000
#define E1000_FEXTNVM9_IOSFSB_CLKGATE_DIS     0x00000800
#define E1000_FEXTNVM9_IOSFSB_CLKREQ_DIS      0x00001000
#define E1000_FFLT_DBG_DONT_GATE_WAKE_DMA_CLK 0x1000
#define E1000_KABGTXD_BGSQLBIAS               0x00050000
#define E1000_PBECCSTS_ECC_ENABLE             0x00010000
#define E1000_RFCTL_NFSW_DIS                  BIT(6)
#define E1000_RFCTL_NFSR_DIS                  BIT(7)
#define E1000_RCTL_RDMTS_HEX                  BIT(16)
#define E1000_TARC0_CB_MULTIQ_3_REQ           0x30000000
#define E1000_TARC0_CB_MULTIQ_2_REQ           0x20000000
#define E1000_TXDCTL_PTHRESH                  0x0000003F
#define E1000_TXDCTL_MAX_TX_DESC_PREFETCH     0x0100001F

#define E1000_GCR_NO_SNOOP_ALL 0x0000003F // PCIE_NO_SNOOP_ALL
#define E1000_PBA_8K           0x0008     // ICH8 FIFO corruption workaround
#define E1000_PBS_16K          0x0010

#define E1000_KMRNCTRLSTA_OFFSET_SHIFT 16
#define E1000_KMRNCTRLSTA_OFFSET       0x001F0000
#define E1000_KMRNCTRLSTA_REN          0x00200000
#define E1000_KMRNCTRLSTA_TIMEOUTS     0x4
#define E1000_KMRNCTRLSTA_INBAND_PARAM 0x9

// PHY registers, in Linux's PHY_REG(page, reg) encoding: (page << 5) | reg
#define ICH_PHY_REG(page, reg)                   ((uint32_t) (((page) << 5) | ((reg) & 0x1F)))
#define ICH_PHY_PAGE_SELECT                      0x1F // IGP01E1000_PHY_PAGE_SELECT
#define ICH_PHY_MULTI_PAGE_MAX                   0xF  // regs 0..15 are visible on every page
#define ICH_PHY_WUC_PAGE                         800  // [BM_WUC_PAGE] needs the wakeup access sequence, not supported
#define ICH_PHY_HV_PAGE_START                    768  // [HV_INTC_FC_PAGE_START] pages >= this live at MDIO address 1, the rest at 2
#define CV_SMB_CTRL                              ICH_PHY_REG(769, 23)
#define CV_SMB_CTRL_FORCE_SMBUS                  0x0001
#define HV_PM_CTRL                               ICH_PHY_REG(770, 17)
#define HV_PM_CTRL_K1_ENABLE                     0x4000
#define I217_PHY_TIMEOUTS_REG                    ICH_PHY_REG(770, 21)
#define I217_PHY_TIMEOUTS_K1_EXIT_TO_MASK        0x0FC0
#define I218_ULP_CONFIG1                         ICH_PHY_REG(779, 16)
#define I218_ULP_CONFIG1_START                   0x0001
#define I218_ULP_CONFIG1_IND                     0x0004
#define I218_ULP_CONFIG1_STICKY_ULP              0x0010
#define I218_ULP_CONFIG1_INBAND_EXIT             0x0020
#define I218_ULP_CONFIG1_WOL_HOST                0x0040
#define I218_ULP_CONFIG1_RESET_TO_SMBUS          0x0100
#define I218_ULP_CONFIG1_EN_ULP_LANPHYPC         0x0400
#define I218_ULP_CONFIG1_DIS_CLR_STICKY_ON_PERST 0x0800
#define I218_ULP_CONFIG1_DISABLE_SMB_PERST       0x1000
#define BM_PORT_GEN_CFG                          ICH_PHY_REG(769, 17)
#define BM_WUC_HOST_WU_BIT                       BIT(4)

// 82577-style PHY setup (e1000_copper_link_setup_82577)
#define I82577_CFG_REG                 ICH_PHY_REG(0, 22)
#define I82577_CFG_ASSERT_CRS_ON_TX    BIT(15)
#define I82577_CFG_ENABLE_DOWNSHIFT    (3u << 10)
#define I82577_PHY_CTRL_2              ICH_PHY_REG(0, 18)
#define I82577_PHY_CTRL2_AUTO_MDI_MDIX 0x0400
#define I82577_PHY_CTRL2_MDIX_CFG_MASK 0x0600

// Standard MII registers (page 0) for the autoneg setup
#define MII_BMCR               0x00
#define MII_ADVERTISE          0x04
#define MII_CTRL1000           0x09
#define BMCR_PDOWN             0x0800
#define BMCR_ANENABLE          0x1000
#define BMCR_ANRESTART         0x0200
#define ADVERTISE_ALL_10_100   0x01E0 // 10H|10F|100H|100F
#define ADVERTISE_PAUSE_BITS   0x0C00 // PAUSE_CAP|PAUSE_ASYM
#define ADVERTISE_1000FULL_BIT 0x0200
#define ADVERTISE_1000HALF_BIT 0x0100

// OEM bits: the NVM's D0 low-power-link-up / gigabit-disable settings (MAC PHY_CTRL) mirrored into the PHY
#define E1000E_REG_PHY_CTRL        0x00F10
#define E1000_PHY_CTRL_D0A_LPLU    0x00000002
#define E1000_PHY_CTRL_GBE_DISABLE 0x00000040
// Page 768 is the alias for page 0 at MDIO address 1 (see ich_phy_access)
#define HV_OEM_BITS            ICH_PHY_REG(768, 25)
#define HV_OEM_BITS_LPLU       0x0004
#define HV_OEM_BITS_GBE_DIS    0x0040
#define HV_OEM_BITS_RESTART_AN 0x0400

// Link-up configuration (e1000_check_for_copper_link_ich8lan), SPT and newer
#define I219_PHY_PTR_GAP      ICH_PHY_REG(776, 20)
#define I219_PHY_PTR_GAP_MASK (0x3FFu << 2)
#define I219_PHY_PTR_GAP_MIN  0x18
#define I219_PHY_PTR_GAP_SLOW 0xC023
#define E1000_TIPG_IPGT_MASK  0x000003FF

#define MII_PHYSID1             0x02
#define MII_PHYSID2             0x03
#define E1000_PHY_REVISION_MASK 0xFFFFFFF0u

#endif // WALLOS_E1000E_ICH_H