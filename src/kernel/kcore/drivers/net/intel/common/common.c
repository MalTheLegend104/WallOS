#include <arch.h>
#include <drivers/net/intel/common.h>

#include <device/device_manager.h>
#include <drivers/driver_manager.h>
#include <drivers/pci.h>
#include <drivers/serial.h>

#include <klibc/kernel_rng.h>
#include <memory/kernel_alloc.h>
#include <memory/virtual_mem.h>
#include <stdio.h>
#include <string.h>
#include <system/timer.h>
#include <x86_64/arch.h>

// The e1000 and e1000e families share a LOT of common functionatily
// I originally wrote the e1000 driver as it's own, but there's really only differences in small parts of it
// As a result, I broke into a common interface, letting each family have specific functions that handle the specifics and all common stuff here
// I think some of this may be able to be reused for igb as well

// ------------------------------------------------------------------------------------------------
// Reset/Init
// ------------------------------------------------------------------------------------------------

void intel_prepare_reset(intel_dev_t* dev) {
	// Clear everything that could possibly be in flight or cause an interrupt
	intel_write_reg(dev, E1000_REG_IMC, 0xFFFFFFFF);
	intel_write_reg(dev, E1000_REG_RCTL, 0);
	intel_write_reg(dev, E1000_REG_TCTL, 0);
	intel_flush(dev);
}

bool intel_wait_ctrl_rst_clear(intel_dev_t* dev) {
	for (uint32_t i = 0; i < INTEL_TIMEOUT; i++) {
		if (!(intel_read_reg(dev, E1000_REG_CTRL) & E1000_CTRL_RST)) return true;
		busy_wait_us(100);
	}
	return false;
}

void intel_mask_irqs(intel_dev_t* dev) {
	intel_write_reg(dev, E1000_REG_IMC, 0xFFFFFFFF);
	(void) intel_read_reg(dev, E1000_REG_ICR); // clear-on-read
}

void intel_clear_flow_control(intel_dev_t* dev) {
	// FCAL/FCAH: pause frame destination address (low/high)
	// FCT: flow control type (the EtherType used for pause frames)
	// FCTTV: flow control transmit timer value (pause time in transmitted XOFF frames)
	intel_write_reg(dev, E1000_REG_FCAL, 0);
	intel_write_reg(dev, E1000_REG_FCAH, 0);
	intel_write_reg(dev, E1000_REG_FCT, 0);
	intel_write_reg(dev, E1000_REG_FCTTV, 0);
	// We probably wont end up using flow control anyway
}

void intel_clear_filter_tables(intel_dev_t* dev) {
	// MTA (Multicast Table Array): a hash filter for multicast addresses.
	//     Zeroed, no multicast frames match the hash, so we only receive unicast and broadcast.
	//     The contents are undefined after power-up.
	// VFTA (VLAN Filter Table Array): a hash filter for VLAN IDs.
	//     We don't use VLANs (VME is clear), so it's mostly harmless, but no point in not zeroing it.
	for (int i = 0; i < 128; i++) {
		intel_write_reg(dev, E1000_REG_MTA + i * 4, 0);
		intel_write_reg(dev, E1000_REG_VFTA + i * 4, 0);
	}
}

// ------------------------------------------------------------------------------------------------
// PCI capabilities
// ------------------------------------------------------------------------------------------------

// Most of this code should probably be actually abstracted out into the PCI interface
// I've not had a reason for it elsewhere yet though, so imma just do it here
// This is mostly used by the e1000e (and up), the e1000 doesn't need this

#define PCI_CFG_STATUS      0x06
#define PCI_STATUS_CAP_LIST BIT(4)
#define PCI_CFG_CAP_PTR     0x34
#define PCI_CAP_ID_PCIE     0x10
#define PCIE_CAP_LINK_CTRL  0x10 // offset of Link Control within the PCIe capability
#define PCIE_LINK_CTRL_L0S  BIT(0)
#define PCIE_LINK_CTRL_L1   BIT(1)

/**
 * @brief Read the config space to find the capability with the given cap_id, if it exists
 */
uint8_t intel_pci_find_cap(intel_dev_t* dev, uint8_t cap_id) {
	uint8_t b = dev->pci_bus, s = dev->pci_slot, f = dev->pci_function;

	// The status register says whether there is a capability list at all
	if (!(pci_config_read16(b, s, f, PCI_CFG_STATUS) & PCI_STATUS_CAP_LIST)) return 0;

	uint8_t ptr = pci_config_read8(b, s, f, PCI_CFG_CAP_PTR) & 0xFC;

	// Capabilities live above the 64-byte standard header. The loop is bounded so a broken (cyclic) list can't hang us.
	for (int i = 0; i < 48 && ptr >= 0x40; i++) {
		if (pci_config_read8(b, s, f, ptr) == cap_id) return ptr;
		ptr = pci_config_read8(b, s, f, ptr + 1) & 0xFC;
	}
	return 0;
}

/**
 * @brief Disable the PCI ASPM (Active State Power Management) for this slot
 *
 * @param dev
 * @param l0s
 * @param l1
 * @return true
 * @return false
 */
bool intel_pci_disable_aspm(intel_dev_t* dev, bool l0s, bool l1) {
	uint8_t cap = intel_pci_find_cap(dev, PCI_CAP_ID_PCIE);
	if (!cap || cap > 0xFF - PCIE_CAP_LINK_CTRL - 1) return false;

	uint8_t b = dev->pci_bus, s = dev->pci_slot, f = dev->pci_function;
	uint8_t off = cap + PCIE_CAP_LINK_CTRL;

	uint16_t clear = (l0s ? PCIE_LINK_CTRL_L0S : 0) | (l1 ? PCIE_LINK_CTRL_L1 : 0);
	uint16_t link_ctrl = pci_config_read16(b, s, f, off);
	if (link_ctrl & clear) {
		pci_config_write16(b, s, f, off, link_ctrl & ~clear);
	}
	return true;
}

// ------------------------------------------------------------------------------------------------
// MAC
// ------------------------------------------------------------------------------------------------

bool intel_read_mac_from_ra(intel_dev_t* dev, uint8_t mac[6]) {
	// RAL and RAH are loaded with the MAC on restart, and should be ready for us to read by the time this is called
	uint32_t low = intel_read_reg(dev, E1000_REG_RAL);
	uint32_t high = intel_read_reg(dev, E1000_REG_RAH);

	if (!(high & E1000_RAH_AV)) return false;

	mac[0] = FIELD_GET(MASK_32_BYTE0, low);
	mac[1] = FIELD_GET(MASK_32_BYTE1, low);
	mac[2] = FIELD_GET(MASK_32_BYTE2, low);
	mac[3] = FIELD_GET(MASK_32_BYTE3, low);
	mac[4] = FIELD_GET(MASK_32_BYTE0, high);
	mac[5] = FIELD_GET(MASK_32_BYTE1, high);
	return true;
}

static void intel_generate_mac(intel_dev_t* dev) {
	uint64_t r = rng_next();

	for (int i = 0; i < 6; i++) {
		dev->mac[i] = (uint8_t) (r >> (i * 8));
	}

	// Clear the multicast bit, set the locally administered bit
	dev->mac[0] = (dev->mac[0] & 0xFC) | 0x02;
}

static void intel_write_mac(intel_dev_t* dev) {
	uint32_t ral = (uint32_t) dev->mac[0] | ((uint32_t) dev->mac[1] << 8) | ((uint32_t) dev->mac[2] << 16) | ((uint32_t) dev->mac[3] << 24);
	uint32_t rah = (uint32_t) dev->mac[4] | ((uint32_t) dev->mac[5] << 8) | E1000_RAH_AV;

	intel_write_reg(dev, E1000_REG_RAL, ral);
	intel_write_reg(dev, E1000_REG_RAH, rah);
}

// ------------------------------------------------------------------------------------------------
// MDI (PHY access through MDIC)
// ------------------------------------------------------------------------------------------------

/**
 * @brief Writes a 16-bit value to a PHY register using the MDI interface.
 *
 * @param dev      Device to use.
 * @param data     16-bit value to write to the PHY register.
 * @param reg_add  Register address within the PHY (5-bit).
 * @param phy_add  PHY address (5-bit).
 * @param wait     If true, poll the ready bit until the operation completes or the timeout is reached.
 * @return false if we waited and it timed out or the PHY reported an error.
 */
bool intel_mdi_write(intel_dev_t* dev, uint16_t data, uint8_t reg_add, uint8_t phy_add, bool wait) {
	if (!dev) return false;

	// Opcode is 01 for write. Bit 29 is interrupt enable (left disabled), bit 30 is an error flag.
	uint32_t mdic = data;
	FIELD_WRITE(mdic, GENMASK(20, 16), reg_add & 0x1F);
	FIELD_WRITE(mdic, GENMASK(25, 21), phy_add & 0x1F);
	FIELD_WRITE(mdic, GENMASK(27, 26), 0b01);

	intel_write_reg(dev, E1000_REG_MDIC, mdic);
	if (!wait) return true;

	for (uint32_t i = 0; i < INTEL_TIMEOUT; i++) {
		uint32_t v = intel_read_reg(dev, E1000_REG_MDIC);
		if (v & E1000_MDIC_READY) return !(v & E1000_MDIC_ERROR);
		busy_wait_us(100);
	}
	return false;
}

bool intel_mdi_read(intel_dev_t* dev, uint8_t reg_add, uint8_t phy_add, uint16_t* out) {
	if (!dev || !out) return false;

	// Opcode is 10 for read
	// We have to write to the MDI to tell it that we want to read
	uint32_t mdic = 0;
	FIELD_WRITE(mdic, GENMASK(20, 16), reg_add & 0x1F);
	FIELD_WRITE(mdic, GENMASK(25, 21), phy_add & 0x1F);
	FIELD_WRITE(mdic, GENMASK(27, 26), 0b10);

	intel_write_reg(dev, E1000_REG_MDIC, mdic);

	for (uint32_t i = 0; i < INTEL_TIMEOUT; i++) {
		uint32_t v = intel_read_reg(dev, E1000_REG_MDIC);
		if (v & E1000_MDIC_READY) {
			if (v & E1000_MDIC_ERROR) return false;
			*out = (uint16_t) (v & 0xFFFF);
			return true;
		}
		busy_wait_us(100);
	}
	return false;
}

// ------------------------------------------------------------------------------------------------
// Link
// ------------------------------------------------------------------------------------------------

bool intel_link_up(intel_dev_t* dev) {
	bool up = (intel_read_reg(dev, E1000_REG_STATUS) & E1000_STATUS_LU) != 0;
	if (up && !dev->link_was_up) {
		if (dev->family->link_up) dev->family->link_up(dev);
		// Linux (e1000_watchdog_task) enables TX here, after link-up, never at init
		intel_write_reg(dev, E1000_REG_TCTL, intel_read_reg(dev, E1000_REG_TCTL) | E1000_TCTL_EN);
		intel_flush(dev);
	}
	dev->link_was_up = up;
	return up;
}

bool intel_wait_for_link(intel_dev_t* dev, uint32_t timeout_ms) {
	for (uint32_t i = 0; i < timeout_ms; i++) {
		if (intel_link_up(dev)) return true;
		busy_wait_us(1000);
	}
	return false;
}

void intel_log_link(intel_dev_t* dev) {
	uint32_t status = intel_read_reg(dev, E1000_REG_STATUS);
	static const char* speeds[] = {"10", "100", "1000", "1000"};

	printf_serial(
		"[%s] Link %s, %s Mb/s, %s duplex\r\n",
		dev->family->name,
		(status & E1000_STATUS_LU) ? "up" : "down",
		speeds[FIELD_GET(E1000_STATUS_SPEED_MASK, status)],
		(status & E1000_STATUS_FD) ? "full" : "half"
	);
}

// ------------------------------------------------------------------------------------------------
// Debug
// ------------------------------------------------------------------------------------------------

/**
 * @brief Mostly for debugging, dumps the state of the main control register.
 * Printed during driver binding
 */
void intel_log_ctrl(intel_dev_t* dev) {
	uint32_t ctrl = intel_read_reg(dev, E1000_REG_CTRL);

	printf_serial(
		"[%s] CTRL: %llx FD:%d LRST:%d ASDE:%d SLU:%d ILOS:%d SPEED:%d FRCSPD:%d FRCDPLX:%d SDP0_DATA:%d SDP1_DATA:%d ADVD3WUC:%d EPPM:%d SDP0_IODIR:%d SDP1_IODIR:%d RST:%d RFCE:%d TFCE:%d VME:%d PHY_RST:%d\r\n",
		dev->family->name,
		(unsigned long long) ctrl,
		FIELD_GET(E1000_CTRL_FD, ctrl),
		FIELD_GET(E1000_CTRL_LRST, ctrl),
		FIELD_GET(E1000_CTRL_ASDE, ctrl),
		FIELD_GET(E1000_CTRL_SLU, ctrl),
		FIELD_GET(E1000_CTRL_ILOS, ctrl),
		FIELD_GET(E1000_CTRL_SPEED_MASK, ctrl), // 00 = 10mbps, 01 = 100mbps, 10 = 1000mbps, 11 = unused
		FIELD_GET(E1000_CTRL_FRCSPD, ctrl),
		FIELD_GET(E1000_CTRL_FRCDPLX, ctrl),
		FIELD_GET(E1000_CTRL_SDP0_DATA, ctrl),
		FIELD_GET(E1000_CTRL_SDP1_DATA, ctrl),
		FIELD_GET(E1000_CTRL_ADVD3WUC, ctrl),
		FIELD_GET(E1000_CTRL_EN_PHY_PWR_MGMT, ctrl),
		FIELD_GET(E1000_CTRL_SDP0_IODIR, ctrl),
		FIELD_GET(E1000_CTRL_SDP1_IODIR, ctrl),
		FIELD_GET(E1000_CTRL_RST, ctrl),
		FIELD_GET(E1000_CTRL_RFCE, ctrl),
		FIELD_GET(E1000_CTRL_TFCE, ctrl),
		FIELD_GET(E1000_CTRL_VME, ctrl),
		FIELD_GET(E1000_CTRL_PHY_RST, ctrl)
	);
}

/**
 * @brief Dumps basically everyhing of interest for debugging the driver or state of the card
 */
void intel_dump_state(intel_dev_t* dev) {
	const char* n = dev->family->name;

	printf_serial("[%s][DUMP] STATUS=%08X CTRL=%08X RCTL=%08X TCTL=%08X\r\n", n, (unsigned) intel_read_reg(dev, E1000_REG_STATUS), (unsigned) intel_read_reg(dev, E1000_REG_CTRL), (unsigned) intel_read_reg(dev, E1000_REG_RCTL), (unsigned) intel_read_reg(dev, E1000_REG_TCTL));
	printf_serial("[%s][DUMP] RX: RDBAL=%08X RDBAH=%08X RDLEN=%u RDH=%u RDT=%u (sw next=%u, ring phys=%llx)\r\n", n, (unsigned) intel_read_reg(dev, E1000_REG_RDBAL), (unsigned) intel_read_reg(dev, E1000_REG_RDBAH), (unsigned) intel_read_reg(dev, E1000_REG_RDLEN), (unsigned) intel_read_reg(dev, E1000_REG_RDH), (unsigned) intel_read_reg(dev, E1000_REG_RDT), (unsigned) dev->rx_next, (unsigned long long) dev->rx_ring_phys);
	printf_serial("[%s][DUMP] TX: TDBAL=%08X TDBAH=%08X TDLEN=%u TDH=%u TDT=%u (sw next=%u, ring phys=%llx)\r\n", n, (unsigned) intel_read_reg(dev, E1000_REG_TDBAL), (unsigned) intel_read_reg(dev, E1000_REG_TDBAH), (unsigned) intel_read_reg(dev, E1000_REG_TDLEN), (unsigned) intel_read_reg(dev, E1000_REG_TDH), (unsigned) intel_read_reg(dev, E1000_REG_TDT), (unsigned) dev->tx_next, (unsigned long long) dev->tx_ring_phys);

	for (int i = 0; i < 3; i++) {
		printf_serial("[%s][DUMP] rx[%d]: addr=%llx len=%u status=%02X err=%02X\r\n", n, i, (unsigned long long) dev->rx_ring[i].addr, (unsigned) dev->rx_ring[i].length, (unsigned) dev->rx_ring[i].status, (unsigned) dev->rx_ring[i].errors);
		printf_serial("[%s][DUMP] tx[%d]: addr=%llx len=%u cmd=%02X status=%02X\r\n", n, i, (unsigned long long) dev->tx_ring[i].addr, (unsigned) dev->tx_ring[i].length, (unsigned) dev->tx_ring[i].cmd, (unsigned) dev->tx_ring[i].status);
	}

	// These clear on read, so this is a one-shot dump.
	printf_serial("[%s][DUMP] GPTC=%u GPRC=%u MPC=%u RNBC=%u CRCERRS=%u\r\n", n, (unsigned) intel_read_reg(dev, E1000_REG_GPTC), (unsigned) intel_read_reg(dev, E1000_REG_GPRC), (unsigned) intel_read_reg(dev, E1000_REG_MPC), (unsigned) intel_read_reg(dev, E1000_REG_RNBC), (unsigned) intel_read_reg(dev, E1000_REG_CRCERRS));
}

// ------------------------------------------------------------------------------------------------
// RX
// ------------------------------------------------------------------------------------------------

static bool intel_rx_alloc(intel_dev_t* dev) {
	size_t ring_size = INTEL_RX_DESC_COUNT * sizeof(intel_rx_desc_t);

	dev->rx_ring = kalloc_dma(ring_size, DMA_ZONE_32BIT | DMA_ALIGN_128, 0, &dev->rx_ring_phys);
	if (!dev->rx_ring) return false;

	for (uint32_t i = 0; i < INTEL_RX_DESC_COUNT; i++) {
		uintptr_t buf_phys;
		dev->rx_bufs[i] = kalloc_dma(INTEL_RX_BUF_SIZE, DMA_ZONE_32BIT | DMA_ALIGN_16, 0, &buf_phys);
		if (!dev->rx_bufs[i]) return false; // TODO: free what was allocated

		dev->rx_ring[i].addr = buf_phys;
		dev->rx_ring[i].status = 0;
	}

	dev->rx_next = 0;
	return true;
}

bool intel_rx_init(intel_dev_t* dev) {
	if (!intel_rx_alloc(dev)) return false;

	// RX must be off while we change the ring registers
	intel_write_reg(dev, E1000_REG_RCTL, 0);

	intel_write_reg(dev, E1000_REG_RDBAL, (uint32_t) (dev->rx_ring_phys & 0xFFFFFFFF));
	intel_write_reg(dev, E1000_REG_RDBAH, (uint32_t) ((uint64_t) dev->rx_ring_phys >> 32));
	// This is in bytes, not descriptors
	intel_write_reg(dev, E1000_REG_RDLEN, INTEL_RX_DESC_COUNT * sizeof(intel_rx_desc_t));

	// Head and tail both start at 0 (ring empty from the NIC's point of view)
	intel_write_reg(dev, E1000_REG_RDH, 0);
	intel_write_reg(dev, E1000_REG_RDT, 0);

	// We poll, so no delay timers are needed, and we don't use checksum offload
	intel_write_reg(dev, E1000_REG_RDTR, 0);
	intel_write_reg(dev, E1000_REG_RADV, 0);
	intel_write_reg(dev, E1000_REG_RXCSUM, 0);

	return true;
}

void intel_rx_enable(intel_dev_t* dev) {
	// BSIZE = 00 and BSEX = 0 means 2048 byte buffers, so neither is set here
	uint32_t rctl = E1000_RCTL_EN | E1000_RCTL_BAM | E1000_RCTL_SECRC | dev->rctl_extra;
	intel_write_reg(dev, E1000_REG_RCTL, rctl);
	intel_flush(dev);

	// If the tail is set before RCTL.EN, the NIC is allowed to start fetching as soon as it's enabled.
	// By setting RDT last, we control when the NIC actually starts fetching so it's predictable.
	// Tail is the first descriptor it may NOT use, so count - 1 makes descriptors 0..count-2 available
	intel_write_reg(dev, E1000_REG_RDT, INTEL_RX_DESC_COUNT - 1);
}

void intel_rx_poll(intel_dev_t* dev) {
	while (true) {
		volatile intel_rx_desc_t* desc = &dev->rx_ring[dev->rx_next];

		if (!(desc->status & E1000_RXD_STAT_DD)) break;

		// A 2048-byte buffer with no long packet mode fits any normal frame in one descriptor
		// Anything without EOP is unexpected, as is any error
		if (desc->errors != 0 || !(desc->status & E1000_RXD_STAT_EOP)) {
			nic_rx_error(&dev->nic);
		} else {
			nic_rx(&dev->nic, dev->rx_bufs[dev->rx_next], desc->length);
		}

		desc->status = 0;

		// Give this descriptor back to the NIC by moving the tail onto it.
		intel_write_reg(dev, E1000_REG_RDT, dev->rx_next);
		dev->rx_next = (dev->rx_next + 1) % INTEL_RX_DESC_COUNT;
	}
}

// ------------------------------------------------------------------------------------------------
// TX
// ------------------------------------------------------------------------------------------------

static bool intel_tx_alloc(intel_dev_t* dev) {
	size_t ring_size = INTEL_TX_DESC_COUNT * sizeof(intel_tx_desc_t);

	dev->tx_ring = kalloc_dma(ring_size, DMA_ZONE_32BIT | DMA_ALIGN_128, 0, &dev->tx_ring_phys);
	if (!dev->tx_ring) return false;

	for (uint32_t i = 0; i < INTEL_TX_DESC_COUNT; i++) {
		uintptr_t buf_phys;
		dev->tx_bufs[i] = kalloc_dma(INTEL_TX_BUF_SIZE, DMA_ZONE_32BIT | DMA_ALIGN_16, 0, &buf_phys);
		if (!dev->tx_bufs[i]) return false; // TODO: free what was allocated

		dev->tx_ring[i].addr = buf_phys;
		dev->tx_ring[i].cmd = 0;
		dev->tx_ring[i].status = E1000_TXD_STAT_DD; // free
	}

	dev->tx_next = 0;
	return true;
}

bool intel_tx_init(intel_dev_t* dev) {
	if (!intel_tx_alloc(dev)) return false;

	// TX must be off while we change the ring registers.
	// We need to keep the other bits. The reset defaults (bits 29:28, MULR) must survive, tune_queues even reads MULR to set TARC1.
	intel_write_reg(dev, E1000_REG_TCTL, intel_read_reg(dev, E1000_REG_TCTL) & ~E1000_TCTL_EN);

	intel_write_reg(dev, E1000_REG_TDBAL, (uint32_t) (dev->tx_ring_phys & 0xFFFFFFFF));
	intel_write_reg(dev, E1000_REG_TDBAH, (uint32_t) ((uint64_t) dev->tx_ring_phys >> 32));
	intel_write_reg(dev, E1000_REG_TDLEN, INTEL_TX_DESC_COUNT * sizeof(intel_tx_desc_t));

	// Head == tail means the ring is empty
	intel_write_reg(dev, E1000_REG_TDH, 0);
	intel_write_reg(dev, E1000_REG_TDT, 0);

	intel_write_reg(dev, E1000_REG_TIDV, 0);
	intel_write_reg(dev, E1000_REG_TADV, 0);

	// Copper value from Linux
	// Fiber/SerDes parts would want something different, which is why they are mostly excluded
	intel_write_reg(dev, E1000_REG_TIPG, dev->family->tipg);

	return true;
}

void intel_tx_enable(intel_dev_t* dev) {
	// PSP pads short packets up to 64 bytes, so we don't have to deal with it ourselves
	uint32_t tctl = intel_read_reg(dev, E1000_REG_TCTL);
	tctl |= E1000_TCTL_EN | E1000_TCTL_PSP | dev->tctl_extra;
	FIELD_WRITE(tctl, E1000_TCTL_CT, E1000_TCTL_CT_DEFAULT);
	// This technically should be figured out from the actual duplex value.
	// By default the PHY will autoneg a full duplex, and I don't see any reason it'd ever negotiate a half duplex, so it's hardcoded.
	// Technically we should change this on link status changes.
	FIELD_WRITE(tctl, E1000_TCTL_COLD, E1000_TCTL_COLD_FULL_DUPLEX);
	intel_write_reg(dev, E1000_REG_TCTL, tctl);
	intel_flush(dev);
}

/**
 * @brief Send a TX packet.
 *
 * @param dev Device to send from
 * @param data Data to be sent. Should not include CRC or End of Packet.
 * @param len Length of the packet
 * @return true If the packet sent successfully
 * @return false If ring is full, try again
 */
bool intel_tx_send(intel_dev_t* dev, const void* data, uint16_t len) {
	if (len == 0 || len > INTEL_TX_MAX_FRAME) return false;

	uint32_t idx = dev->tx_next;
	uint32_t next = (idx + 1) % INTEL_TX_DESC_COUNT;
	volatile intel_tx_desc_t* desc = &dev->tx_ring[idx];

	// The descriptor must be done (free), and so must the one after it
	// Like RX, the NIC treats head == tail as "empty", so we can never let the tail wrap around onto a descriptor that's still in use
	if (!(desc->status & E1000_TXD_STAT_DD)) return false;
	if (!(dev->tx_ring[next].status & E1000_TXD_STAT_DD)) return false;

	memcpy(dev->tx_bufs[idx], data, len);

	desc->length = len;
	desc->cso = 0;
	desc->css = 0;
	desc->special = 0;
	// IFCS appends the CRC on its own
	// EOP sets the end of packet on its own
	// RS tells the NIC to write back DD when done
	desc->cmd = E1000_TXD_CMD_EOP | E1000_TXD_CMD_IFCS | E1000_TXD_CMD_RS;
	desc->status = 0; // make sure DD is clear

	// The descriptor and buffer writes must be visible before the NIC is told about them
	cpu_memory_barrier();

	dev->tx_next = next;
	intel_write_reg(dev, E1000_REG_TDT, next);

	return true;
}

// ------------------------------------------------------------------------------------------------
// NIC glue
// ------------------------------------------------------------------------------------------------

static bool intel_nic_send(nic_t* nic, const void* data, uint16_t len) {
	return intel_tx_send((intel_dev_t*) nic->priv, data, len);
}

static void intel_nic_poll(nic_t* nic) {
	intel_rx_poll((intel_dev_t*) nic->priv);
}

static bool intel_nic_link_up(nic_t* nic) {
	return intel_link_up((intel_dev_t*) nic->priv);
}

static const nic_ops_t intel_nic_ops = {
	.send = intel_nic_send,
	.poll = intel_nic_poll,
	.link_up = intel_nic_link_up
};

// ------------------------------------------------------------------------------------------------
// Setup
// ------------------------------------------------------------------------------------------------

intel_dev_t* intel_setup(wallos_device_t* wdev, const intel_family_t* family) {
	if (!family || !family->reset || !family->configure_link) return NULL;

	intel_dev_t* dev = kcalloc(1, sizeof(intel_dev_t));
	if (!dev) return NULL;

	dev->family = family;

	// --------------------------------------------------------------------------------------------
	// PCI Config
	// --------------------------------------------------------------------------------------------

	int is_io = 0, is_64 = 0;

	uint8_t bus = wdev->location.pci.bus;
	uint8_t slot = wdev->location.pci.slot;
	uint8_t function = wdev->location.pci.function;

	dev->pci_bus = bus;
	dev->pci_slot = slot;
	dev->pci_function = function;

	dev->reg_phys_base = pci_read_bar(bus, slot, function, 0, &is_io, &is_64);
	dev->reg_size = pci_bar_size(bus, slot, function, 0);

	if (!dev->reg_phys_base || is_io) {
		printf_serial("[%s][WARN] BAR0 reported an invalid address or was in IO mode.\r\n", family->name);
		kfree(dev);
		return NULL;
	}

	if (is_64) {
		// BAR1 is the upper bits of the reg_base
		// TODO: this technically isn't correct, the lower bits are masked off.
		dev->reg_phys_base = dev->reg_phys_base | ((uint64_t) pci_read_bar(bus, slot, function, 1, NULL, NULL) << 32);
	}

	dev->dev_id = wdev->device_id;

	// Flash BAR we don't need it (here)
	// ICH/PCH parts will need it for NVM access

	// We want it as UC
	dev->reg_mmio_base = mapKernelLocationWithFlags(dev->reg_phys_base, dev->reg_size, BIT_PRESENT | BIT_WRITE | VMM_CACHE_BITS_UC);

	// Enable bus mastering and memory space in the PCI setup
	pci_set_bus_master(bus, slot, function, true);
	pci_set_mem_space(bus, slot, function, true);

	// --------------------------------------------------------------------------------------------
	// Device Setup
	// --------------------------------------------------------------------------------------------

	if (!family->reset(dev)) {
		printf_serial("[%s][WARN] Failed to reset controller, it may have taken too long.\r\n", family->name);
		unmapKernelLocation(dev->reg_phys_base, dev->reg_size);
		kfree(dev);
		return NULL;
	}

	family->configure_link(dev);
	intel_log_ctrl(dev);

	// --------------------------------------------------------------------------------------------
	// MAC Address
	// --------------------------------------------------------------------------------------------

	bool have_mac = family->read_mac ? family->read_mac(dev, dev->mac) : intel_read_mac_from_ra(dev, dev->mac);
	if (!have_mac) {
		printf_serial("[%s][WARN] No valid MAC in hardware, generating one.\r\n", family->name);
		// we fallback to a locally administered, unicast address
		intel_generate_mac(dev);
	}

	printf_serial("[%s] MAC Address: %02X:%02X:%02X:%02X:%02X:%02X\r\n", family->name, dev->mac[0], dev->mac[1], dev->mac[2], dev->mac[3], dev->mac[4], dev->mac[5]);

	// RAL0/RAH0 pair is always the address for the ethernet controller itself
	intel_write_mac(dev);

	// Entry 0 is written above, all the other entries may be initialized to something not zero.
	// We need to zero them (for the entries the family says it owns).
	for (uint32_t i = 1; i < family->rar_count; i++) {
		intel_write_reg(dev, E1000_REG_RAL + i * 8, 0);
		intel_write_reg(dev, E1000_REG_RAH + i * 8, 0);
	}

	// --------------------------------------------------------------------------------------------
	// Rings
	// --------------------------------------------------------------------------------------------

	if (!intel_rx_init(dev) || !intel_tx_init(dev)) {
		printf_serial("[%s][WARN] Failed to allocate descriptor rings.\r\n", family->name);
		// TODO: free the rings
		unmapKernelLocation(dev->reg_phys_base, dev->reg_size);
		kfree(dev);
		return NULL;
	}

	if (family->tune_queues) family->tune_queues(dev);

	intel_rx_enable(dev);
	intel_tx_enable(dev);

	memcpy(dev->nic.mac, dev->mac, NIC_MAC_LEN);
	dev->nic.ops = &intel_nic_ops;
	dev->nic.priv = dev;
	nic_register(&dev->nic);

	// If the link is already up, we can set TX to enable
	intel_link_up(dev);

	return dev;
}

// ------------------------------------------------------------------------------------------------
// DM hooks
// ------------------------------------------------------------------------------------------------

void intel_attach(wallos_device_t* wdev, const intel_family_t* family) {
	intel_dev_t* nic = intel_setup(wdev, family);
	wdev->driver_data = (void*) nic;
	if (!nic) return;

	// The PCI driver assigns us a name as is
}

void intel_detach(wallos_device_t* wdev) {
	intel_dev_t* dev = (intel_dev_t*) wdev->driver_data;
	if (!dev) return;

	nic_unregister(&dev->nic);

	if (dev->family->shutdown) dev->family->shutdown(dev);

	if (wdev->name) kfree((void*) wdev->name);
	wdev->name = NULL;

	// technically we're leaking the rings, but when does a PCI NIC get removed during execution?
	// TODO: proper cleanup. maybe.
	kfree(dev);
	wdev->driver_data = NULL;
}