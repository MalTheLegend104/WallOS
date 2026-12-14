#ifndef INTEL_NET_COMMON_H
#define INTEL_NET_COMMON_H

#include <device/device_manager.h>
#include <drivers/net/nic.h>
#include <endian_bits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PCI_VENDOR_INTEL 0x8086

	// ------------------------------------------------------------------------------------------------
	// Config
	// ------------------------------------------------------------------------------------------------

#define INTEL_TIMEOUT 2500 // 250ms

#define INTEL_RX_DESC_COUNT 64   // must be a multiple of 8 (RDLEN must be a multiple of 128)
#define INTEL_RX_BUF_SIZE   2048 // matches RCTL.BSIZE = 00, BSEX = 0

#define INTEL_TX_DESC_COUNT 64   // must be a multiple of 8 (TDLEN must be a multiple of 128)
#define INTEL_TX_BUF_SIZE   2048
#define INTEL_TX_MAX_FRAME  1518 // I dont want to deal with jumbo frames, so this is the max we send

#define INTEL_NAME_MAX 16

	// ------------------------------------------------------------------------------------------------
	// Register offsets
	// ------------------------------------------------------------------------------------------------
	// The docs for e1000 are in the 8254x docs: https://www.intel.com/content/dam/doc/manual/pci-pci-x-family-gbe-controllers-software-dev-manual.pdf
	// See e1000e.h for the e1000e docs I used.
	// These are the same across the e1000 and e1000e families
	// Anything that only exists on one family should go in that family's header.
	// Docs section 13.4

#define E1000_REG_CTRL     0x00000 //< Control
#define E1000_REG_STATUS   0x00008 //< Status
#define E1000_REG_EECD     0x00010 //< EEPROM Control & Data
#define E1000_REG_EERD     0x00014 //< EEPROM Read
#define E1000_REG_FLA      0x0001C //< Flash Access
#define E1000_REG_CTRL_EXT 0x00018 //< Extended Device Control
#define E1000_REG_MDIC     0x00020 //< Management Data Interface Control
#define E1000_REG_FCAL     0x00028 //< Flow Control Access Low
#define E1000_REG_FCAH     0x0002C //< Flow Control Access High
#define E1000_REG_FCT      0x00030 //< Flow Control Type
#define E1000_REG_VET      0x00038 //< VLAN Ether Type
#define E1000_REG_FCTTV    0x00170 //< Flow Control Transmit Timer Value
#define E1000_REG_TXCW     0x00178 //< Transmit Config Word
#define E1000_REG_RXCW     0x00180 //< Receive Configuration Word
#define E1000_REG_LEDCTL   0x00E00 //< LED Control
#define E1000_REG_PBA      0x01000 //< Packet Buffer Allocation
#define E1000_REG_ICR      0x000C0 //< Interrupt Cause Read
#define E1000_REG_ITR      0x000C4 //< Interrupt Throttling
#define E1000_REG_ICS      0x000C8 //< Interrupt Cause Set
#define E1000_REG_IMS      0x000D0 //< Interrupt Mask Set/Read
#define E1000_REG_IMC      0x000D8 //< Interrupt Mask Clear
#define E1000_REG_RCTL     0x00100 //< Receive Control
#define E1000_REG_FCRTL    0x02160 //< Flow Control Receive Threshold Low
#define E1000_REG_FCRTH    0x02168 //< Flow Control Receive Threshold High
#define E1000_REG_RDBAL    0x02800 //< Receive Descriptor Base Address Low
#define E1000_REG_RDBAH    0x02804 //< Receive Descriptor Base Address High
#define E1000_REG_RDLEN    0x02808 //< Receive Descriptor Length
#define E1000_REG_RDH      0x02810 //< Receive Descriptor Head
#define E1000_REG_RDT      0x02818 //< Receive Descriptor Tail
#define E1000_REG_RDTR     0x02820 //< Receive Delay Timer
#define E1000_REG_RADV     0x0282C //< Receive Interrupt Absolute Delay Timer
#define E1000_REG_RSRPD    0x02C00 //< Receive Small Packet Detect Interrupt
#define E1000_REG_TCTL     0x00400 //< Transmit Control Register
#define E1000_REG_TIPG     0x00410 //< Transmit IPG Register
#define E1000_REG_AIFS     0x00458 //< Adaptive IFS Throttle - AIT
#define E1000_REG_TDBAL    0x03800 //< Transmit Descriptor Base Address Low
#define E1000_REG_TDBAH    0x03804 //< Transmit Descriptor Base Address High
#define E1000_REG_TDLEN    0x03808 //< Transmit Descriptor Length
#define E1000_REG_TDH      0x03810 //< Transmit Descriptor Head
#define E1000_REG_TDT      0x03818 //< Transmit Descriptor Tail
#define E1000_REG_TIDV     0x03820 //< Transmit Interrupt Delay Value
#define E1000_REG_TXDMAC   0x03000 //< TX DMA Control (82544GC/EI only)
#define E1000_REG_TXDCTL   0x03828 //< Transmit Descriptor Control
#define E1000_REG_TADV     0x0382C //< Transmit Absolute Interrupt Delay Value
#define E1000_REG_TSPMT    0x03830 //< TCP Segmentation Pad And Minimum Threshold
#define E1000_REG_RXDCTL   0x02828 //< Receive Descriptor Control
#define E1000_REG_RXCSUM   0x05000 //< Receive Checksum Control
#define E1000_REG_MTA      0x05200 //< Multicast Table Array (05200h-053FCh)
#define E1000_REG_RAL      0x05400 //< Receive Address Low
#define E1000_REG_RAH      0x05404 //< Receive Address High
#define E1000_REG_VFTA     0x05600 //< VLAN Filter Table Array

#define E1000_REG_CRCERRS 0x04000 // clear-on-read statistics
#define E1000_REG_MPC     0x04010 // missed packets (no room in the FIFO)
#define E1000_REG_GPRC    0x04074 // good packets received
#define E1000_REG_GPTC    0x04080 // good packets transmitted
#define E1000_REG_RNBC    0x040A0 // receive no buffers

// ------------------------------------------------------------------------------------------------
// Flags & Bitfields
// ------------------------------------------------------------------------------------------------

#define E1000_CTRL_FD              BIT(0)        // Full Duplex
#define E1000_CTRL_LRST            BIT(3)        // Link Reset (SerDes only, ignored in PHY mode)
#define E1000_CTRL_ASDE            BIT(5)        // Auto-Speed Detection Enable
#define E1000_CTRL_SLU             BIT(6)        // Set Link Up
#define E1000_CTRL_ILOS            BIT(7)        // Invert Loss-of-Signal
#define E1000_CTRL_SPEED_MASK      GENMASK(9, 8) // 00=10, 01=100, 10=1000 Mb/s
#define E1000_CTRL_FRCSPD          BIT(11)       // Force Speed
#define E1000_CTRL_FRCDPLX         BIT(12)       // Force Duplex
#define E1000_CTRL_SDP0_DATA       BIT(18)       // Software Definable Pin 0 data
#define E1000_CTRL_SDP1_DATA       BIT(19)       // Software Definable Pin 1 data
#define E1000_CTRL_ADVD3WUC        BIT(20)       // D3Cold Wakeup Capability Advertisement Enable
#define E1000_CTRL_EN_PHY_PWR_MGMT BIT(21)       // PHY Power Management Enable
#define E1000_CTRL_SDP0_IODIR      BIT(22)       // SDP0 pin direction
#define E1000_CTRL_SDP1_IODIR      BIT(23)       // SDP1 pin direction
#define E1000_CTRL_RST             BIT(26)       // Device Reset
#define E1000_CTRL_RFCE            BIT(27)       // Receive Flow Control Enable
#define E1000_CTRL_TFCE            BIT(28)       // Transmit Flow Control Enable
#define E1000_CTRL_VME             BIT(30)       // VLAN Mode Enable
#define E1000_CTRL_PHY_RST         BIT(31)       // PHY Reset

#define E1000_STATUS_FD         BIT(0)
#define E1000_STATUS_LU         BIT(1)
#define E1000_STATUS_SPEED_MASK GENMASK(7, 6) // 00=10, 01=100, 1x=1000 Mb/s

#define E1000_EECD_EE_PRES BIT(8)

#define E1000_MDIC_READY BIT(28)
#define E1000_MDIC_ERROR BIT(30)

#define E1000_RAH_AV      BIT(31)
#define E1000_RAR_ENTRIES 16 // RAL0/RAH0 .. RAL15/RAH15, 8 bytes each

#define E1000_RCTL_EN    BIT(1)
#define E1000_RCTL_UPE   BIT(3)  // unicast promiscuous
#define E1000_RCTL_MPE   BIT(4)  // multicast promiscuous
#define E1000_RCTL_BAM   BIT(15) // accept broadcast
#define E1000_RCTL_SECRC BIT(26) // strip the Ethernet CRC

#define E1000_RXD_STAT_DD  BIT(0) // descriptor done
#define E1000_RXD_STAT_EOP BIT(1) // end of packet

#define E1000_TCTL_EN   BIT(1)
#define E1000_TCTL_PSP  BIT(3)          // pad short packets to 64 bytes
#define E1000_TCTL_CT   GENMASK(11, 4)  // collision threshold
#define E1000_TCTL_COLD GENMASK(21, 12) // collision distance

#define E1000_TCTL_CT_DEFAULT          0x0F
#define E1000_TCTL_COLD_FULL_DUPLEX    0x40
#define E1000_TCTL_COLD_HALF_DUPLEX_1G 0x200

// This is rather annoying.
// TIPG is split into 2 reserved bits, then three sets of 10 bits.
// RSVD | IPGR2 | IPGR1 | IPGT
// I just kinda followed the spec on this.
// The spec says to program 10 into IPGT
// IPGR1/2 are only relevant in half duplex (which we hopefully wont end up with)
// IPGR1 is recommended to be at 8
// IPGR2 has to be 12 if IPGR1 is 8, as it states that IPGR1 should be 2/3 of IPGR2
// The spec says to put 6 into IPGR2 though, so.... (I just ignored it and followed the 2/3 rule)
#define E1000_TIPG_COPPER 0x0060200A

#define E1000_TXD_CMD_EOP  BIT(0) // end of packet
#define E1000_TXD_CMD_IFCS BIT(1) // NIC appends the Ethernet CRC
#define E1000_TXD_CMD_RS   BIT(3) // Report Status (tell NIC to write back DD when done)

#define E1000_TXD_STAT_DD BIT(0) // descriptor done

// ------------------------------------------------------------------------------------------------
// Structs
// ------------------------------------------------------------------------------------------------

	typedef struct {
		uint64_t addr;     //< Physical address of the receive buffer
		uint16_t length;   //< Bytes the hardware wrote into the buffer
		uint16_t checksum; //< Hardware-computed packet checksum
		uint8_t status;    //< DD (bit 0): descriptor done, EOP (bit 1): end of packet
		uint8_t errors;    //< Receive error flags, only valid when DD and EOP are set
		uint16_t special;  //< VLAN tag, if the frame had one stripped (we dont use vlans but still need the slot for the size)
	} __attribute__((packed)) intel_rx_desc_t;

	typedef struct {
		uint64_t addr;     //< Physical address of the transmit buffer
		uint16_t length;   //< Number of bytes to send from the buffer
		uint8_t cso;       //< Checksum offset: where to insert the computed checksum
		uint8_t cmd;       //< Command bits: EOP (bit 0), IFCS (bit 1, append FCS), RS (bit 3, report status)
		uint8_t status;    //< DD (bit 0): descriptor done, written back if RS was set
		uint8_t css;       //< Checksum start: where checksum computation begins
		uint16_t special;  //< VLAN tag to insert when VLE (cmd bit 6) is set
	} __attribute__((packed)) intel_tx_desc_t;

	typedef struct intel_dev intel_dev_t;

	/**
	 * @brief Everything that differs between chip families.
	 */
	typedef struct {
		const char* name;

		// Number of receive address registers (RAL/RAH pairs) we're allowed to touch
		// Entry 0 is ours, the rest are zeroed
		uint8_t rar_count;

		// Value for the TIPG (Transmit Inter Packet Gap) register
		uint32_t tipg;

		// Required. Clean up ongoing functions, reset, and wait for the chip to come back. Interrupts must end up masked.
		// intel_prepare_reset() / intel_wait_ctrl_rst_clear() / intel_mask_irqs() are there for the common parts.
		bool (*reset)(intel_dev_t* dev);

		// Required. Bring up the link (SLU, autoneg, flow control, filter tables, etc.)
		void (*configure_link)(intel_dev_t* dev);

		// Optional. Fill mac with the permanent address.
		// Return false if there isn't one (a random one is generated).
		bool (*read_mac)(intel_dev_t* dev, uint8_t mac[6]);

		// Optional. Called after both rings are programmed but before RX/TX are enabled.
		// This is the place for RXDCTL/TXDCTL/TARC tweaks.
		// It can set dev->rctl_extra / dev->tctl_extra to have extra bits ORed into RCTL/TCTL when they're enabled.
		void (*tune_queues)(intel_dev_t* dev);

		// Optional. Last chance to touch the hardware on detach.
		void (*shutdown)(intel_dev_t* dev);

		// Optional. Called on the link-down -> link-up edge, before TCTL.EN is set.
		void (*link_up)(intel_dev_t* dev);
	} intel_family_t;

	struct intel_dev {
		const intel_family_t* family;
		void* family_data; // family-private state, owned by the family

		uint8_t pci_bus;
		uint8_t pci_slot;
		uint8_t pci_function;

		uintptr_t reg_phys_base;
		size_t reg_size;
		uintptr_t reg_mmio_base;

		uint16_t dev_id; // PCI device ID, for things that specific devices need
		uint8_t mac[6];
		bool has_eeprom;

		// Extra bits ORed in when RX/TX are enabled. Set by family->tune_queues().
		uint32_t rctl_extra;
		uint32_t tctl_extra;

		bool link_was_up;
		nic_t nic;

		volatile intel_rx_desc_t* rx_ring;
		uintptr_t rx_ring_phys;
		uint8_t* rx_bufs[INTEL_RX_DESC_COUNT];
		uint32_t rx_next; // next descriptor software will check

		volatile intel_tx_desc_t* tx_ring;
		uintptr_t tx_ring_phys;
		uint8_t* tx_bufs[INTEL_TX_DESC_COUNT];
		uint32_t tx_next; // next descriptor software will fill
	};

	// ------------------------------------------------------------------------------------------------
	// Register access
	// ------------------------------------------------------------------------------------------------

	static inline uint32_t intel_read_reg(intel_dev_t* dev, uint32_t reg) {
		return *(volatile uint32_t*) (dev->reg_mmio_base + reg);
	}

	static inline void intel_write_reg(intel_dev_t* dev, uint32_t reg, uint32_t value) {
		*(volatile uint32_t*) (dev->reg_mmio_base + reg) = value;
	}

	// Reading any register forces posted writes out. STATUS is harmless.
	static inline void intel_flush(intel_dev_t* dev) {
		(void) intel_read_reg(dev, E1000_REG_STATUS);
	}

	// ------------------------------------------------------------------------------------------------
	// Lifecycle
	// ------------------------------------------------------------------------------------------------

	intel_dev_t* intel_setup(wallos_device_t* wdev, const intel_family_t* family);
	void intel_attach(wallos_device_t* wdev, const intel_family_t* family);
	void intel_detach(wallos_device_t* wdev);

	// ------------------------------------------------------------------------------------------------
	// Helpers for family backends
	// ------------------------------------------------------------------------------------------------

	// Mask all interrupts and stop RX/TX
	void intel_prepare_reset(intel_dev_t* dev);

	// Poll until CTRL.RST self-clears. Returns false on timeout.
	bool intel_wait_ctrl_rst_clear(intel_dev_t* dev);

	// Reset re-enables some interrupt defaults, so mask and clear again after one
	void intel_mask_irqs(intel_dev_t* dev);

	// Zero FCAL/FCAH/FCT/FCTTV (flow control off)
	void intel_clear_flow_control(intel_dev_t* dev);

	// Zero MTA and VFTA (128 entries each)
	void intel_clear_filter_tables(intel_dev_t* dev);

	// Reads RAL0/RAH0 into mac. Returns false if RAH.AV isn't set (no valid address loaded).
	bool intel_read_mac_from_ra(intel_dev_t* dev, uint8_t mac[6]);

	// Walk the PCI capability list. Returns the config-space offset of the capability, or 0 if the device doesn't have it.
	uint8_t intel_pci_find_cap(intel_dev_t* dev, uint8_t cap_id);

	// Clear the ASPM enable bits in the device's PCIe Link Control register (L0s and/or L1).
	// This only touches the device side of the link. Returns false if there is no PCIe capability.
	bool intel_pci_disable_aspm(intel_dev_t* dev, bool l0s, bool l1);

	// MDI (PHY) access through MDIC. These only work where the PHY is reached via MDIC (not ICH/PCH).
	bool intel_mdi_write(intel_dev_t* dev, uint16_t data, uint8_t reg_add, uint8_t phy_add, bool wait);
	bool intel_mdi_read(intel_dev_t* dev, uint8_t reg_add, uint8_t phy_add, uint16_t* out);

	// ------------------------------------------------------------------------------------------------
	// Link / debug
	// ------------------------------------------------------------------------------------------------

	bool intel_link_up(intel_dev_t* dev);
	bool intel_wait_for_link(intel_dev_t* dev, uint32_t timeout_ms);
	void intel_log_link(intel_dev_t* dev);
	void intel_log_ctrl(intel_dev_t* dev);
	void intel_dump_state(intel_dev_t* dev);

	// ------------------------------------------------------------------------------------------------
	// Data path
	// ------------------------------------------------------------------------------------------------

	bool intel_rx_init(intel_dev_t* dev);   // alloc + program, RX left disabled
	void intel_rx_enable(intel_dev_t* dev);
	bool intel_tx_init(intel_dev_t* dev);   // alloc + program, TX left disabled
	void intel_tx_enable(intel_dev_t* dev);
	void intel_rx_poll(intel_dev_t* dev);
	bool intel_tx_send(intel_dev_t* dev, const void* data, uint16_t len);

#ifdef __cplusplus
}
#endif

#endif // INTEL_NET_COMMON_H