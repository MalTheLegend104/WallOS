#ifndef WALLOS_E1000_H
#define WALLOS_E1000_H

#include <drivers/net/intel/common.h>

#ifdef __cplusplus
extern "C" {
#endif

	// The original e1000 family (82540/82541/82543/82545/82546).
	// Everything shared (registers, rings, MAC, link helpers) lives in common.h.
	// This family only supplies reset, link configuration, and MAC sourcing.
	extern const intel_family_t e1000_family;

#ifdef __cplusplus
}
#endif

#endif // WALLOS_E1000_H