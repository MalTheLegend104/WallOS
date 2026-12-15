#include <drivers/net/intel/e1000.h>
#include <drivers/net/nic.h>
#include <print_type.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <multiboot.h>
#include <panic.h>

#include <acpi/acpi_init.h>

#include <scheduler/arch.h>

#include <drivers/keyboard.h>
#include <drivers/pci.h>
#include <drivers/sata/pio.h>
#include <drivers/serial.h>
#include <drivers/usb/usb_core.h>

#include <klibc/cpuid_calls.h>
#include <klibc/display.h>
#include <klibc/features.hpp>
#include <klibc/kprint.h>
#include <klibc/logger.h>
#include <klibc/multiboot.h>

#include <memory/kernel_alloc.h>
#include <memory/physical_mem.h>
#include <memory/virtual_mem.h>

#include <system/cpuid.h>
#include <system/idt.h>
#include <system/poll.h>
#include <system/timer.h>

#include <terminal/wall_shell.h>
#include <x86_64/timing.h>

#include <terminal/commands/system_commands.h>
#include <terminal/terminal.h>

#include <filesystem/filesystems.h>


/* Okay, this is where the fun begins. Literally and figuratively.
 * We mark these extern c because we need to call it from asm,
 * because asm can't see c++ functions. Cool, no big deal.
 * But you may be saying, "if we mark it extern c we can't use c++ features."
 * You sweet sweet child. Welcome to OSDEV. We torture compilers and break languages.
 * Everything here is C++.
 * You can use templates. You can use classes. You can use namespaces.
 * We are just TRICKING the linker into thinking this is C.
 * The linker trust us. It shouldn't. This isn't the only time we abuse it.
 */
extern "C" {
	void kernel_main(unsigned int magic, multiboot_info* mbt_info);
	void __cxa_pure_virtual() {}; // needed for pure virtual functions
}

#pragma GCC diagnostic ignored "-Wunused-parameter"
int bootdev_command(int argc, char** argv) {
	const auto a = getBootDev();
	printf_color(PRINT_COLOR_LIGHT_CYAN, PRINT_DEFAULT_BG, "BIOS Drive Number: 0x%x\n", a->biosdev);

	display_set_colors(PRINT_COLOR_CYAN, PRINT_DEFAULT_BG);
	printf("Partition: %d (not relevant for floppy or cd-rom)\n", a->part);
	printf("SubPart: %d (not relevant for floppy or cd-rom)\n", a->slice);
	display_set_colors_default();

	display_set_colors(PRINT_COLOR_PINK, PRINT_DEFAULT_BG);
	switch (a->biosdev) {
		case 0x00: printf("Boot device assumed to be floppy. How did you get here...?\n"); break;
		case 0x80: printf("Boot device assumed to be hard drive.\n"); break;
		case 0xE0: printf("Boot device assumed to be CD-ROM (or similar).\n"); break;
		default:   printf("Boot device unknown. How did you get here...? (seriously please let me know)\n");
	}
	display_set_colors_default();
	return 0;
}

int testKalloc(int argc, char** argv) {
	char* a = (char*) kalloc(12);
	printf("Kalloc 64: 0x%llx\n", a);
	memset(a, 0, 64);
	a[0] = 'K';
	a[1] = 'A';
	a[2] = 'L';
	a[3] = 'L';
	a[4] = 'O';
	a[5] = 'C';
	a[6] = '\0';
	printf("%s\n", a);
	kfree(a);
	return 0;
}

#include <syscall/syscall.h>

#pragma GCC diagnostic ignored "-Wunused-parameter"
int syscall_command(int argc, char** argv) {
	uint64_t syscall_number = UINT64_MAX;
	// We default to the 64 bit max, anything outside of 0-255 isn't valid.
	uint64_t arg1 = 0;
	if (argc > 1) {
		syscall_number = atoi(argv[1]);
	}

	if (argc > 2) {
		arg1 = atoi(argv[2]);
	}
	uint64_t ret;
	__asm__ volatile(
		"movq %1, %%rax\n\t"
		"movq %2, %%rdi\n\t"
		"int $0x42\n\t"
		"movq %%rax, %0\n\t"
		: "=r"(ret)
		: "r"(syscall_number), "r"(arg1)
		: "rax", "rdi"
	);
	return ret;
}

/* TODO: Remove this when PMM is fixed. */
#define JANKY_INITRD_LOADER
#ifdef JANKY_INITRD_LOADER
extern "C" {
	extern uint64_t _initrd_start_;
	extern uint64_t _initrd_end_;
	uint64_t _initrd_size;
	uint8_t* _initrd_data;
}

void init_initrd() {
	_initrd_size = (size_t) &_initrd_end_ - (size_t) &_initrd_start_;
	_initrd_data = (uint8_t*) &_initrd_start_;

	printf_serial("[initrd] Initrd start: 0x%llx\r\n", &_initrd_start_);
	printf_serial("[initrd] Initrd end: 0x%llx\r\n", &_initrd_end_);
	printf_serial("[initrd] Initrd size: %llu bytes\r\n", (uint64_t) &_initrd_end_ - (uint64_t) &_initrd_start_);
}
#endif // JANKY_INITRD_LOADER


/**
 * This allows write-combining.
 * This is mainly for the framebuffer (but likely helps us elsewhere).
 */
void init_pat() {
	uint32_t low, high;
	// Read IA32_PAT MSR (0x277)
	asm volatile("rdmsr" : "=a"(low), "=d"(high) : "c"(0x277));

	// We modify Slot 7 (top 8 bits of the high 32-bit register)
	// Clear bits 56-63 and set them to 0x01 (Write-Combining)
	high &= ~(0xFFULL << 24);
	high |= (0x01ULL << 24);

	asm volatile("wrmsr" : : "a"(low), "d"(high), "c"(0x277));
}

extern "C" void setup_serial_interrupts();
extern "C" int virt_mem_cli(int argc, char** argv);

/* These are for printing out information about PS/2 controller state.
 * I have had issues with PS/2 on some devices but not others.
 * It mostly has to do with how well some BIOS's emulate the controller.
 * I've honestly kind of resigned to the fact that I *may* not have keyboard support until I get a simple USB driver.
 */
#include <cpu_io.h>
static inline bool wait_output() {
	for (int i = 0; i < 50000; i++)
		if (inb(0x64) & 0x01) return true;
	return false;
}

void keyboard_debug() {
	// Status register (port 0x64)
	uint8_t status = inb(0x64);
	printf_serial("=== PS/2 8042 Debug ===\r\n");
	printf_serial("Status Register (0x%02x):\r\n", status);
	printf_serial("  Output buffer full:  %d\r\n", (status >> 0) & 1);
	printf_serial("  Input buffer full:   %d\r\n", (status >> 1) & 1);
	printf_serial("  System flag:         %d\r\n", (status >> 2) & 1);
	printf_serial("  Command/data:        %d\r\n", (status >> 3) & 1);
	printf_serial("  Keyboard locked:     %d\r\n", (status >> 4) & 1);
	printf_serial("  Aux buffer full:     %d\r\n", (status >> 5) & 1);
	printf_serial("  Timeout error:       %d\r\n", (status >> 6) & 1);
	printf_serial("  Parity error:        %d\r\n", (status >> 7) & 1);

	// Read config byte (command 0x20)
	uint8_t config = 0xFF;
	outb(0x64, 0x20);
	if (wait_output()) config = inb(0x60);
	printf_serial("Config Byte (0x%02x):\r\n", config);
	printf_serial("  Port 1 interrupt:    %d\r\n", (config >> 0) & 1);
	printf_serial("  Port 2 interrupt:    %d\r\n", (config >> 1) & 1);
	printf_serial("  System flag:         %d\r\n", (config >> 2) & 1);
	printf_serial("  Port 1 clock:        %d (0=enabled)\r\n", (config >> 4) & 1);
	printf_serial("  Port 2 clock:        %d (0=enabled)\r\n", (config >> 5) & 1);
	printf_serial("  Port 1 translation:  %d\r\n", (config >> 6) & 1);
	printf_serial("======================\r\n");
}

#include <acpi/acpi_api.h>
#include <device/device_manager.h>
#include <drivers/driver_manager.h>
#include <drivers/sata/ahci.h>
#include <drivers/usb/hosts/xhci.h>
#include <filesystem/initrd.h>
#include <filesystem/vfs.h>
#include <filesystem/wdm.h>
#include <klibc/internal_calls.h>
#include <klibc/kernel_rng.h>

extern "C" int tst_command(int argc, char** argv) {
	// this is just going to be a "permanent" command to let me quickly test things.
	// I routinely end up adding and removing this stupid command signature from this file when needing to do targeted testing.

	(void) argc;
	(void) argv;

	return 0;
}

extern "C" {

	extern const ws_command_argument_t acpi_args[];
	extern const size_t acpi_args_count;

	extern const ws_command_argument_t driver_cli_args[];
	extern const size_t driver_cli_args_count;

	extern const ws_command_argument_t cpu_info_args[];
	extern const size_t cpu_info_args_count;

	// extern const ws_command_argument_t serial_cli_args[];
	// extern const size_t serial_cli_args_count;

	extern const ws_command_t serial_command;

	extern const ws_command_argument_t device_cmd_args[];
	extern const size_t device_cmd_args_count;

	extern const ws_command_argument_t virt_mem_cli_args[];
	extern const size_t virt_mem_cli_args_count;

	extern const ws_command_t kilo_cmd;

	extern int cpu_info(int argc, char** argv);

	extern const ws_command_argument_t sched_test_args[];
	extern const size_t sched_test_args_count;
	extern int sched_test(int argc, char** argv);

	extern const ws_command_argument_t vmm_test_args[];
	extern const size_t vmm_test_args_count;
	extern int vmm_test(int argc, char** argv);

	extern const ws_command_argument_t proc_cli_args[];
	extern const size_t proc_cli_args_count;
	int proc(int argc, char** argv);

	void system_poll_start(void);
	void elf_cli_register(void);
	ws_error_t atlas_register(void);

	void set_initial_cwd(const char* str);

	void intel_nic_init();
	// bool nic_test_arp(nic_t* nic, const uint8_t target_ip[4]);
	void register_drive_filesystems(void);
}


void setup_commands() {

	registerSystemCommands();

	ws_command_t kalloc_command = {};
	kalloc_command.main_func = testKalloc;
	kalloc_command.command_name = "kalloc";
	ws_registerCommand(kalloc_command);

	ws_command_t acpi_ws_command = {};
	acpi_ws_command.main_func = acpi_command;
	acpi_ws_command.command_name = "acpi";
	acpi_ws_command.arguments = acpi_args;
	acpi_ws_command.arguments_count = acpi_args_count;
	ws_registerCommand(acpi_ws_command);

	ws_command_t syscall_ws_command = {};
	syscall_ws_command.main_func = syscall_command;
	syscall_ws_command.command_name = "syscall";
	ws_registerCommand(syscall_ws_command);

	ws_command_t bootdev_ws_command = {};
	bootdev_ws_command.main_func = bootdev_command;
	bootdev_ws_command.command_name = "bootdev";
	ws_registerCommand(bootdev_ws_command);

	ws_registerCommand(serial_command);

	ws_command_t vmm_command = {};
	vmm_command.main_func = virt_mem_cli;
	vmm_command.command_name = "vmm";
	vmm_command.arguments = virt_mem_cli_args;
	vmm_command.arguments_count = virt_mem_cli_args_count;
	ws_registerCommand(vmm_command);

	ws_command_t device_command = {};
	device_command.main_func = device_cmd;
	device_command.command_name = "device";
	device_command.arguments = device_cmd_args;
	device_command.arguments_count = device_cmd_args_count;
	device_command.aliases = dev_aliases;
	device_command.alias_count = 1;
	ws_registerCommand(device_command);

	ws_command_t cpu_command = {};
	cpu_command.main_func = cpu_info;
	cpu_command.command_name = "cpu";
	cpu_command.arguments = cpu_info_args;
	cpu_command.arguments_count = cpu_info_args_count;
	ws_registerCommand(cpu_command);

	// ws_command_t sched_test_command = {};
	// sched_test_command.main_func = sched_test;
	// sched_test_command.command_name = "sched";
	// sched_test_command.arguments = sched_test_args;
	// sched_test_command.arguments_count = sched_test_args_count;
	// ws_registerCommand(sched_test_command);

	// ws_command_t vmm_test_command = {};
	// vmm_test_command.main_func = vmm_test;
	// vmm_test_command.command_name = "vmmt";
	// vmm_test_command.arguments = vmm_test_args;
	// vmm_test_command.arguments_count = vmm_test_args_count;
	// ws_registerCommand(vmm_test_command);

	ws_command_t driver_command = {};
	driver_command.main_func = driver_cli;
	driver_command.command_name = "driver";
	driver_command.arguments = driver_cli_args;
	driver_command.arguments_count = driver_cli_args_count;
	ws_registerCommand(driver_command);

	ws_command_t proc_cmd = {};
	proc_cmd.main_func = proc;
	proc_cmd.command_name = "proc";
	proc_cmd.arguments = proc_cli_args;
	proc_cmd.arguments_count = proc_cli_args_count;
	ws_registerCommand(proc_cmd);

	ws_registerCommand(kilo_cmd);
	elf_cli_register();
	atlas_register();
}

void kernel_main(unsigned int magic, multiboot_info* mbt_info) {
	// ------------------------------------------------------------------------------------------------
	// Very early init
	// We *are not* guaranteed to have any graphics until after the framebuffer is set up.
	// ------------------------------------------------------------------------------------------------
	// If we have VGA Text Mode, we set it up before everything else.
	// If we don't we have to wait for framebuffer init (which relies on a lot of this early init).
	init_pat();

	initScreen();

	// Tries to initialize all COM port 1-4, if present.
	// Information about serial can be accessed using the `serial` command, to see what got loaded.
	init_all_serial();

	printf_serial("Welcome to WallOS!\r\n");
	vmm_init();

	MultibootManager::initialize(magic, mbt_info);
	cpu_features f = cpuFeatures();
	Features::checkFeatures(&f);
	// Features::enableFeatures();

	// random sidequest, I wanted to support a serial only output mode for a few PCs I have that I don't want to hook up to a monitor
	// this is a rather large project so I'll leave this here for now
	printf_serial("[MB] Serial only?: %s\r\n", str_contains(MultibootManager::getCmdLine(), "all_serial=1") ? "true" : "false");

	rng_seed(rdtsc());

	// This inits the first 22 interrupts + the PIT interrupt (PIT is disabled at this point).
	initIDT();

	// printf_serial("Kernel Mapping End: 0x%llx\r\nRSDP ADDR: 0x%llx\r\n\r\n", Memory::GetMappingEnd(), MultibootManager::getACPI()->rsdp);

	// ------------------------------------------------------------------------------------------------
	// Framebuffer
	// ------------------------------------------------------------------------------------------------
	multiboot_tag_framebuffer* e = MultibootManager::getFramebufferTag();

	display_mode_t display_mode = DISPLAY_MODE_VGA_TEXT;
	if (e->common.framebuffer_type == MULTIBOOT_FRAMEBUFFER_TYPE_RGB) display_mode = DISPLAY_MODE_FRAMEBUFFER;
	if (e->common.framebuffer_type == MULTIBOOT_FRAMEBUFFER_TYPE_EGA_TEXT) display_mode = DISPLAY_MODE_VGA_TEXT;

	vmm_map_framebuffer(
		(uintptr_t) e->common.framebuffer_addr,
		e->common.framebuffer_height * e->common.framebuffer_pitch,
		display_mode == DISPLAY_MODE_VGA_TEXT
	);
	display_init(display_mode);

	// ------------------------------------------------------------------------------------------------
	// Initrd
	// ------------------------------------------------------------------------------------------------
	// We get initrd from grub via a multiboot module tag.
	// We *should* be reserving this memory so it doesn't get allocated to something else.
	// the physical allocator is a horrible mess from past me
	// I'm taking my win with the regular filesystem and leaving this for now.
	// multiboot_tag_module* module_tag = MultibootManager::getModuleTag();
	// printf_serial("    MODULE tag exists. Module command line: %s\r\n", module_tag->cmdline);
	// printf_serial("    Module start: 0x%X, end: 0x%X\r\n", module_tag->mod_start, module_tag->mod_end);
	// printf_serial("    Module Type: %d\r\n", module_tag->type);
	// printf_serial("    Module Size: %d bytes\r\n", module_tag->size);
	// printf_serial("    Module Physical Size: %d bytes\r\n", module_tag->mod_end - module_tag->mod_start);
	// Memory::reserveMemory(module_tag->mod_start, module_tag->mod_end - module_tag->mod_start);

	// I need to move this to be a multiboot module...
	// I mean this works fine and initrd is limited to 2MB so...
	init_initrd();
	/* initrd is always drive 0:
	 * I don't entirely know if I want to keep that as an explicit path or
	 * hide it in /initrd in the virtual FS whenever we get one set up.
	 */
	// mount_drive(0);

	// ------------------------------------------------------------------------------------------------
	// Early Interrupt Handlers
	// ------------------------------------------------------------------------------------------------
	// Things that use interrupts but other init steps depend on should be set here.
	// Everything else should come in the regular interrupt handler section.
	// Everything that needs an IRQ should be done after the PIT as it messes with the mask
	// If it requires allocations, add it after `initKernelAllocator()`
	io_delay_init(); // uses outb(0x80, 0) to try to add a small delay. it's best effort if we don't have a good resolution timer
	// I thought I fixed that this will destroy the PIT state if called after pit_init?
	// apparently didn't (or lost the commit) and dont feel like fixing it
	timer_no_interrupts_init(); // sets up TSC timing for ACPI on x86_64
	pit_init(1000);
	rtc_cmos_init();

	i8042_flush();
	keyboard_init();
	keyboard_debug();

	// ------------------------------------------------------------------------------------------------
	// Physical Memory & Allocators
	// ------------------------------------------------------------------------------------------------
	pmm_init(MultibootManager::getMMap());
	initKernelAllocator();

	// The last thing this requires is the allocator.
	display_init_late();
	// ------------------------------------------------------------------------------------------------
	// Regular Interrupt Handlers
	// ------------------------------------------------------------------------------------------------
	syscall_init();
	setup_serial_interrupts();

	// ------------------------------------------------------------------------------------------------
	// ACPI
	// ------------------------------------------------------------------------------------------------
	uint64_t acpi_runtime = timer_uptime_ms();
	initialize_acpi();
	acpi_runtime = timer_uptime_ms() - acpi_runtime;
	printf_color(PRINT_COLOR_PINK, PRINT_DEFAULT_BG, "ACPI Init took a total of %llu ms\n", acpi_runtime);

	// ------------------------------------------------------------------------------------------------
	// Device Discovery
	// ------------------------------------------------------------------------------------------------
	serial_register_devices();
	pci_discover();
	// uhci_register();

	// Not really device discovery, but it needs to exist after acpi init so...
	hpet_init();
	pit_init_dev();

	// ------------------------------------------------------------------------------------------------
	// Drive detection (and eventual virtual FS setup)
	// ------------------------------------------------------------------------------------------------
	// I have no better spot to put this so it goes here.
	detect_ide_drives();
	// TODO: I commented this out because initializing a specific drive on one of my test PCs takes FOREVER
	// Need to re-enable this when done with AHCI
	ahci_register_driver();

	// TODO: the device manager doesn't see partitioned (or non-partitioned) sata devices as bound
	// not a huge deal, just dont want to forget it

	WDM_Init();
	register_drive_filesystems();

	WDM_DriveHandle initrd = initrd_wdm_init(INITRD_FLAG_NONE);
	if (!initrd) panic_s("initrd: WDM registration failed");
	filesystem_status_t initrd_status = filesystem_mount_explicit(initrd, "/initrd", FILESYSTEM_FAT12_16);

	if (initrd_status != FILESYSTEM_SUCCESS) {
		printf_serial("[INITRD][ERROR] Failed to mount with reason %u\r\n", initrd_status);
	} else {
		set_initial_cwd("/initrd");
	}

	// register_usb_controller_drivers();
	usb_init();
	intel_nic_init();

	printf_color(PRINT_COLOR_GREEN, PRINT_DEFAULT_BG, "Starting global driver binding...\n");
	dm_bind_all_registered();
	// Doing this twice is a cheap way of forcing it to bind all newly discovered devices in the last pass
	// Technically all drivers are supposed to tell the dm to bind all new devices, but I've found that sometimes it just doesnt work to call dm_bind_dev on a newly created device
	// Rather than figuring out the root cause, we just do it twice
	printf_color(PRINT_COLOR_GREEN, PRINT_DEFAULT_BG, "Global driver binding pass two...\n");
	dm_bind_all_registered();

	// ------------------------------------------------------------------------------------------------
	// CPU Init
	// Also starts the scheduler. The BSP inherits this code path.
	// ------------------------------------------------------------------------------------------------
	arch_init_cpus();
	system_poll_start(); // this is a task that polls for subsystems that require it. it's a P1 task.

	// Small NIC test
	// The arp code I wrote will not stay, it'll be rewritten properly
	// static const uint8_t gw[4] = {192, 168, 50, 1};
	// static const uint8_t gw[4] = {10, 0, 2, 2};
	// nic_t* nic = nic_get_by_index(0);
	// if (nic && !nic_test_arp(nic, gw)) {
		// intel_dump_state((intel_dev_t*) nic->priv);
	// }
	// WALLOS_CLI_HLT();
	// ------------------------------------------------------------------------------------------------
	// ------------------------------------------------------------------------------------------------
	// Everything after this point should be handoff code.
	// ------------------------------------------------------------------------------------------------
	// ------------------------------------------------------------------------------------------------
	printf_serial("Ended kernel init... handing control to WallShell.\r\n");
	printf_color(PRINT_COLOR_PINK, PRINT_DEFAULT_BG, "Ended kernel init... Press `ESC` to hand control to WallShell.\r\n");

	// After we're done checking features, we need to set up our terminal.
	// Eventually this will be a userspace program.
	setup_commands();
	ws_terminalMain();

	// char* cmd[] = { "dev", "list", "-u" };
	// device_cmd(3, cmd);

	// char* cmd2[] = { "dev", "list", "-b" };
	// device_cmd(3, cmd2);

	// // char* cmd2[] = { "time", "-i" };
	// // time_command(2, cmd2);

	printf_color(PRINT_COLOR_YELLOW, PRINT_DEFAULT_BG, "You've returned from the main kernel terminal.\nThe only thing that will happen now is waiting for power events or timer callbacks.\n");

	// while (true)
	while (true) {
		acpi_poll_events();
		// the only interrupts should be ACPI, serial, or timer at 1000hz
		// We could busy wait or pause, but it really wouldn't matter.
		WALLOS_HLT();
	}
}
