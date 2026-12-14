# Intel Network Driver(s)

There's currently 4 main categories of Intel NIC drivers: e1000, e1000e, igb, and igc. 
The e1000 and e1000e are incredibly common as emulation targets, and earlier PCI/PCIe Intel NICs.
One of my testing systems has an Intel I350, which is an igb card, and therefore I will likely implement that driver as well.

> There are other categories of Intel network devices, but these are the main ones and cover 99% of what should be encountered.

## Driver to Hardware Quick Reference

> This is most certainly not an exhaustive list, it was put together quickly on relatively minimal research.

| Driver | Hardware families                                        |
| ------ | -------------------------------------------------------- |
| e1000  | 82540, 82541, 82542, 82543, 82544, 82545, 82546, 82547   |
| e1000e | 82571, 82572, 82573, 82574, 82583, ICH8/9/10, PCH family |
| igb    | 82575, 82576, 82580, I350, I210, I211                    |
| igc    | I225, I226 (mostly 2.5GbE)                               |

> The actual drivers I implement use the same PCI Device IDs as linux for each family.

## Project Structure

Each family has it's own dedicated folder, for any implementation specific code.
There is a `common` folder for shared code.
