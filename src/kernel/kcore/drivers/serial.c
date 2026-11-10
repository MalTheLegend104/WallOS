#include <math.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <stdbool.h>

#include <cpu_io.h>
#include <drivers/serial.h>
#include <klibc/kprint.h>

#include <input/input_handler.h>
#include <system/idt.h>
#include <terminal/wall_shell.h>

// Structure to track which ports actually exist
typedef struct {
	uint16_t base;
	bool present;
	const char* port_name;
} serial_port_t;

static serial_port_t active_ports[] = {
	{COM1, false, "COM1"},
	{COM2, false, "COM2"},
	{COM3, false, "COM3"},
	{COM4, false, "COM4"}
};

#define PORT_COUNT (sizeof(active_ports) / sizeof(active_ports[0]))

static inline void io_wait(void) {
	// Port 0x80 is the standard "post code" port
	// Writing should take ~1us, and it *should* be safe to do on all x86 cpus.
	outb(0x80, 0);
}

int init_serial(uint16_t base_port) {
	outb(REG_IER(base_port), 0x00);
	io_wait(); // Disable interrupts
	outb(REG_LCR(base_port), 0x80);
	io_wait(); // Enable DLAB (set baud rate divisor)

	outb(REG_DATA(base_port), 0x01);
	io_wait(); // Divisor 1 = 115200 baud
	outb(REG_IER(base_port), 0x00);
	io_wait(); // hi byte

	outb(REG_LCR(base_port), 0x03);
	io_wait(); // 8 bits, no parity, one stop bit, DLAB off
	outb(REG_IIR_FCR(base_port), 0xC7);
	io_wait(); // Enable FIFO, clear them, 14-byte threshold
	outb(REG_MCR(base_port), 0x0B);
	io_wait(); // IRQs enabled, RTS/DSR set

	// Loopback test
	outb(REG_MCR(base_port), 0x1E);
	io_wait(); // Set in loopback mode
	outb(REG_DATA(base_port), 0xAE);
	io_wait(); // Send test byte

	// Poll with retries to give slow/virtual UARTs time to loop the byte back.
	bool success = false;
	for (int retry = 0; retry < 1000; retry++) {
		if (inb(REG_LSR(base_port)) & 0x01) { // Check if Data Ready
			if (inb(REG_DATA(base_port)) == 0xAE) {
				success = true;
				break;
			}
		}
		io_wait();
	}

	// Always exit loopback mode, even on failure — leaving it set would be catastrophic.
	outb(REG_MCR(base_port), 0x0F);
	io_wait();

	return success ? 0 : 1;
}

bool detect_uart(uint16_t port) {
	// Use the scratch register (offset +7) to check if a write sticks.
	// If it doesn't, no UART is present at this address.
	uint8_t original = inb(port + 7);

	// Test with two values to avoid false positives from garbage data.
	outb(port + 7, 0x55);
	io_wait();
	if (inb(port + 7) != 0x55) return false;

	outb(port + 7, 0xAA);
	io_wait();
	if (inb(port + 7) != 0xAA) return false;

	// Restore the original value.
	outb(port + 7, original);
	return true;
}

void init_all_serial() {
	for (long unsigned i = 0; i < PORT_COUNT; i++) {
		if (detect_uart(active_ports[i].base)) {
			if (init_serial(active_ports[i].base) == 0) active_ports[i].present = true;
		}
	}
}

#include <device/device_manager.h>

void serial_register_devices() {
	wallos_device_t* root_dev = create_device(DEV_INT_UART | DEV_INT_INTERFACE_ONLY, "serial");
	register_device(root_dev);

	for (long unsigned i = 0; i < PORT_COUNT; i++) {
		if (!active_ports[i].present) continue;

		wallos_device_t* dev = create_device(DEV_INT_PORT_IO | DEV_INT_UART | DEV_INT_ALREADY_BOUND, active_ports[i].port_name);
		if (!dev) {
			printf_serial("[SERIAL] Failed to allocate device for %s\r\n", active_ports[i].port_name);
			continue;
		}

		dev->location.mmio.base_address = active_ports[i].base;
		dev->parent = root_dev;

		if (root_dev) {
			dev->next_sibling = root_dev->first_child;
			root_dev->first_child = dev;
		}
		register_device(dev);
	}
}

// ---------------------------------------------------------------------------
// Transmit helpers
// ---------------------------------------------------------------------------

int is_transmit_empty(uint16_t base_port) {
	return inb(REG_LSR(base_port)) & 0x20;
}

void write_serial_port(uint16_t base_port, char a) {
	while (is_transmit_empty(base_port) == 0);
	outb(REG_DATA(base_port), a);
}

void write_string_serial_port(uint16_t base_port, const char* str) {
	for (size_t i = 0; str[i] != '\0'; i++) {
		write_serial_port(base_port, str[i]);
	}
}

// Mirror output to all active ports.
void write_serial_mirrored(char a) {
	for (long unsigned i = 0; i < PORT_COUNT; i++) {
		if (!active_ports[i].present) continue;
		write_serial_port(active_ports[i].base, a);
	}
}

void write_string_serial_mirrored(const char* str) {
	for (size_t i = 0; str[i] != '\0'; i++) {
		write_serial_mirrored(str[i]);
	}
}

// Convenience wrappers that mirror to all active ports.
void write_serial(char a) {
	write_serial_mirrored(a);
}

void write_string_serial(char* str) {
	write_string_serial_mirrored(str);
}


wallos_key_t ascii_to_wallos_key(uint8_t c, uint32_t* modifiers) {
	*modifiers = WALLOS_MOD_NONE;

	// Conventional single-byte controls that have their own dedicated key rather than
	// being reported as "Ctrl+<letter>", even though some of them technically fall
	// inside the C0 Ctrl+A..Z range below.
	switch (c) {
		case 0x08: return WALLOS_KEY_BACKSPACE;      // Ctrl+H - most terminals send this for Backspace
		case 0x09: return WALLOS_KEY_TAB;             // Ctrl+I
		case 0x0A:
		case 0x0D: return WALLOS_KEY_ENTER; // Ctrl+J / Ctrl+M (LF / CR)
		default:   break;
	}

	// Remaining C0 control range - report as the base letter with the ctrl modifier set,
	// so callers doing Ctrl+C-style shortcuts can check modifiers instead of hardcoding
	// raw byte values.
	if (c >= 0x01 && c <= 0x1A) {
		*modifiers |= WALLOS_MOD_CTRL;
		return (wallos_key_t) (WALLOS_KEY_A + (c - 0x01));
	}

	if (c >= 'a' && c <= 'z') return (wallos_key_t) (WALLOS_KEY_A + (c - 'a'));
	if (c >= 'A' && c <= 'Z') {
		*modifiers |= WALLOS_MOD_SHIFT;
		return (wallos_key_t) (WALLOS_KEY_A + (c - 'A'));
	}

	switch (c) {
		case '0': return WALLOS_KEY_NUM0;
		case ')': *modifiers |= WALLOS_MOD_SHIFT; return WALLOS_KEY_NUM0;
		case '1': return WALLOS_KEY_NUM1;
		case '!': *modifiers |= WALLOS_MOD_SHIFT; return WALLOS_KEY_NUM1;
		case '2': return WALLOS_KEY_NUM2;
		case '@': *modifiers |= WALLOS_MOD_SHIFT; return WALLOS_KEY_NUM2;
		case '3': return WALLOS_KEY_NUM3;
		case '#': *modifiers |= WALLOS_MOD_SHIFT; return WALLOS_KEY_NUM3;
		case '4': return WALLOS_KEY_NUM4;
		case '$': *modifiers |= WALLOS_MOD_SHIFT; return WALLOS_KEY_NUM4;
		case '5': return WALLOS_KEY_NUM5;
		case '%': *modifiers |= WALLOS_MOD_SHIFT; return WALLOS_KEY_NUM5;
		case '6': return WALLOS_KEY_NUM6;
		case '^': *modifiers |= WALLOS_MOD_SHIFT; return WALLOS_KEY_NUM6;
		case '7': return WALLOS_KEY_NUM7;
		case '&': *modifiers |= WALLOS_MOD_SHIFT; return WALLOS_KEY_NUM7;
		case '8': return WALLOS_KEY_NUM8;
		case '*': *modifiers |= WALLOS_MOD_SHIFT; return WALLOS_KEY_NUM8;
		case '9': return WALLOS_KEY_NUM9;
		case '(': *modifiers |= WALLOS_MOD_SHIFT; return WALLOS_KEY_NUM9;

		case '-':  return WALLOS_KEY_MINUS;
		case '_':  *modifiers |= WALLOS_MOD_SHIFT; return WALLOS_KEY_MINUS;
		case '=':  return WALLOS_KEY_EQUALS;
		case '+':  *modifiers |= WALLOS_MOD_SHIFT; return WALLOS_KEY_EQUALS;
		case '[':  return WALLOS_KEY_LEFTBRACKET;
		case '{':  *modifiers |= WALLOS_MOD_SHIFT; return WALLOS_KEY_LEFTBRACKET;
		case ']':  return WALLOS_KEY_RIGHTBRACKET;
		case '}':  *modifiers |= WALLOS_MOD_SHIFT; return WALLOS_KEY_RIGHTBRACKET;
		case '\\': return WALLOS_KEY_BACKSLASH;
		case '|':  *modifiers |= WALLOS_MOD_SHIFT; return WALLOS_KEY_BACKSLASH;
		case ';':  return WALLOS_KEY_SEMICOLON;
		case ':':  *modifiers |= WALLOS_MOD_SHIFT; return WALLOS_KEY_SEMICOLON;
		case '\'': return WALLOS_KEY_APOSTROPHE;
		case '"':  *modifiers |= WALLOS_MOD_SHIFT; return WALLOS_KEY_APOSTROPHE;
		case '`':  return WALLOS_KEY_TILDE;
		case '~':  *modifiers |= WALLOS_MOD_SHIFT; return WALLOS_KEY_TILDE;
		case ',':  return WALLOS_KEY_COMMA;
		case '<':  *modifiers |= WALLOS_MOD_SHIFT; return WALLOS_KEY_COMMA;
		case '.':  return WALLOS_KEY_PERIOD;
		case '>':  *modifiers |= WALLOS_MOD_SHIFT; return WALLOS_KEY_PERIOD;
		case '/':  return WALLOS_KEY_SLASH;
		case '?':  *modifiers |= WALLOS_MOD_SHIFT; return WALLOS_KEY_SLASH;

		case ' ':  return WALLOS_KEY_SPACE;
		case 0x7F: return WALLOS_KEY_BACKSPACE; // DEL - some terminals send this instead of 0x08

		default: return WALLOS_KEY_COULDNT_MAP;
	}
}

/* ANSI/VT100 CSI ("ESC [ ...") escape sequence parsing state, advanced one byte at a time as bytes arrive from the UART.
 * Limited from full set.
 * This only handles the single-letter-final forms (arrows, Home, End) and the single-digit tilde-terminated forms (Insert/Delete/PageUp/PageDown/alt Home-End).
 */
typedef enum {
	SERIAL_ESC_NONE,     // not currently mid-sequence
	SERIAL_ESC_GOT_ESC,  // saw 0x1B, waiting to see if '[' follows
	SERIAL_ESC_GOT_CSI,  // saw ESC [, waiting for an optional digit then a final byte
} serial_esc_state_t;

static serial_esc_state_t esc_state = SERIAL_ESC_NONE;
static char esc_param = '\0'; // single accumulated digit for tilde-terminated sequences, if any
static bool cr_seen = false;  // collapses a \r\n pair into a single Enter event

static wallos_key_t csi_final_to_wallos_key(char final, char param) {
	if (param == '\0') {
		switch (final) {
			case 'A': return WALLOS_KEY_UP;
			case 'B': return WALLOS_KEY_DOWN;
			case 'C': return WALLOS_KEY_RIGHT;
			case 'D': return WALLOS_KEY_LEFT;
			case 'H': return WALLOS_KEY_HOME;
			case 'F': return WALLOS_KEY_END;
			default:  return WALLOS_KEY_COULDNT_MAP;
		}
	}

	if (final == '~') {
		switch (param) {
			case '1': return WALLOS_KEY_HOME;
			case '2': return WALLOS_KEY_INSERT;
			case '3': return WALLOS_KEY_DELETE;
			case '4': return WALLOS_KEY_END;
			case '5': return WALLOS_KEY_PAGEUP;
			case '6': return WALLOS_KEY_PAGEDOWN;
			default:  return WALLOS_KEY_COULDNT_MAP;
		}
	}

	return WALLOS_KEY_COULDNT_MAP;
}

#include <system/timer.h>

static void push_serial_key_event(wallos_key_t key, uint32_t modifiers) {
	if (key == WALLOS_KEY_INVALID) {
		return;
	}

	wallos_input_event_t event = {};
	event.timestamp_ms = timer_uptime_ms();
	event.device_id = SERIAL_KEYBOARD_DEVICE_ID;
	event.type = WALLOS_INPUT_DEVICE_KEYBOARD;
	event.data.keyboard.key = key;
	event.data.keyboard.state = WALLOS_INPUT_STATE_PRESSED; // serial has no separate release/repeat signal
	event.data.keyboard.modifiers = modifiers;

	input_push_event(&event);
}

static void process_serial_byte(char c) {
	switch (esc_state) {
		case SERIAL_ESC_NONE: {
			if ((uint8_t) c == 0x1B) {
				esc_state = SERIAL_ESC_GOT_ESC;
				cr_seen = false;
				return; // don't emit anything yet, wait to see what follows
			}

			// Some terminals will send \r\n rather than just \r or \n.
			// Not a huge deal, but we still want those to be a single press event
			if (c == '\n' && cr_seen) {
				cr_seen = false;
				return;
			}
			cr_seen = (c == '\r');

			uint32_t mods;
			wallos_key_t key = ascii_to_wallos_key((uint8_t) c, &mods);
			push_serial_key_event(key, mods);
			return;
		}

		case SERIAL_ESC_GOT_ESC: {
			if (c == '[') {
				esc_state = SERIAL_ESC_GOT_CSI;
				esc_param = '\0';
				return;
			}

			// Not actually a CSI sequence, was an actual esc press
			// Emit it, then reprocess this byte from scratch since it was never part of a sequence to begin with.
			esc_state = SERIAL_ESC_NONE;
			push_serial_key_event(WALLOS_KEY_ESCAPE, WALLOS_MOD_NONE);
			process_serial_byte(c);
			return;
		}

		case SERIAL_ESC_GOT_CSI: {
			if (c >= '0' && c <= '9' && esc_param == '\0') {
				esc_param = c; // we only support a single parameter digit
				return;
			}

			// Any other byte here is the sequence's final byte
			wallos_key_t key = csi_final_to_wallos_key(c, esc_param);
			esc_state = SERIAL_ESC_NONE;
			esc_param = '\0';
			push_serial_key_event(key, WALLOS_MOD_NONE);
			return;
		}
	}
}

#include <wallos_attributes.h>
// ---------------------------------------------------------------------------
// IRQ 4 handler (COM1)
// ---------------------------------------------------------------------------
WALLOS_INTERRUPT_HANDLER void serial_irq_handler(struct interrupt_regs* frame) {
	(void) frame;
	uint16_t port = COM1;

	// Drain the FIFO completely before returning.
	while (inb(REG_LSR(port)) & 0x01) {
		char c = inb(REG_DATA(port));

		write_serial_port(port, c); // echo input
		if (c == 0x7F) {
			// send backspace to the terminal
			write_serial_port(port, '\b'); // move cursor back
			write_serial_port(port, ' '); // overwrite the character
			write_serial_port(port, '\b'); // re-move cursor back
		}
		if (c == '\r') write_serial_port(port, '\n'); // we need the \n

		process_serial_byte(c);
	}

	// Send EOI to the Master PIC.
	// outb(0x20, 0x20);
	interrupt_eoi(4);
}

#include <arch.h>

// ---------------------------------------------------------------------------
// Interrupt setup
//
// Call init_all_serial() (or at minimum init_serial(COM1)) before this.
// This function solely wires up the IDT entry and enables the UART interrupt;
// it does not re-initialise baud rate, FIFO, or loopback settings.
// ---------------------------------------------------------------------------
void setup_serial_interrupts() {
	if (active_ports[0].present != true) return;

	cpu_disable_interrupts();
	// IRQ 4 -> IDT vector 0x24 (PIC master offset 0x20 + IRQ 4)
	add_interrupt_handler(0x24, (void*) serial_irq_handler, 0, 0x8E);
	irq_enable(4);
	cpu_enable_interrupts();

	// Drain any stale bytes sitting in the FIFO before enabling the interrupt,
	// otherwise the first IRQ may deliver garbage to the ring buffer.
	while (inb(REG_LSR(COM1)) & 0x01) {
		(void) inb(REG_DATA(COM1));
	}

	// Enable "Received Data Available" interrupt in the UART.
	outb(REG_IER(COM1), 0x01);
	io_wait();

	// Set OUT2 in MCR — this gates the UART's IRQ line to the PIC.
	// Without it the PIC will never see the interrupt on real hardware or QEMU.
	uint8_t mcr = inb(REG_MCR(COM1));
	outb(REG_MCR(COM1), mcr | 0x08);
	io_wait();
}

// ------------------------------------------------------------------------------------------------
// ------------------------------------------------------------------------------------------------
// Serial CLI command
// ------------------------------------------------------------------------------------------------
// ------------------------------------------------------------------------------------------------
#include <terminal/terminal.h>

// Parses a hex address string. Returns false (after printing an error) if it's not valid.
static bool serial_parse_addr(const char* str, uint16_t* out) {
	char* end;
	uint16_t addr = (uint16_t) strtol(str, &end, 16);
	if (*end != '\0' || addr == 0) {
		printf("serial: invalid address\n");
		return false;
	}
	*out = addr;
	return true;
}

// ------------------------------------------------------------------------------------------------
// serial status
// ------------------------------------------------------------------------------------------------
static int cmd_serial_status(int argc, char** argv) {
	ws_context_t* ctx = ws_getCurrentContext();
	if (!ws_parse_args(ctx, argc, argv)) return 1;

	bool any = false;
	for (long unsigned i = 0; i < PORT_COUNT; i++) {
		if (!active_ports[i].present) continue;
		printf("  COM%lu @ 0x%X [active]\n", i + 1, active_ports[i].base);
		any = true;
	}
	if (!any) {
		printf("  No active serial ports detected.\n");
	}
	return 0;
}

// ------------------------------------------------------------------------------------------------
// serial init <addr>
// ------------------------------------------------------------------------------------------------
static const ws_command_argument_t serial_init_args[] = {
	{WS_ARG_TYPE_GENERIC, true, "addr", NULL, "Base I/O address of the port, in hex (e.g. 3F8)."},
};

static int cmd_serial_init(int argc, char** argv) {
	ws_context_t* ctx = ws_getCurrentContext();
	if (!ws_parse_args(ctx, argc, argv)) return 1;

	uint16_t addr;
	if (!serial_parse_addr(ws_get_generic(ctx, "addr"), &addr)) return 1;

	if (!detect_uart(addr)) {
		printf("serial: no UART detected at address\n");
		return 1;
	}

	if (init_serial(addr) != 0) {
		printf("serial: init failed (loopback test)\n");
		return 1;
	}

	for (long unsigned i = 0; i < PORT_COUNT; i++) {
		if (active_ports[i].base == addr) {
			active_ports[i].present = true;
			printf("serial: port re-initialised\n");
			return 0;
		}
	}
	for (long unsigned i = 0; i < PORT_COUNT; i++) {
		if (!active_ports[i].present) {
			active_ports[i].base = addr;
			active_ports[i].present = true;
			printf("serial: port initialised and registered\n");
			return 0;
		}
	}

	printf("serial: port initialised (tracking table full)\n");
	return 0;
}

// ------------------------------------------------------------------------------------------------
// serial send <addr|all> <msg>
// ------------------------------------------------------------------------------------------------
static const ws_command_argument_t serial_send_args[] = {
	{WS_ARG_TYPE_GENERIC, true, "target", NULL, "Port address in hex, or 'all' for every active port."},
	{WS_ARG_TYPE_GENERIC, true, "msg", NULL, "Message to send. Quote it if it contains spaces."},
};

static int cmd_serial_send(int argc, char** argv) {
	ws_context_t* ctx = ws_getCurrentContext();
	if (!ws_parse_args(ctx, argc, argv)) return 1;

	const char* target = ws_get_generic(ctx, "target");
	const char* msg = ws_get_generic(ctx, "msg");

	if (strcmp(target, "all") == 0) {
		for (long unsigned i = 0; i < PORT_COUNT; i++) {
			if (active_ports[i].present) {
				write_string_serial_port(active_ports[i].base, msg);
			}
		}
		return 0;
	}

	uint16_t addr;
	if (!serial_parse_addr(target, &addr)) return 1;

	for (long unsigned i = 0; i < PORT_COUNT; i++) {
		if (active_ports[i].present && active_ports[i].base == addr) {
			write_string_serial_port(addr, msg); // Hardware send
			return 0;
		}
	}

	printf("serial: port not active\n");
	return 1;
}

// ------------------------------------------------------------------------------------------------
// serial
// ------------------------------------------------------------------------------------------------
static const ws_command_t serial_subs[] = {
	{
		.command_name = "status",
		.description = "List active serial ports.",
		.main_func = cmd_serial_status,
	},
	{
		.command_name = "init",
		.description = "Initialise and register a port.",
		.main_func = cmd_serial_init,
		.arguments = serial_init_args,
		.arguments_count = sizeof(serial_init_args) / sizeof(serial_init_args[0]),
	},
	{
		.command_name = "send",
		.description = "Send a message to one or all ports.",
		.main_func = cmd_serial_send,
		.arguments = serial_send_args,
		.arguments_count = sizeof(serial_send_args) / sizeof(serial_send_args[0]),
	},
};

const ws_command_t serial_command = {
	.command_name = "serial",
	.subcommands = serial_subs,
	.subcommands_count = sizeof(serial_subs) / sizeof(serial_subs[0]),
};

// ------------------------------------------------------------------------------------------------
// ------------------------------------------------------------------------------------------------
// Everything below here is just a copy from print.c
// I could probably make print.c actually do this for me, since the only changed thing is where
// it outputs to. im too lazy rn.
// ------------------------------------------------------------------------------------------------
// ------------------------------------------------------------------------------------------------
#include <float.h>
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum {
	TYPE_REGULAR,
	TYPE_SHORT_SHORT,
	TYPE_SHORT,
	TYPE_LONG,
	TYPE_LONG_LONG,
	TYPE_INTMAX_T,
	TYPE_SIZE_T,
	TYPE_LONG_DOUBLE,
	TYPE_PTRDIFF
} printf_modifier;

typedef enum {
	BASE_DECIMAL = 10,
	BASE_HEX = 16,
	BASE_OCTAL = 8
} base_type;

int print_string_serial(char* str, size_t precision, bool precision_specified, size_t field_width, bool left_justify) {
	int amount = 0;
	size_t len = strlen(str);

	if (!left_justify) {
		if (field_width && len < field_width) {
			for (size_t i = 0; i < field_width - len; i++) {
				write_serial(' ');
			}
		}
	}

	if (!precision_specified) {
		while (*str != '\0') {
			write_serial(*str);
			str++;
			amount++;
		}
	} else {
		for (size_t i = 0; i < precision; i++) {
			if (*str == '\0') break;
			write_serial(*str);
			str++;
			amount++;
		}
	}

	if (left_justify && field_width && amount < (int) field_width) {
		for (size_t i = amount; i < field_width; i++) {
			write_serial(' ');
		}
	}

	return amount;
}

int print_wstring_serial(wchar_t* str, size_t precision, bool precision_specified) {
	int amount = 0;
	if (!precision_specified) {
		while (*str != '\0') {
			write_serial(*str);
			str++;
			amount++;
		}
	} else {
		for (size_t i = 0; i < precision; i++) {
			if (*str == '\0') break;
			write_serial(*str);
			str++;
			amount++;
		}
	}

	return amount;
}

size_t int_to_string_serial(intmax_t value, int base, char* buf, size_t buflen) {
	if (buflen == 0 || buflen == 1) return 0;
	if (base < 0 || base > 36) return 0;

	int negative = 0;
	size_t index = 0;

	char temp[24];

	if (value == 0) {
		buf[0] = '0';
		buf[1] = '\0';
		return 1;
	}

	bool int_min = value == INTMAX_MIN;

	// INTMAX_MIN is really annoying. It's hard to work with, so we're using a janky workaround.
	// We're going to take away 1, convert it like normal, then decrease the final result by 1.
	// This *should* work in all bases, but printf_serial only does base 10 for signed ints.
	if (int_min) {
		value += 1;
	}

	if (value < 0 && base == 10) {
		value = -value;
		negative = 1;
	}

	const char digits[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";

	while (value != 0 && index < (buflen - (1 + negative))) {
		temp[index] = digits[value % base];
		index++;
		value /= base;
	}

	// Correct the last digit on int min
	if (int_min) {
		if (index == 0 || temp[0] == digits[base - 1]) {
			return 0; // This should never happen, I just want to be sure.
		}
		temp[0] += 1;
	}

	if (negative) {
		if (index >= buflen) return 0; // This should never happen, I just want to be sure.
		temp[index] = '-';
		index++;
	}

	for (size_t j = 0; j < index; ++j) {
		buf[j] = temp[index - j - 1];
	}
	buf[index] = '\0';

	return index;
}

size_t uint_to_string_serial(uintmax_t value, int base, char* buf, size_t buflen, bool capital) {
	if (buflen == 0 || buflen == 1) return 0;
	if (base < 2 || base > 36) return 0;

	size_t index = 0;
	char temp[24];

	if (value == 0) {
		if (buflen < 2) return 0;
		buf[0] = '0';
		buf[1] = '\0';
		return 1;
	}

	const char* digits;

	if (!capital) {
		digits = "0123456789abcdefghijklmnopqrstuvwxyz";
	} else {
		digits = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
	}

	// Convert the number to the specified base
	while (value != 0 && index < (buflen - 1)) {
		temp[index++] = digits[value % base];
		value /= base;
	}

	// This should never happen. I still want to check.
	if (index >= buflen) return 0;

	// Reverse the string and copy it to the buffer
	for (size_t j = 0; j < index; ++j) {
		buf[j] = temp[index - j - 1];
	}
	buf[index] = '\0';

	return index;
}

void shift_right_serial(char* buf, size_t buflen) {
	for (size_t i = buflen - 1; i > 0; i--) {
		buf[i] = buf[i - 1];
	}
}

size_t print_signed_int_serial(intmax_t value, base_type base, size_t precision, size_t field_width, size_t padding, bool left_justified, bool prepend_space, bool prepend_sign) {
	size_t written = 0;

	if (precision > 19) precision = 19;
	if (padding > 19) padding = 19;
	if (field_width > 19) field_width = 19;

	// The max length of any possible value is 19 digits, with a signed 64 bit int. We add two to this, one for '\0' and one for sign.
	char buf[21];
	buf[0] = '\0';

	// "If both the converted value and the precision are 0 the conversion results in no characters."
	if (value == 0 && precision == 0) return 0;

	if (prepend_space && value > 0) {
		buf[0] = ' ';
		written++;
	}
	if (prepend_sign && value > 0) {
		buf[0] = '+';
		written++;
	}

	size_t length = 0;
	if ((prepend_space || prepend_sign) && value > 0) {
		length += int_to_string_serial(value, base, buf + 1, 20);
	} else {
		length += int_to_string_serial(value, base, buf, 21);
	}

	// We now have the value in buf. We need to worry about padding and stuff now.
	// We're going to do precision first.

	// This case, we add characters if field_width is greater than precision
	// If length is greater than precision, we dont care.
	if (length < precision) {
		for (size_t i = length; i < precision; i++) {
			shift_right_serial(buf, sizeof(buf));
			buf[0] = '0';
			length++;
		}
	}

	// Padding is zeros
	if (length < padding) {
		if (left_justified) {
			for (size_t i = length; i < padding; i++) {
				buf[i] = '0';
				length++;
			}
			buf[padding] = '\0';
		} else {
			for (size_t i = length; i < padding; i++) {
				shift_right_serial(buf, sizeof(buf));
				buf[0] = '0';
				length++;
			}
		}
	}

	written += print_string_serial(buf, 0, false, field_width, left_justified);

	return written;
}

size_t print_unsigned_int_serial(uintmax_t value, base_type base, size_t precision, size_t field_width, size_t padding, bool captial, bool alternate, bool left_justified) {
	size_t written = 0;

	if (precision > 19) precision = 19;
	if (padding > 19) padding = 19;
	if (field_width > 19) field_width = 19;

	// The max length of any possible value is 23 digits, with an unsigned 64 bit octal in alternate form.
	char buf[24];
	buf[0] = '\0';

	// "If both the converted value and the precision are 0 the conversion results in no characters."
	// Octals have a weird case, if they have 0 precision and 0 value, they still print 0.
	if (value == 0 && precision == 0 && base != BASE_OCTAL) return 0;

	size_t length = 0;

	if (alternate && base == BASE_HEX) {
		buf[0] = '0';
		if (captial) {
			buf[1] = 'X';
		} else {
			buf[1] = 'x';
		}
		written += 2;

		length += uint_to_string_serial(value, base, buf + 2, sizeof(buf) - 2, captial);
	} else if (alternate && base == BASE_OCTAL) {
		buf[0] = '0';
		written += 2;

		length += uint_to_string_serial(value, base, buf + 1, sizeof(buf) - 1, captial);
	} else {
		length += uint_to_string_serial(value, base, buf, sizeof(buf), captial);
	}

	// We now have the value in buf. We need to worry about padding and stuff now.
	// We're going to do precision first.

	// This case, we add characters if field_width is greater than precision
	// If length is greater than precision, we dont care.
	if (length < precision) {
		for (size_t i = length; i < precision; i++) {
			shift_right_serial(buf, sizeof(buf));
			buf[0] = '0';
			length++;
		}
	}

	// Padding is zeros
	if (length < padding) {
		if (left_justified) {
			for (size_t i = length; i < padding; i++) {
				buf[i] = '0';
				length++;
			}
			buf[padding] = '\0';
		} else {
			for (size_t i = length; i < padding; i++) {
				shift_right_serial(buf, sizeof(buf));
				buf[0] = '0';
				length++;
			}
		}
	}

	written += print_string_serial(buf, 0, false, field_width, left_justified);

	return written;
}

typedef enum {
	FLOAT_REGULAR,
	FLOAT_SCIENTIFIC,
	FLOAT_HEX
} float_type;

// Most of this code was taken from here:
// https://www.exploringbinary.com/quick-and-dirty-floating-point-to-decimal-conversion/
// I modified it to use "value" instead of fp, and added checks for NAN and INFINITY
// Most of the rest of it is the same.
// This printf_serial is really only for internal kernel (and serial) purposes, so I don't really care about floats.
// I wanted something small that would output something that was in the ballpark of a double's value.
#pragma GCC diagnostic ignored "-Wunused-parameter"
int print_float_serial(long double value, float_type base, size_t precision, size_t field_width, size_t padding, bool captial, bool alternate, bool left_justified) {
	char conversion[1076], intPart_reversed[311];
	int i, charCount = 0;
	double fp_int, fp_frac;

	// If it's bigger than max it's got to be infinity.
	if (value > DBL_MAX) {
		print_string_serial("inf", 0, false, field_width, left_justified);
		goto end;
	}

	// NAN does not equal NAN
	// This should in theory work (but might get optimized out)
	// I dont really care either way, I'm staying away from floats in the kernel.
	if (value != value) {
		print_string_serial("nan", 0, false, field_width, left_justified);
		goto end;
	}

	fp_frac = modf(value, &fp_int); // Separate integer/fractional parts

	while (fp_int > 0) { // Convert integer part, if any
		intPart_reversed[charCount++] = '0' + (int) fmod(fp_int, 10);
		fp_int = floor(fp_int / 10);
	}

	// Reverse the integer part, if any
	for (i = 0; i < charCount; i++) conversion[i] = intPart_reversed[charCount - i - 1];

	conversion[charCount++] = '.'; // Decimal point

	while (fp_frac > 0) { // Convert fractional part, if any
		fp_frac *= 10;
		fp_frac = modf(fp_frac, &fp_int);
		conversion[charCount++] = '0' + (int) fp_int;
	}

	conversion[charCount] = '\0'; // String terminator
	print_string_serial(conversion, 0, false, field_width, left_justified);

end:
	return charCount;
}

float_type calculate_float_shortest_serial(long double value) {

	return 0;
}

/* Writes the results to the output stream stdout. */
int printf_serial(const char* restrict format, ...) {
	va_list arg;
	int ret;
	va_start(arg, format);
	ret = vprintf_serial(format, arg);
	va_end(arg);
	return ret;
}

int vprintf_serial(const char* restrict format, va_list list) {
	if (active_ports[0].present == false) return 0;
	const char* current = format;
	size_t written = 0;

	// 22 digits is the max width of a 64 bit octal.
	char precision_buf[3];
	precision_buf[0] = '\0';
	size_t precision_buf_index = 0;
	size_t precision = 1;
	bool precision_specified = false;

	// same as precision, 22 digits is the max length
	char field_width_buf[3];
	field_width_buf[0] = '\0';
	size_t field_width_index = 0;
	size_t field_width = 0;

	// any padding over 22 digits is ignored.
	// The padding buf only holds the provided value of the padding in the string not the actual padding itself.
	char padding_buf[3];
	padding_buf[0] = '\0';
	size_t padding_index = 0;
	size_t padding = 0;

	// Random flags for formatting
	bool left_justified = false;
	bool prepend_sign = false;
	bool prepend_space = false;
	bool alternate_form = false;

	bool check_current = false;
	printf_modifier current_modifier = TYPE_REGULAR;

	while (*current != '\0') {
		if (*current == '%' || check_current) {
			if (check_current) {
				check_current = false;
			} else {
				current++;
			}

			if (*current == '\0') break;

			// This is a bit messy, especially with the "fallthrough" comments.
			// GCC tends to warn on fallthrough, but ignores it if you have the comment.
			switch (*current) {
				// ------------------------------------------------------------------------------------------------
				// Normal Integers
				// ------------------------------------------------------------------------------------------------
				// signed int
				case 'd': // fallthrough
				case 'i': {
					switch (current_modifier) {
						case TYPE_SHORT_SHORT: {
							written += print_signed_int_serial((intmax_t) va_arg(list, int), BASE_DECIMAL, precision, field_width, padding, left_justified, prepend_space, prepend_sign);
							break;
						}
						case TYPE_SHORT: {
							written += print_signed_int_serial((intmax_t) va_arg(list, int), BASE_DECIMAL, precision, field_width, padding, left_justified, prepend_space, prepend_sign);
							break;
						}
						case TYPE_LONG: {
							written += print_signed_int_serial((intmax_t) va_arg(list, long), BASE_DECIMAL, precision, field_width, padding, left_justified, prepend_space, prepend_sign);
							break;
						}
						case TYPE_LONG_LONG: {
							written += print_signed_int_serial((intmax_t) va_arg(list, long long), BASE_DECIMAL, precision, field_width, padding, left_justified, prepend_space, prepend_sign);
							break;
						}
						case TYPE_INTMAX_T: {
							written += print_signed_int_serial(va_arg(list, intmax_t), BASE_DECIMAL, precision, field_width, padding, left_justified, prepend_space, prepend_sign);
							break;
						}
							// I legit dont think I can even get a signed size_t to be platform independent.
							// I'm just going to pass it through as signed and see what happens.
						case TYPE_SIZE_T: {
							written += print_signed_int_serial((intmax_t) va_arg(list, size_t), BASE_DECIMAL, precision, field_width, padding, left_justified, prepend_space, prepend_sign);
							break;
						}
						case TYPE_PTRDIFF: {
							written += print_signed_int_serial((intmax_t) va_arg(list, ptrdiff_t), BASE_DECIMAL, precision, field_width, padding, left_justified, prepend_space, prepend_sign);
							break;
						}
							// We have Regular and Long Double here.
							// We just pretend long double doesn't exist.
						default: {
							written += print_signed_int_serial((intmax_t) va_arg(list, int), BASE_DECIMAL, precision, field_width, padding, left_justified, prepend_space, prepend_sign);
							break;
						}
					}
					break;
				}
				// All of these have the same unsigned base type.
				// We just change a few values to the pass to print_unsigned_int_serial
				case 'u': // fallthrough
				case 'o': // fallthrough
				case 'x': // fallthrough
				case 'X': {
					char c = *current;
					base_type base = BASE_DECIMAL;
					bool capital = false;

					if (c == 'X') {
						base = BASE_HEX;
						capital = true;
					} else if (c == 'x') {
						base = BASE_HEX;
					} else if (c == 'o') {
						base = BASE_OCTAL;
					}

					switch (current_modifier) {
						case TYPE_SHORT_SHORT: {
							written += print_unsigned_int_serial(va_arg(list, unsigned int), base, precision, field_width, padding, capital, alternate_form, left_justified);
							break;
						}
						case TYPE_SHORT: {
							written += print_unsigned_int_serial((uintmax_t) va_arg(list, unsigned int), base, precision, field_width, padding, capital, alternate_form, left_justified);
							break;
						}
						case TYPE_LONG: {
							written += print_unsigned_int_serial((uintmax_t) va_arg(list, unsigned long), base, precision, field_width, padding, capital, alternate_form, left_justified);
							break;
						}
						case TYPE_LONG_LONG: {
							written += print_unsigned_int_serial((uintmax_t) va_arg(list, unsigned long long), base, precision, field_width, padding, capital, alternate_form, left_justified);
							break;
						}
						case TYPE_INTMAX_T: {
							written += print_unsigned_int_serial(va_arg(list, uintmax_t), base, precision, field_width, padding, capital, alternate_form, left_justified);
							break;
						}
						// I legit dont think I can even get a signed size_t to be platform independent.
						// I'm just going to pass it through as signed and see what happens.
						case TYPE_SIZE_T: {
							written += print_unsigned_int_serial((uintmax_t) va_arg(list, size_t), base, precision, field_width, padding, capital, alternate_form, left_justified);
							break;
						}
						case TYPE_PTRDIFF: {
							written += print_unsigned_int_serial((uintmax_t) va_arg(list, ptrdiff_t), base, precision, field_width, padding, capital, alternate_form, left_justified);
							break;
						}
							// We have Regular and Long Double here.
							// We just pretend long double doesn't exist.
						default: {
							written += print_unsigned_int_serial((uintmax_t) va_arg(list, unsigned int), base, precision, field_width, padding, capital, alternate_form, left_justified);
							break;
						}
					}
					break;
				}
					// ------------------------------------------------------------------------------------------------
					// Floating point
					// ------------------------------------------------------------------------------------------------
					// These all fall through to the same one.
					// The implementations are all practically identical.
				case 'f': // fallthrough
				case 'F': // fallthrough
				case 'e': // fallthrough
				case 'E': // fallthrough
				case 'a': // fallthrough
				case 'A': // fallthrough
				case 'g': // fallthrough
				case 'G': {
					char c = *current;
					float_type type = FLOAT_REGULAR;
					bool capital = false;
					long double value;
					if (current_modifier == TYPE_LONG_DOUBLE) {
						value = va_arg(list, long double);
					} else {
						value = (long double) va_arg(list, double);
					}

					switch (c) {
						case 'F': {
							capital = true;
							break;
						}

						case 'e': capital = true; // fallthrough
						case 'E': {
							type = FLOAT_SCIENTIFIC;
							break;
						}

						case 'a': capital = true; // fallthrough
						case 'A': {
							type = FLOAT_HEX;
							break;
						}

						case 'g': capital = true; // fallthrough
						case 'G': {
							type = calculate_float_shortest_serial(value);
						}
						default: break;
					}

					// printf_serial("Value: %Lf", value);

					written += print_float_serial(value, type, precision, field_width, padding, capital, alternate_form, left_justified);

					break;
				}
					// ------------------------------------------------------------------------------------------------
					// Chars, Strings, Pointers, and Current Written
					// ------------------------------------------------------------------------------------------------
				case 'c': {
					if (current_modifier == TYPE_LONG) {
						wchar_t c = (wchar_t) va_arg(list, int);
						wchar_t str[] = {c, '\0'};
						written += print_wstring_serial(str, 0, false);
					} else {
						// The standard calls for us to take an int and convert to unsigned char
						write_serial((unsigned char) va_arg(list, int));
						written++;
					}
					break;
				}
				case 's': {
					// TODO: This is technically supposed to call wcrtomb
					// Im not doing that, probably ever.
					if (current_modifier == TYPE_LONG) {
						wchar_t* str = va_arg(list, wchar_t*);
						written += print_wstring_serial(str, precision, precision_specified);
					} else {
						// The standard calls for us to take an int and convert to unsigned char
						char* str = va_arg(list, char*);
						written += print_string_serial(str, precision, precision_specified, field_width, left_justified);
					}
					break;
				}
				case 'p': {
					// Can only be regular type. We're just going to ignore modifiers.
					// This is actually implementation defined.
					// We're going to write the hex for it.
					void* p = va_arg(list, void*);
					written += print_unsigned_int_serial((uintptr_t) p, BASE_HEX, 0, 0, 0, true, true, left_justified);
					break;
				}
#ifdef WALLOS_ENABLE_PRINTF_N
				// A lot of implementations disable this for "security" reasons *cough* *cough* windows.
				// I'm disabling it by default, but it's still supported and easy to enable.
				case 'n': {
					// This one a lil weird.
					// We write the current written amount (not including flags, field width, or precision) to the provided pointer.
					// The provided pointer is determined by the modifier
					switch (current_modifier) {
						case TYPE_SHORT_SHORT: {
							signed char* dest = va_arg(list, signed char*);
							*(dest) = (signed char) written;
							break;
						}
						case TYPE_SHORT: {
							short* dest = va_arg(list, short*);
							*(dest) = (short) written;
							break;
						}
						case TYPE_LONG: {
							long* dest = va_arg(list, long*);
							*(dest) = (long) written;
							break;
						}
						case TYPE_LONG_LONG: {
							long long* dest = va_arg(list, long long*);
							*(dest) = (long long) written;
							break;
						}
						case TYPE_INTMAX_T: {
							intmax_t* dest = va_arg(list, intmax_t*);
							*(dest) = (intmax_t) written;
							break;
						}
							// The standard calls for a signed size_t???
							// I dont think any system has a signed size_t
						case TYPE_SIZE_T: {
							size_t* dest = va_arg(list, size_t*);
							*(dest) = (size_t) written;
							break;
						}
						case TYPE_PTRDIFF: {
							ptrdiff_t* dest = va_arg(list, ptrdiff_t*);
							*(dest) = (ptrdiff_t) written;
							break;
						}
							// Type Regular is here, as is Long Double.
							// Long double should never be used for this and isn't part of the standard.
							// We're just going to assume it's an int for this case.
						default: {
							int* dest = va_arg(list, int*);
							*(dest) = (int) written;
							break;
						}
					}
					break;
				}
#endif // WALLOS_ENABLE_PRINTF_N
				// ------------------------------------------------------------------------------------------------
				// Flags
				// ------------------------------------------------------------------------------------------------
				// Justify Left
				case '-': {
					left_justified = true;
					current++;
					check_current = true;
					break;
				}
					// Signed Conventions
				case '+': {
					prepend_sign = true;
					current++;
					check_current = true;
					break;
				}
					// I legit didn't know space was a valid format character.
					// If no sign is going to be written, a space is inserted before the value
				case ' ': {
					prepend_space = true;
					current++;
					check_current = true;
					break;
				}
					// Alternate forms
				case '#': {
					alternate_form = true;
					current++;
					check_current = true;
					break;
				}
					// ------------------------------------------------------------------------------------------------
					// Width/Precision
					// ------------------------------------------------------------------------------------------------
					// Padding
				case '0': {
					current++;
					if (*current == '\0') break;

					bool invalid = false;

					// We ignore padding if left justified
					if (left_justified) invalid = true;

					while (*current == '-' || (*current >= '0' && *current <= '9')) {
						if (*current == '-') {
							padding = 0;
							invalid = true;
						}

						if (!invalid) {
							if (padding_index >= 2) {
								current++;
								continue;
							}
							padding_buf[padding_index] = *current;
							padding_buf[padding_index + 1] = '\0';
							padding_index++;
						}

						current++;
					}

					if (!invalid) {
						padding = (int) strtol(padding_buf, NULL, 10);
						memset(padding_buf, 0, 3);
						padding_index = 0;
					}

					check_current = true;
					break;
				}
					// I have no better way of doing this.
					// These are all field width. 0 is for padding, so that's why it's excluded.
				case '*': {
					field_width = va_arg(list, int);
					check_current = true;
					current++;
					break;
				}
				case '1': // fallthrough
				case '2': // fallthrough
				case '3': // fallthrough
				case '4': // fallthrough
				case '5': // fallthrough
				case '6': // fallthrough
				case '7': // fallthrough
				case '8': // fallthrough
				case '9': {
					while ((*current >= '0' && *current <= '9')) {
						// We just ignore anything outside the range.
						if (field_width_index >= 2) {
							current++;
							continue;
						}
						field_width_buf[field_width_index] = *current;
						field_width_buf[field_width_index + 1] = '\0';
						field_width_index++;
						current++;
					}

					field_width = (int) strtol(field_width_buf, NULL, 10);
					memset(field_width_buf, 0, 3);
					field_width_index = 0;

					check_current = true;
					break;
				}
					// Precision
				case '.': {
					current++;

					if (*current == '\0') break;

					// If not one of these, it's supposed to be taken as 0
					if (*current != '*' && *current != '-' && !(*current >= '0' && *current <= '9')) {
						precision = 0;
						precision_specified = true;
						current++;
						check_current = true;
						break;
					}

					bool param = false;
					if (*current == '*') {
						precision = va_arg(list, int);
						param = true;
					}

					bool negative = false;
					// The standard tells us to skip any negative precision.
					while (*current == '-' || (*current >= '0' && *current <= '9')) {
						if (*current == '-') {
							negative = true;
							precision = 0;
						}

						if (!negative) {
							if (precision_buf_index >= 2) {
								current++;
								continue;
							}
							precision_buf[precision_buf_index] = *current;
							precision_buf[precision_buf_index + 1] = '\0';
							precision_buf_index++;
						}
						current++;
					}

					if (!negative && !param) {
						precision = (int) strtol(precision_buf, NULL, 10);
						memset(precision_buf, 0, 3);
						precision_buf_index = 0;
					}

					precision_specified = true;
					check_current = true;
					break;
				}

					// ------------------------------------------------------------------------------------------------
					// Length
					// ------------------------------------------------------------------------------------------------
					// short
				case 'h': {
					current++;
					if (*current == '\0') break;

					if (*current == 'h') {
						current_modifier = TYPE_SHORT_SHORT;
						current++;
					} else {
						current_modifier = TYPE_SHORT;
					}

					check_current = true;
					break;
				}
					// long
				case 'l': {
					current++;
					if (*current == '\0') break;

					if (*current == 'l') {
						current_modifier = TYPE_LONG_LONG;
						current++;
					} else {
						current_modifier = TYPE_LONG;
					}

					check_current = true;
					break;
				}
					// intmax_t or uintmax_t
				case 'j': {
					current_modifier = TYPE_INTMAX_T;
					current++;
					check_current = true;
					break;
				}
					// size_t or ssize_t
				case 'z': {
					current_modifier = TYPE_SIZE_T;
					current++;
					check_current = true;
					break;
				}
					// ptrdiff_t
				case 't': {
					current_modifier = TYPE_PTRDIFF;
					current++;
					check_current = true;
					break;
				}
				case 'L': {
					current_modifier = TYPE_LONG_DOUBLE;
					current++;
					check_current = true;
					break;
				}
				default: {
					write_serial(*current);
					written++;
					break;
				}
			}
		} else {
			write_serial(*current);
			written++;
		}

		if (*current == '\0') break;
		if (!check_current) {
			current_modifier = TYPE_REGULAR;
			precision_specified = false;
			left_justified = false;
			alternate_form = false;
			prepend_space = false;
			prepend_sign = false;
			field_width = 0;
			precision = 1;
			padding = 0;
			current++;
		}
	}

	return (int) written;
}