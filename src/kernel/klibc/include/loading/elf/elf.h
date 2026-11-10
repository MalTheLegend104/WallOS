#ifndef WALL_LOADER_ELF_H
#define WALL_LOADER_ELF_H

#include <filesystem/vfs.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

	typedef enum {
		ELF_UNKNOWN,
		ELF_RELOCATABLE,
		ELF_EXECUTABLE,
		ELF_SHARED,
		ELF_CORE,
	} elf_type;

	typedef enum {
		ELF_ISA_NONE = 0x00,
		ELF_ISA_WE32100 = 0x01,
		ELF_ISA_SPARC = 0x02,
		ELF_ISA_X86 = 0x03,
		ELF_ISA_M68K = 0x04,
		ELF_ISA_M88K = 0x05,
		ELF_ISA_INTEL_MCU = 0x06,
		ELF_ISA_I860 = 0x07,
		ELF_ISA_MIPS = 0x08,
		ELF_ISA_S370 = 0x09,
		ELF_ISA_MIPS_RS3000_LE = 0x0A,
		ELF_ISA_PA_RISC = 0x0F,
		ELF_ISA_I960 = 0x13,
		ELF_ISA_POWERPC = 0x14,
		ELF_ISA_POWERPC64 = 0x15,
		ELF_ISA_S390 = 0x16,
		ELF_ISA_SPU = 0x17,
		ELF_ISA_NEC_V800 = 0x24,
		ELF_ISA_FR20 = 0x25,
		ELF_ISA_ARM32 = 0x28,
		ELF_ISA_ALPHA = 0x29,
		ELF_ISA_SUPER_H = 0x2A,
		ELF_ISA_SPARC_V9 = 0x2B,
		ELF_ISA_TRICORE = 0x2C,
		ELF_ISA_IA_64 = 0x32,
		ELF_ISA_MIPS_X = 0x33,
		ELF_ISA_COLDFIRE = 0x34,
		ELF_ISA_X86_64 = 0x3E,
		ELF_ISA_PDP10 = 0x40,
		ELF_ISA_PDP11 = 0x41,
		ELF_ISA_VAX = 0x4B,
		ELF_ISA_AVR = 0x53,
		ELF_ISA_TMS320C6000 = 0x8C,
		ELF_ISA_ELBRUS_E2K = 0xAF,
		ELF_ISA_AARCH64 = 0xB7,
		ELF_ISA_Z80 = 0xDC,
		ELF_ISA_RISC_V = 0xF3,
		ELF_ISA_BPF = 0xF7,
		ELF_ISA_WDC_65C816 = 0x101,
		ELF_ISA_LOONGARCH = 0x102,
		ELF_ISA_UNKNOWN = 0xFFFF
	} elf_instruction_set;


	typedef enum {
		ELF_ABI_SYSTEM_V = 0x00,
		ELF_ABI_HP_UX = 0x01,
		ELF_ABI_NETBSD = 0x02,
		ELF_ABI_LINUX = 0x03,
		ELF_ABI_GNU_HURD = 0x04,
		ELF_ABI_SOLARIS = 0x06,
		ELF_ABI_AIX = 0x07,
		ELF_ABI_IRIX = 0x08,
		ELF_ABI_FREEBSD = 0x09,
		ELF_ABI_TRU64 = 0x0A,
		ELF_ABI_NOVELL_MODESTO = 0x0B,
		ELF_ABI_OPENBSD = 0x0C,
		ELF_ABI_OPENVMS = 0x0D,
		ELF_ABI_NONSTOP_KERNEL = 0x0E,
		ELF_ABI_AROS = 0x0F,
		ELF_ABI_FENIXOS = 0x10,
		ELF_ABI_CLOUDABI = 0x11,
		ELF_ABI_OPENVOS = 0x12,
		ELF_ABI_UNKNOWN = 0xFF
	} elf_abi;

	typedef struct {
		uint8_t magic; // ELF magic number (should be 0x7F)
		char magic_string[4]; // should be "ELF", len = 4 for \0

		bool is_64_bit; //< Is this ELF 64 bit?
		bool is_le; //< Is this ELF little endian?

		uint8_t header_version;

		elf_abi abi;

		// bytes 8-15 are padding
		elf_type type;
		elf_instruction_set instruction_set;

		uint32_t elf_version;

		// This is only a uint32_t if is_64_bit = false
		uint64_t program_entry_offset;
		uint64_t program_header_offset;
		uint64_t section_header_offset;

		uint32_t flags;

		uint16_t header_size;
		uint16_t program_header_entry_size;
		uint16_t program_header_entry_count;

		uint16_t section_entry_size;
		uint16_t section_entry_count;

		uint16_t section_string_table_index;
	} elf_header;

	typedef enum {
		ELF_PT_NULL = 0x00000000,
		ELF_PT_LOAD = 0x00000001,
		ELF_PT_DYNAMIC = 0x00000002,
		ELF_PT_INTERP = 0x00000003,
		ELF_PT_NOTE = 0x00000004,
		ELF_PT_SHLIB = 0x00000005,
		ELF_PT_PHDR = 0x00000006,
		ELF_PT_TLS = 0x00000007,
		ELF_PT_LOOS = 0x60000000,
		ELF_PT_GNU_EH_FRAME = 0x6474E550,
		ELF_PT_GNU_STACK = 0x6474E551,
		ELF_PT_GNU_RELRO = 0x6474E552,
		ELF_PT_GNU_PROPERTY = 0x6474E553,
		ELF_PT_HIOS = 0x6FFFFFFF,
		ELF_PT_LOPROC = 0x70000000,
		ELF_PT_ARM_EXIDX = 0x70000001,
		ELF_PT_HIPROC = 0x7FFFFFFF,
		ELF_PT_UNKNOWN = 0xFFFFFFFF
	} elf_program_header_type;

	typedef enum {
		ELF_PF_NONE = 0x0,
		ELF_PF_X = 0x1,
		ELF_PF_W = 0x2,
		ELF_PF_WX = 0x3,
		ELF_PF_R = 0x4,
		ELF_PF_RX = 0x5,
		ELF_PF_RW = 0x6,
		ELF_PF_RWX = 0x7
	} elf_program_flags;

	typedef struct {
		elf_program_header_type type;
		uint32_t type_raw;
		elf_program_flags flags;
		uint32_t flags_raw;
		uint64_t offset;
		uint64_t virtual_address;
		uint64_t physical_address;
		uint64_t file_size;
		uint64_t memory_size;
		uint64_t alignment;
	} elf_program_header;

	typedef enum {
		ELF_SHT_NULL = 0x00000000,
		ELF_SHT_PROGBITS = 0x00000001,
		ELF_SHT_SYMTAB = 0x00000002,
		ELF_SHT_STRTAB = 0x00000003,
		ELF_SHT_RELA = 0x00000004,
		ELF_SHT_HASH = 0x00000005,
		ELF_SHT_DYNAMIC = 0x00000006,
		ELF_SHT_NOTE = 0x00000007,
		ELF_SHT_NOBITS = 0x00000008,
		ELF_SHT_REL = 0x00000009,
		ELF_SHT_SHLIB = 0x0000000A,
		ELF_SHT_DYNSYM = 0x0000000B,
		ELF_SHT_INIT_ARRAY = 0x0000000E,
		ELF_SHT_FINI_ARRAY = 0x0000000F,
		ELF_SHT_PREINIT_ARRAY = 0x00000010,
		ELF_SHT_GROUP = 0x00000011,
		ELF_SHT_SYMTAB_SHNDX = 0x00000012,
		ELF_SHT_RELR = 0x00000013,
		ELF_SHT_LOOS = 0x60000000,
		ELF_SHT_GNU_ATTRIBUTES = 0x6FFFFFF5,
		ELF_SHT_GNU_HASH = 0x6FFFFFF6,
		ELF_SHT_GNU_LIBLIST = 0x6FFFFFF7,
		ELF_SHT_CHECKSUM = 0x6FFFFFF8,
		ELF_SHT_GNU_VERDEF = 0x6FFFFFFD,
		ELF_SHT_GNU_VERNEED = 0x6FFFFFFE,
		ELF_SHT_GNU_VERSYM = 0x6FFFFFFF,
		ELF_SHT_LOPROC = 0x70000000,
		ELF_SHT_HIPROC = 0x7FFFFFFF,
		ELF_SHT_UNKNOWN = 0xFFFFFFFF
	} elf_section_header_type;

#define ELF_SHF_STRING_MAX 20

	// This enum cant follow the others, as some flags are above the value that can fit in a normal enum
	typedef enum {
		ELF_SHF_NONE = 0,
		ELF_SHF_WRITE = 1 << 0,
		ELF_SHF_ALLOC = 1 << 1,
		ELF_SHF_EXECINSTR = 1 << 2,
		ELF_SHF_MERGE = 1 << 3,
		ELF_SHF_STRINGS = 1 << 4,
		ELF_SHF_INFO_LINK = 1 << 5,
		ELF_SHF_LINK_ORDER = 1 << 6,
		ELF_SHF_OS_NONCONFORMING = 1 << 7,
		ELF_SHF_GROUP = 1 << 8,
		ELF_SHF_TLS = 1 << 9,
		ELF_SHF_COMPRESSED = 1 << 10,
		ELF_SHF_GNU_RETAIN = 1 << 11,
		ELF_SHF_EXCLUDE = 1 << 12,
		ELF_SHF_OS_SPECIFIC = 1 << 13, /* other bits in 0x0FF00000 */
		ELF_SHF_PROC_SPECIFIC = 1 << 14, /* other bits in 0xF0000000 */
		ELF_SHF_UNKNOWN = 1 << 15 /* any other set bit */
	} elf_section_flags;

/* Raw on-disk bit values, only used by from_value */
#define ELF_RAW_SHF_WRITE            0x1ULL
#define ELF_RAW_SHF_ALLOC            0x2ULL
#define ELF_RAW_SHF_EXECINSTR        0x4ULL
#define ELF_RAW_SHF_MERGE            0x10ULL
#define ELF_RAW_SHF_STRINGS          0x20ULL
#define ELF_RAW_SHF_INFO_LINK        0x40ULL
#define ELF_RAW_SHF_LINK_ORDER       0x80ULL
#define ELF_RAW_SHF_OS_NONCONFORMING 0x100ULL
#define ELF_RAW_SHF_GROUP            0x200ULL
#define ELF_RAW_SHF_TLS              0x400ULL
#define ELF_RAW_SHF_COMPRESSED       0x800ULL
#define ELF_RAW_SHF_GNU_RETAIN       0x200000ULL
#define ELF_RAW_SHF_EXCLUDE          0x80000000ULL
#define ELF_RAW_SHF_MASKOS           0x0FF00000ULL
#define ELF_RAW_SHF_MASKPROC         0xF0000000ULL

	typedef struct {
		uint32_t name_offset;
		const char* name; // points into elf_file_t.section_names, may be NULL
		elf_section_header_type type;
		uint32_t type_raw;
		elf_section_flags flags;
		uint64_t flags_raw;
		uint64_t address;
		uint64_t offset;
		uint64_t size;
		uint32_t link;
		uint32_t info;
		uint64_t alignment;
		uint64_t entry_size;
	} elf_section_header;

	typedef struct {
		elf_header header;
		elf_program_header* program_headers;
		uint16_t program_header_count;

		elf_section_header* section_headers;
		uint16_t section_header_count;

		char* section_names; // owned copy of the section string table
		size_t section_names_size;
	} elf_file_t;

	bool elf_read_header(uint8_t* buf, size_t len, elf_header* header);
	bool elf_read_file(uint8_t* buf, size_t len, elf_file_t* file);
	bool elf_read_file_vfs(VFS_FD fd, uint64_t file_size, elf_file_t* file);

	void print_elf_header(const elf_header* header);
	void print_elf_file(const elf_file_t* file);

	void elf_free_file(elf_file_t* file);

#define ELF_PRINT_HEADER   (1u << 0)
#define ELF_PRINT_PROGRAM  (1u << 1)
#define ELF_PRINT_SECTIONS (1u << 2)
#define ELF_PRINT_COMPACT  (1u << 3)
#define ELF_PRINT_ALL      (ELF_PRINT_HEADER | ELF_PRINT_PROGRAM | ELF_PRINT_SECTIONS)

	void print_elf_header_compact(const elf_header* header);
	void print_elf_program_headers_compact(const elf_file_t* file);
	void print_elf_section_headers_compact(const elf_file_t* file);
	void print_elf_file_ex(const elf_file_t* file, uint32_t flags);

	static inline const char* elf_isa_to_string(const elf_instruction_set isa) {
		switch (isa) {
			case ELF_ISA_NONE:           return "None";
			case ELF_ISA_WE32100:        return "AT&T WE 32100";
			case ELF_ISA_SPARC:          return "SPARC";
			case ELF_ISA_X86:            return "x86";
			case ELF_ISA_M68K:           return "Motorola 68000 (M68k)";
			case ELF_ISA_M88K:           return "Motorola 88000 (M88k)";
			case ELF_ISA_INTEL_MCU:      return "Intel MCU";
			case ELF_ISA_I860:           return "Intel 80860";
			case ELF_ISA_MIPS:           return "MIPS";
			case ELF_ISA_S370:           return "IBM System/370";
			case ELF_ISA_MIPS_RS3000_LE: return "MIPS RS3000 Little-endian";
			case ELF_ISA_PA_RISC:        return "HP PA-RISC";
			case ELF_ISA_I960:           return "Intel 80960";
			case ELF_ISA_POWERPC:        return "PowerPC";
			case ELF_ISA_POWERPC64:      return "PowerPC (64-bit)";
			case ELF_ISA_S390:           return "S390/S390x";
			case ELF_ISA_SPU:            return "IBM SPU/SPC";
			case ELF_ISA_NEC_V800:       return "NEC V800";
			case ELF_ISA_FR20:           return "Fujitsu FR20";
			case ELF_ISA_ARM32:          return "ARM32";
			case ELF_ISA_ALPHA:          return "DEC Alpha";
			case ELF_ISA_SUPER_H:        return "SuperH";
			case ELF_ISA_SPARC_V9:       return "SPARC V9";
			case ELF_ISA_TRICORE:        return "Siemens TriCore";
			case ELF_ISA_IA_64:          return "IA-64";
			case ELF_ISA_MIPS_X:         return "Stanford MIPS-X";
			case ELF_ISA_COLDFIRE:       return "Motorola ColdFire";
			case ELF_ISA_X86_64:         return "x86-64";
			case ELF_ISA_PDP10:          return "DEC PDP-10";
			case ELF_ISA_PDP11:          return "DEC PDP-11";
			case ELF_ISA_VAX:            return "DEC VAX";
			case ELF_ISA_AVR:            return "Atmel AVR";
			case ELF_ISA_TMS320C6000:    return "TMS320C6000 Family";
			case ELF_ISA_ELBRUS_E2K:     return "MCST Elbrus e2k";
			case ELF_ISA_AARCH64:        return "AArch64";
			case ELF_ISA_Z80:            return "Zilog Z80";
			case ELF_ISA_RISC_V:         return "RISC-V";
			case ELF_ISA_BPF:            return "Berkeley Packet Filter";
			case ELF_ISA_WDC_65C816:     return "WDC 65C816";
			case ELF_ISA_LOONGARCH:      return "LoongArch";
			default:                     return "Unknown";
		}
	}

	static inline const char* elf_type_to_string(const elf_type type) {
		switch (type) {
			case ELF_RELOCATABLE: return "Relocatable (ET_REL)";
			case ELF_EXECUTABLE:  return "Executable (ET_EXEC)";
			case ELF_SHARED:      return "Shared Object (ET_DYN)";
			case ELF_CORE:        return "Core Dump (ET_CORE)";
			default:              return "Unknown";
		}
	}

	static inline const char* elf_abi_to_string(const elf_abi abi) {
		switch (abi) {
			case ELF_ABI_SYSTEM_V:       return "System V";
			case ELF_ABI_HP_UX:          return "HP-UX";
			case ELF_ABI_NETBSD:         return "NetBSD";
			case ELF_ABI_LINUX:          return "Linux";
			case ELF_ABI_GNU_HURD:       return "GNU Hurd";
			case ELF_ABI_SOLARIS:        return "Solaris";
			case ELF_ABI_AIX:            return "AIX (Monterey)";
			case ELF_ABI_IRIX:           return "IRIX";
			case ELF_ABI_FREEBSD:        return "FreeBSD";
			case ELF_ABI_TRU64:          return "Tru64";
			case ELF_ABI_NOVELL_MODESTO: return "Novell Modesto";
			case ELF_ABI_OPENBSD:        return "OpenBSD";
			case ELF_ABI_OPENVMS:        return "OpenVMS";
			case ELF_ABI_NONSTOP_KERNEL: return "NonStop Kernel";
			case ELF_ABI_AROS:           return "AROS";
			case ELF_ABI_FENIXOS:        return "FenixOS";
			case ELF_ABI_CLOUDABI:       return "NuXi CloudABI";
			case ELF_ABI_OPENVOS:        return "Stratus Technologies OpenVOS";
			default:                     return "Unknown";
		}
	}

	static inline const char* elf_pt_to_string(const elf_program_header_type type) {
		switch (type) {
			case ELF_PT_NULL:         return "NULL";
			case ELF_PT_LOAD:         return "LOAD";
			case ELF_PT_DYNAMIC:      return "DYNAMIC";
			case ELF_PT_INTERP:       return "INTERP";
			case ELF_PT_NOTE:         return "NOTE";
			case ELF_PT_SHLIB:        return "SHLIB";
			case ELF_PT_PHDR:         return "PHDR";
			case ELF_PT_TLS:          return "TLS";
			case ELF_PT_LOOS:         return "LOOS";
			case ELF_PT_GNU_EH_FRAME: return "GNU_EH_FRAME";
			case ELF_PT_GNU_STACK:    return "GNU_STACK";
			case ELF_PT_GNU_RELRO:    return "GNU_RELRO";
			case ELF_PT_GNU_PROPERTY: return "GNU_PROPERTY";
			case ELF_PT_HIOS:         return "HIOS";
			case ELF_PT_LOPROC:       return "LOPROC";
			case ELF_PT_ARM_EXIDX:    return "EXIDX";
			case ELF_PT_HIPROC:       return "HIPROC";
			case ELF_PT_UNKNOWN:      return "Unknown";
			default:                  return "Unknown";
		}
	}

	static inline const char* elf_pf_to_string(const elf_program_flags flags) {
		switch (flags) {
			case ELF_PF_NONE: return "---";
			case ELF_PF_X:    return "--X";
			case ELF_PF_W:    return "-W-";
			case ELF_PF_WX:   return "-WX";
			case ELF_PF_R:    return "R--";
			case ELF_PF_RX:   return "R-X";
			case ELF_PF_RW:   return "RW-";
			case ELF_PF_RWX:  return "RWX";
			default:          return "---";
		}
	}

	static inline const char* elf_sht_to_string(const elf_section_header_type type) {
		switch (type) {
			case ELF_SHT_NULL:           return "NULL";
			case ELF_SHT_PROGBITS:       return "PROGBITS";
			case ELF_SHT_SYMTAB:         return "SYMTAB";
			case ELF_SHT_STRTAB:         return "STRTAB";
			case ELF_SHT_RELA:           return "RELA";
			case ELF_SHT_HASH:           return "HASH";
			case ELF_SHT_DYNAMIC:        return "DYNAMIC";
			case ELF_SHT_NOTE:           return "NOTE";
			case ELF_SHT_NOBITS:         return "NOBITS";
			case ELF_SHT_REL:            return "REL";
			case ELF_SHT_SHLIB:          return "SHLIB";
			case ELF_SHT_DYNSYM:         return "DYNSYM";
			case ELF_SHT_INIT_ARRAY:     return "INIT_ARRAY";
			case ELF_SHT_FINI_ARRAY:     return "FINI_ARRAY";
			case ELF_SHT_PREINIT_ARRAY:  return "PREINIT_ARRAY";
			case ELF_SHT_GROUP:          return "GROUP";
			case ELF_SHT_SYMTAB_SHNDX:   return "SYMTAB_SHNDX";
			case ELF_SHT_RELR:           return "RELR";
			case ELF_SHT_LOOS:           return "LOOS";
			case ELF_SHT_GNU_ATTRIBUTES: return "GNU_ATTRIBUTES";
			case ELF_SHT_GNU_HASH:       return "GNU_HASH";
			case ELF_SHT_GNU_LIBLIST:    return "GNU_LIBLIST";
			case ELF_SHT_CHECKSUM:       return "CHECKSUM";
			case ELF_SHT_GNU_VERDEF:     return "VERDEF";
			case ELF_SHT_GNU_VERNEED:    return "VERNEED";
			case ELF_SHT_GNU_VERSYM:     return "VERSYM";
			case ELF_SHT_LOPROC:         return "LOPROC";
			case ELF_SHT_HIPROC:         return "HIPROC";
			case ELF_SHT_UNKNOWN:        return "Unknown";
			default:                     return "Unknown";
		}
	}

	static inline const char* elf_shf_flag_name(const elf_section_flags flag) {
		switch (flag) {
			case ELF_SHF_NONE:             return "NONE";
			case ELF_SHF_WRITE:            return "WRITE";
			case ELF_SHF_ALLOC:            return "ALLOC";
			case ELF_SHF_EXECINSTR:        return "EXECINSTR";
			case ELF_SHF_MERGE:            return "MERGE";
			case ELF_SHF_STRINGS:          return "STRINGS";
			case ELF_SHF_INFO_LINK:        return "INFO_LINK";
			case ELF_SHF_LINK_ORDER:       return "LINK_ORDER";
			case ELF_SHF_OS_NONCONFORMING: return "OS_NONCONFORMING";
			case ELF_SHF_GROUP:            return "GROUP";
			case ELF_SHF_TLS:              return "TLS";
			case ELF_SHF_COMPRESSED:       return "COMPRESSED";
			case ELF_SHF_GNU_RETAIN:       return "GNU_RETAIN";
			case ELF_SHF_EXCLUDE:          return "EXCLUDE";
			case ELF_SHF_OS_SPECIFIC:      return "OS_SPECIFIC";
			case ELF_SHF_PROC_SPECIFIC:    return "PROC_SPECIFIC";
			case ELF_SHF_UNKNOWN:          return "Unknown";
			default:                       return "Unknown";
		}
	}

	static inline void elf_shf_to_string(const elf_section_flags flags, char* out, const size_t out_size) {
		static const struct {
			elf_section_flags flag;
			char letter;
		} table[] = {
			{ELF_SHF_WRITE, 'W'},
			{ELF_SHF_ALLOC, 'A'},
			{ELF_SHF_EXECINSTR, 'X'},
			{ELF_SHF_MERGE, 'M'},
			{ELF_SHF_STRINGS, 'S'},
			{ELF_SHF_INFO_LINK, 'I'},
			{ELF_SHF_LINK_ORDER, 'L'},
			{ELF_SHF_OS_NONCONFORMING, 'O'},
			{ELF_SHF_GROUP, 'G'},
			{ELF_SHF_TLS, 'T'},
			{ELF_SHF_COMPRESSED, 'C'},
			{ELF_SHF_EXCLUDE, 'E'},
			{ELF_SHF_GNU_RETAIN, 'R'},
			{ELF_SHF_OS_SPECIFIC, 'o'},
			{ELF_SHF_PROC_SPECIFIC, 'p'},
			{ELF_SHF_UNKNOWN, 'x'}
		};

		if (out == NULL || out_size == 0) {
			return;
		}

		size_t n = 0;
		for (size_t i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
			if ((flags & table[i].flag) && n + 1 < out_size) {
				out[n++] = table[i].letter;
			}
		}
		out[n] = '\0';
	}

#ifdef __cplusplus
}
#endif
#endif // WALL_LOADER_ELF_H