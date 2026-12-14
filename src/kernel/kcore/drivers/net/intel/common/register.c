#include <device/device_manager.h>
#include <drivers/driver_manager.h>

extern void e1000_init(void);
extern void e1000e_init(void);

void intel_nic_init() {
	e1000_init();
	e1000e_init();
}