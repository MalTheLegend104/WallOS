#include <endian_bits.h>
#include <filesystem/vfs.h>
#include <klibc/display.h>
#include <loading/elf/elf.h>
#include <memory/kernel_alloc.h>
#include <stdio.h>
#include <string.h>

elf_type elf_type_from_value(const uint16_t val) {
	switch (val) {
		case 1:  return ELF_RELOCATABLE;
		case 2:  return ELF_EXECUTABLE;
		case 3:  return ELF_SHARED;
		case 4:  return ELF_CORE;
		default: return ELF_UNKNOWN;
	}
}

elf_instruction_set elf_instruction_set_from_value(const uint16_t val) {
	switch (val) {
		case 0x00:  return ELF_ISA_NONE;
		case 0x01:  return ELF_ISA_WE32100;
		case 0x02:  return ELF_ISA_SPARC;
		case 0x03:  return ELF_ISA_X86;
		case 0x04:  return ELF_ISA_M68K;
		case 0x05:  return ELF_ISA_M88K;
		case 0x06:  return ELF_ISA_INTEL_MCU;
		case 0x07:  return ELF_ISA_I860;
		case 0x08:  return ELF_ISA_MIPS;
		case 0x09:  return ELF_ISA_S370;
		case 0x0A:  return ELF_ISA_MIPS_RS3000_LE;
		case 0x0F:  return ELF_ISA_PA_RISC;
		case 0x13:  return ELF_ISA_I960;
		case 0x14:  return ELF_ISA_POWERPC;
		case 0x15:  return ELF_ISA_POWERPC64;
		case 0x16:  return ELF_ISA_S390;
		case 0x17:  return ELF_ISA_SPU;
		case 0x24:  return ELF_ISA_NEC_V800;
		case 0x25:  return ELF_ISA_FR20;
		case 0x28:  return ELF_ISA_ARM32;
		case 0x29:  return ELF_ISA_ALPHA;
		case 0x2A:  return ELF_ISA_SUPER_H;
		case 0x2B:  return ELF_ISA_SPARC_V9;
		case 0x2C:  return ELF_ISA_TRICORE;
		case 0x32:  return ELF_ISA_IA_64;
		case 0x33:  return ELF_ISA_MIPS_X;
		case 0x34:  return ELF_ISA_COLDFIRE;
		case 0x3E:  return ELF_ISA_X86_64;
		case 0x40:  return ELF_ISA_PDP10;
		case 0x41:  return ELF_ISA_PDP11;
		case 0x4B:  return ELF_ISA_VAX;
		case 0x53:  return ELF_ISA_AVR;
		case 0x8C:  return ELF_ISA_TMS320C6000;
		case 0xAF:  return ELF_ISA_ELBRUS_E2K;
		case 0xB7:  return ELF_ISA_AARCH64;
		case 0xDC:  return ELF_ISA_Z80;
		case 0xF3:  return ELF_ISA_RISC_V;
		case 0xF7:  return ELF_ISA_BPF;
		case 0x101: return ELF_ISA_WDC_65C816;
		case 0x102: return ELF_ISA_LOONGARCH;
		default:    return ELF_ISA_UNKNOWN;
	}
}

elf_abi elf_abi_from_value(const uint8_t val) {
	switch (val) {
		case 0x00: return ELF_ABI_SYSTEM_V;
		case 0x01: return ELF_ABI_HP_UX;
		case 0x02: return ELF_ABI_NETBSD;
		case 0x03: return ELF_ABI_LINUX;
		case 0x04: return ELF_ABI_GNU_HURD;
		case 0x06: return ELF_ABI_SOLARIS;
		case 0x07: return ELF_ABI_AIX;
		case 0x08: return ELF_ABI_IRIX;
		case 0x09: return ELF_ABI_FREEBSD;
		case 0x0A: return ELF_ABI_TRU64;
		case 0x0B: return ELF_ABI_NOVELL_MODESTO;
		case 0x0C: return ELF_ABI_OPENBSD;
		case 0x0D: return ELF_ABI_OPENVMS;
		case 0x0E: return ELF_ABI_NONSTOP_KERNEL;
		case 0x0F: return ELF_ABI_AROS;
		case 0x10: return ELF_ABI_FENIXOS;
		case 0x11: return ELF_ABI_CLOUDABI;
		case 0x12: return ELF_ABI_OPENVOS;
		default:   return ELF_ABI_UNKNOWN;
	}
}

elf_program_header_type elf_pt_from_value(const uint32_t val) {
	switch (val) {
		case 0x00000000: return ELF_PT_NULL;
		case 0x00000001: return ELF_PT_LOAD;
		case 0x00000002: return ELF_PT_DYNAMIC;
		case 0x00000003: return ELF_PT_INTERP;
		case 0x00000004: return ELF_PT_NOTE;
		case 0x00000005: return ELF_PT_SHLIB;
		case 0x00000006: return ELF_PT_PHDR;
		case 0x00000007: return ELF_PT_TLS;
		case 0x60000000: return ELF_PT_LOOS;
		case 0x6474E550: return ELF_PT_GNU_EH_FRAME;
		case 0x6474E551: return ELF_PT_GNU_STACK;
		case 0x6474E552: return ELF_PT_GNU_RELRO;
		case 0x6474E553: return ELF_PT_GNU_PROPERTY;
		case 0x6FFFFFFF: return ELF_PT_HIOS;
		case 0x70000000: return ELF_PT_LOPROC;
		case 0x70000001: return ELF_PT_ARM_EXIDX;
		case 0x7FFFFFFF: return ELF_PT_HIPROC;
		default:         return ELF_PT_UNKNOWN;
	}
}

elf_program_flags elf_pf_from_value(const uint32_t val) {
	switch (val & 0x7) {
		case 0x0: return ELF_PF_NONE;
		case 0x1: return ELF_PF_X;
		case 0x2: return ELF_PF_W;
		case 0x3: return ELF_PF_WX;
		case 0x4: return ELF_PF_R;
		case 0x5: return ELF_PF_RX;
		case 0x6: return ELF_PF_RW;
		case 0x7: return ELF_PF_RWX;
		default:  return ELF_PF_NONE;
	}
}

elf_section_header_type elf_sht_from_value(const uint32_t val) {
	switch (val) {
		case 0x00000000: return ELF_SHT_NULL;
		case 0x00000001: return ELF_SHT_PROGBITS;
		case 0x00000002: return ELF_SHT_SYMTAB;
		case 0x00000003: return ELF_SHT_STRTAB;
		case 0x00000004: return ELF_SHT_RELA;
		case 0x00000005: return ELF_SHT_HASH;
		case 0x00000006: return ELF_SHT_DYNAMIC;
		case 0x00000007: return ELF_SHT_NOTE;
		case 0x00000008: return ELF_SHT_NOBITS;
		case 0x00000009: return ELF_SHT_REL;
		case 0x0000000A: return ELF_SHT_SHLIB;
		case 0x0000000B: return ELF_SHT_DYNSYM;
		case 0x0000000E: return ELF_SHT_INIT_ARRAY;
		case 0x0000000F: return ELF_SHT_FINI_ARRAY;
		case 0x00000010: return ELF_SHT_PREINIT_ARRAY;
		case 0x00000011: return ELF_SHT_GROUP;
		case 0x00000012: return ELF_SHT_SYMTAB_SHNDX;
		case 0x00000013: return ELF_SHT_RELR;
		case 0x60000000: return ELF_SHT_LOOS;
		case 0x6FFFFFF5: return ELF_SHT_GNU_ATTRIBUTES;
		case 0x6FFFFFF6: return ELF_SHT_GNU_HASH;
		case 0x6FFFFFF7: return ELF_SHT_GNU_LIBLIST;
		case 0x6FFFFFF8: return ELF_SHT_CHECKSUM;
		case 0x6FFFFFFD: return ELF_SHT_GNU_VERDEF;
		case 0x6FFFFFFE: return ELF_SHT_GNU_VERNEED;
		case 0x6FFFFFFF: return ELF_SHT_GNU_VERSYM;
		case 0x70000000: return ELF_SHT_LOPROC;
		case 0x7FFFFFFF: return ELF_SHT_HIPROC;
		default:         return ELF_SHT_UNKNOWN;
	}
}

static inline elf_section_flags elf_shf_from_value(const uint64_t val) {
	static const struct {
		uint64_t raw;
		elf_section_flags flag;
	} table[] = {
		{ELF_RAW_SHF_WRITE, ELF_SHF_WRITE},
		{ELF_RAW_SHF_ALLOC, ELF_SHF_ALLOC},
		{ELF_RAW_SHF_EXECINSTR, ELF_SHF_EXECINSTR},
		{ELF_RAW_SHF_MERGE, ELF_SHF_MERGE},
		{ELF_RAW_SHF_STRINGS, ELF_SHF_STRINGS},
		{ELF_RAW_SHF_INFO_LINK, ELF_SHF_INFO_LINK},
		{ELF_RAW_SHF_LINK_ORDER, ELF_SHF_LINK_ORDER},
		{ELF_RAW_SHF_OS_NONCONFORMING, ELF_SHF_OS_NONCONFORMING},
		{ELF_RAW_SHF_GROUP, ELF_SHF_GROUP},
		{ELF_RAW_SHF_TLS, ELF_SHF_TLS},
		{ELF_RAW_SHF_COMPRESSED, ELF_SHF_COMPRESSED},
		{ELF_RAW_SHF_GNU_RETAIN, ELF_SHF_GNU_RETAIN},
		{ELF_RAW_SHF_EXCLUDE, ELF_SHF_EXCLUDE}
	};

	uint64_t known = 0;
	int result = ELF_SHF_NONE;

	for (size_t i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
		known |= table[i].raw;
		if (val & table[i].raw) {
			result |= table[i].flag;
		}
	}

	if (val & ELF_RAW_SHF_MASKOS & ~known) {
		result |= ELF_SHF_OS_SPECIFIC;
	}
	if (val & ELF_RAW_SHF_MASKPROC & ~known) {
		result |= ELF_SHF_PROC_SPECIFIC;
	}
	if (val & ~(known | ELF_RAW_SHF_MASKOS | ELF_RAW_SHF_MASKPROC)) {
		result |= ELF_SHF_UNKNOWN;
	}

	return (elf_section_flags) result;
}

static void elf_read_header_32(uint8_t* buf, elf_header* header) {
	// caller already checked that the buffer holds the full 52 byte header
	header->program_entry_offset = read32_endian(&buf[24], header->is_le);
	header->program_header_offset = read32_endian(&buf[28], header->is_le);
	header->section_header_offset = read32_endian(&buf[32], header->is_le);
	header->flags = read32_endian(&buf[36], header->is_le);
	header->header_size = read16_endian(&buf[40], header->is_le);
	header->program_header_entry_size = read16_endian(&buf[42], header->is_le);
	header->program_header_entry_count = read16_endian(&buf[44], header->is_le);
	header->section_entry_size = read16_endian(&buf[46], header->is_le);
	header->section_entry_count = read16_endian(&buf[48], header->is_le);
	header->section_string_table_index = read16_endian(&buf[50], header->is_le);
}

static bool elf_read_header_64(uint8_t* buf, size_t len, elf_header* header) {
	if (len < 64) return false; // the ELF64 header is 64 bytes

	header->program_entry_offset = read64_endian(&buf[24], header->is_le);
	header->program_header_offset = read64_endian(&buf[32], header->is_le);
	header->section_header_offset = read64_endian(&buf[40], header->is_le);
	header->flags = read32_endian(&buf[48], header->is_le);
	header->header_size = read16_endian(&buf[52], header->is_le);
	header->program_header_entry_size = read16_endian(&buf[54], header->is_le);
	header->program_header_entry_count = read16_endian(&buf[56], header->is_le);
	header->section_entry_size = read16_endian(&buf[58], header->is_le);
	header->section_entry_count = read16_endian(&buf[60], header->is_le);
	header->section_string_table_index = read16_endian(&buf[62], header->is_le);
	return true;
}

bool elf_read_header(uint8_t* buf, size_t len, elf_header* header) {
	if (!buf || !header || len < 52) return false; // the ELF32 header is 52 bytes

	if (buf[0] != 0x7F || buf[1] != 'E' || buf[2] != 'L' || buf[3] != 'F') return false;
	if (buf[4] != 1 && buf[4] != 2) return false; // EI_CLASS
	if (buf[5] != 1 && buf[5] != 2) return false; // EI_DATA

	header->magic = buf[0];

	header->magic_string[0] = buf[1];
	header->magic_string[1] = buf[2];
	header->magic_string[2] = buf[3];
	header->magic_string[3] = '\0';

	header->is_64_bit = (buf[4] == 2);
	header->is_le = (buf[5] == 1);

	header->header_version = buf[6];

	header->abi = elf_abi_from_value(buf[7]);

	header->type = elf_type_from_value(read16_endian(&buf[16], header->is_le));
	header->instruction_set = elf_instruction_set_from_value(read16_endian(&buf[18], header->is_le));

	header->elf_version = read32_endian(&buf[20], header->is_le);

	if (header->is_64_bit) return elf_read_header_64(buf, len, header);

	elf_read_header_32(buf, header);

	return true;
}

bool elf_read_program_header64(uint8_t* buf, elf_program_header* program_header, bool is_le) {
	program_header->flags_raw = read32_endian(&buf[0x04], is_le);
	program_header->flags = elf_pf_from_value(program_header->flags_raw);
	program_header->offset = read64_endian(&buf[0x08], is_le);
	program_header->virtual_address = read64_endian(&buf[0x10], is_le);
	program_header->physical_address = read64_endian(&buf[0x18], is_le);
	program_header->file_size = read64_endian(&buf[0x20], is_le);
	program_header->memory_size = read64_endian(&buf[0x28], is_le);
	program_header->alignment = read64_endian(&buf[0x30], is_le);

	return true;
}

bool elf_read_program_header(uint8_t* buf, size_t len, elf_header* header, elf_program_header* program_header) {
	if (!buf || !header || !program_header) return false;

	const size_t min_size = header->is_64_bit ? 56 : 32;
	if (header->program_header_entry_size < min_size) return false;
	if (len < header->program_header_entry_size) return false;

	// this is the only thing they both agree on
	program_header->type_raw = read32_endian(&buf[0], header->is_le);
	program_header->type = elf_pt_from_value(program_header->type_raw);

	if (header->is_64_bit) {
		return elf_read_program_header64(buf, program_header, header->is_le);
	}

	program_header->offset = read32_endian(&buf[0x04], header->is_le);
	program_header->virtual_address = read32_endian(&buf[0x08], header->is_le);
	program_header->physical_address = read32_endian(&buf[0x0C], header->is_le);
	program_header->file_size = read32_endian(&buf[0x10], header->is_le);
	program_header->memory_size = read32_endian(&buf[0x14], header->is_le);
	program_header->flags_raw = read32_endian(&buf[0x18], header->is_le);
	program_header->flags = elf_pf_from_value(program_header->flags_raw);
	program_header->alignment = read32_endian(&buf[0x1C], header->is_le);

	return true;
}

bool elf_read_section_header64(uint8_t* buf, elf_section_header* section_header, bool is_le) {
	section_header->flags_raw = read64_endian(&buf[0x08], is_le);
	section_header->flags = elf_shf_from_value(section_header->flags_raw);
	section_header->address = read64_endian(&buf[0x10], is_le);
	section_header->offset = read64_endian(&buf[0x18], is_le);
	section_header->size = read64_endian(&buf[0x20], is_le);
	section_header->link = read32_endian(&buf[0x28], is_le);
	section_header->info = read32_endian(&buf[0x2C], is_le);
	section_header->alignment = read64_endian(&buf[0x30], is_le);
	section_header->entry_size = read64_endian(&buf[0x38], is_le);

	return true;
}

bool elf_read_section_header(uint8_t* buf, size_t len, elf_header* header, elf_section_header* section_header) {
	if (!buf || !header || !section_header) return false;

	const size_t min_size = header->is_64_bit ? 64 : 40;
	if (header->section_entry_size < min_size) return false;
	if (len < header->section_entry_size) return false;

	section_header->name_offset = read32_endian(&buf[0x00], header->is_le);
	section_header->type_raw = read32_endian(&buf[0x04], header->is_le);
	section_header->type = elf_sht_from_value(section_header->type_raw);

	if (header->is_64_bit) return elf_read_section_header64(buf, section_header, header->is_le);

	section_header->flags_raw = read32_endian(&buf[0x08], header->is_le);
	section_header->flags = elf_shf_from_value(section_header->flags_raw);
	section_header->address = read32_endian(&buf[0x0C], header->is_le);
	section_header->offset = read32_endian(&buf[0x10], header->is_le);
	section_header->size = read32_endian(&buf[0x14], header->is_le);
	section_header->link = read32_endian(&buf[0x18], header->is_le);
	section_header->info = read32_endian(&buf[0x1C], header->is_le);
	section_header->alignment = read32_endian(&buf[0x20], header->is_le);
	section_header->entry_size = read32_endian(&buf[0x24], header->is_le);

	return true;
}

void elf_free_file(elf_file_t* file) {
	if (!file) return;

	if (file->program_headers) kfree(file->program_headers);
	if (file->section_headers) kfree(file->section_headers);
	if (file->section_names) kfree(file->section_names);

	memset(file, 0, sizeof(*file));
}

static bool elf_read_program_headers(uint8_t* buf, size_t len, elf_file_t* file) {
	const elf_header* h = &file->header;

	file->program_headers = NULL;
	file->program_header_count = 0;

	// relocatable objects have no program headers
	if (h->program_header_offset == 0 || h->program_header_entry_count == 0) return true;

	const size_t min_size = h->is_64_bit ? 56 : 32;
	const size_t entry_size = h->program_header_entry_size;
	const size_t count = h->program_header_entry_count;
	const uint64_t table_offset = h->program_header_offset;

	if (entry_size < min_size) return false;
	if (count > 128) return false; // arbitrary number to prevent a stupidly large allocation
	if (table_offset > len) return false;
	if ((len - table_offset) / entry_size < count) return false; // table runs past the buffer

	file->program_headers = kcalloc(count, sizeof(elf_program_header));
	if (!file->program_headers) return false;
	file->program_header_count = (uint16_t) count;

	uint8_t* table = buf + (size_t) table_offset;
	for (size_t i = 0; i < count; i++) {
		if (!elf_read_program_header(table + i * entry_size, entry_size, &file->header, &file->program_headers[i])) {
			return false;
		}
	}

	return true;
}

static bool elf_read_sections(uint8_t* buf, size_t len, elf_file_t* file) {
	const elf_header* h = &file->header;

	file->section_headers = NULL;
	file->section_header_count = 0;
	file->section_names = NULL;
	file->section_names_size = 0;

	// no section table is valid (stripped or minimal binaries)
	if (h->section_header_offset == 0 || h->section_entry_count == 0) return true;

	const size_t min_size = h->is_64_bit ? 64 : 40;
	const size_t entry_size = h->section_entry_size;
	const size_t count = h->section_entry_count;
	const uint64_t table_offset = h->section_header_offset;

	if (entry_size < min_size) return false;
	if (count > 256) return false; // same idea as the program header cap
	if (table_offset > len) return false;
	if ((len - table_offset) / entry_size < count) return false; // table runs past the buffer

	file->section_headers = kcalloc(count, sizeof(elf_section_header));
	if (!file->section_headers) return false;
	file->section_header_count = (uint16_t) count;

	uint8_t* table = buf + (size_t) table_offset;
	for (size_t i = 0; i < count; i++) {
		if (!elf_read_section_header(table + i * entry_size, entry_size, &file->header, &file->section_headers[i])) {
			return false;
		}
	}

	// names are cosmetic, so a missing or bad string table is not fatal
	const uint16_t str_index = h->section_string_table_index;
	if (str_index >= count) return true;

	const elf_section_header* strtab = &file->section_headers[str_index];
	if (strtab->type != ELF_SHT_STRTAB) return true;
	if (strtab->size == 0 || strtab->size > 0x100000) return true;
	if (strtab->offset > len || len - strtab->offset < strtab->size) return true;

	file->section_names = kcalloc((size_t) strtab->size + 1, 1); // +1 guarantees a trailing NUL
	if (!file->section_names) return false;

	memcpy(file->section_names, buf + (size_t) strtab->offset, (size_t) strtab->size);
	file->section_names_size = (size_t) strtab->size;

	for (size_t i = 0; i < count; i++) {
		elf_section_header* sh = &file->section_headers[i];
		if (sh->name_offset < file->section_names_size) {
			sh->name = file->section_names + sh->name_offset;
		}
	}

	return true;
}

bool elf_read_file(uint8_t* buf, size_t len, elf_file_t* file) {
	if (!buf || !file) return false;

	memset(file, 0, sizeof(*file));

	if (!elf_read_header(buf, len, &file->header)) return false;

	if (!elf_read_program_headers(buf, len, file) || !elf_read_sections(buf, len, file)) {
		elf_free_file(file);
		return false;
	}

	return true;
}

static bool elf_read_at_vfs(VFS_FD fd, uint64_t offset, void* dst, size_t len) {
	if (offset > (uint64_t) INT64_MAX) return false;
	if (VFS_Seek(fd, (int64_t) offset, VFS_SEEK_SET, NULL) != VFS_OK) return false;

	uint8_t* out = dst;
	size_t got = 0;
	while (got < len) {
		size_t n = 0;
		if (VFS_Read(fd, out + got, len - got, &n) != VFS_OK) return false;
		if (n == 0) return false; // EOF before we got everything
		got += n;
	}
	return true;
}

static bool elf_read_program_headers_vfs(VFS_FD fd, uint64_t file_size, elf_file_t* file) {
	const elf_header* h = &file->header;

	file->program_headers = NULL;
	file->program_header_count = 0;

	// relocatable objects have no program headers
	if (h->program_header_offset == 0 || h->program_header_entry_count == 0) return true;

	const size_t min_size = h->is_64_bit ? 56 : 32;
	const size_t entry_size = h->program_header_entry_size;
	const size_t count = h->program_header_entry_count;
	const uint64_t table_offset = h->program_header_offset;

	if (entry_size < min_size) return false;
	if (count > 128) return false; // arbitrary number to prevent a stupidly large allocation
	if (table_offset > file_size) return false;
	if ((file_size - table_offset) / entry_size < count) return false; // table runs past the end of the file

	bool ok = false;

	// elf_read_program_header() wants a whole entry, and entries can be padded past min_size
	uint8_t* scratch = kalloc(entry_size);
	if (!scratch) return false;

	file->program_headers = kcalloc(count, sizeof(elf_program_header));
	if (!file->program_headers) goto done;
	file->program_header_count = (uint16_t) count;

	for (size_t i = 0; i < count; i++) {
		if (!elf_read_at_vfs(fd, table_offset + (uint64_t) i * entry_size, scratch, entry_size)) goto done;
		if (!elf_read_program_header(scratch, entry_size, &file->header, &file->program_headers[i])) goto done;
	}

	ok = true;

done:
	kfree(scratch);
	return ok; // on failure the caller's elf_free_file() releases program_headers
}

static bool elf_read_sections_vfs(VFS_FD fd, uint64_t file_size, elf_file_t* file) {
	const elf_header* h = &file->header;

	file->section_headers = NULL;
	file->section_header_count = 0;
	file->section_names = NULL;
	file->section_names_size = 0;

	// no section table is valid (stripped or minimal binaries)
	if (h->section_header_offset == 0 || h->section_entry_count == 0) return true;

	const size_t min_size = h->is_64_bit ? 64 : 40;
	const size_t entry_size = h->section_entry_size;
	const size_t count = h->section_entry_count;
	const uint64_t table_offset = h->section_header_offset;

	if (entry_size < min_size) return false;
	if (count > 256) return false; // same idea as the program header cap
	if (table_offset > file_size) return false;
	if ((file_size - table_offset) / entry_size < count) return false; // table runs past the end of the file

	bool ok = false;

	uint8_t* scratch = kalloc(entry_size);
	if (!scratch) return false;

	file->section_headers = kcalloc(count, sizeof(elf_section_header));
	if (!file->section_headers) goto done;
	file->section_header_count = (uint16_t) count;

	for (size_t i = 0; i < count; i++) {
		if (!elf_read_at_vfs(fd, table_offset + (uint64_t) i * entry_size, scratch, entry_size)) goto done;
		if (!elf_read_section_header(scratch, entry_size, &file->header, &file->section_headers[i])) goto done;
	}

	// names are cosmetic, so a missing or bad string table is not fatal
	const uint16_t str_index = h->section_string_table_index;
	if (str_index >= count) {
		ok = true;
		goto done;
	}

	const elf_section_header* strtab = &file->section_headers[str_index];
	if (strtab->type != ELF_SHT_STRTAB || strtab->size == 0 || strtab->size > 0x100000 || strtab->offset > file_size || file_size - strtab->offset < strtab->size) {
		ok = true;
		goto done;
	}

	char* names = kcalloc((size_t) strtab->size + 1, 1); // +1 guarantees a trailing NULL
	if (!names) goto done;

	if (!elf_read_at_vfs(fd, strtab->offset, names, (size_t) strtab->size)) {
		kfree(names);
		goto done;
	}

	file->section_names = names;
	file->section_names_size = (size_t) strtab->size;

	for (size_t i = 0; i < count; i++) {
		elf_section_header* sh = &file->section_headers[i];
		if (sh->name_offset < file->section_names_size) {
			sh->name = file->section_names + sh->name_offset;
		}
	}

	ok = true;

done:
	kfree(scratch);
	return ok;
}

bool elf_read_file_vfs(VFS_FD fd, uint64_t file_size, elf_file_t* file) {
	if (!file) return false;

	memset(file, 0, sizeof(*file));

	if (fd < 0) return false;

	// The ELF64 header is the larger one at 64 bytes
	// ELF32 only needs 52 of them (not that we support it anyway)
	uint8_t ident[64];
	const size_t want = file_size < sizeof(ident) ? (size_t) file_size : sizeof(ident);
	if (want < 52) return false;

	if (!elf_read_at_vfs(fd, 0, ident, want)) return false;
	if (!elf_read_header(ident, want, &file->header)) return false;

	if (!elf_read_program_headers_vfs(fd, file_size, file) || !elf_read_sections_vfs(fd, file_size, file)) {
		elf_free_file(file);
		return false;
	}

	return true;
}


void print_elf_header(const elf_header* header) {
	if (header == NULL) {
		printf("ELF Header: NULL\n");
		return;
	}

	const int w = header->is_64_bit ? 16 : 8;

	printf("========== ELF Header ==========\n");

	printf("Magic:                  0x%02X\n", (unsigned) header->magic);
	printf("Magic String:           %.4s\n", header->magic_string);

	printf("Class:                  %s\n", header->is_64_bit ? "ELF64 (64-bit)" : "ELF32 (32-bit)");
	printf("Endianness:             %s\n", header->is_le ? "Little Endian" : "Big Endian");
	printf("Header Version:         %u\n", (unsigned) header->header_version);
	printf("ABI:                    %s (0x%02X)\n", elf_abi_to_string(header->abi), (unsigned) header->abi);
	printf("Type:                   %s\n", elf_type_to_string(header->type));
	printf("Instruction Set:        %s (0x%02X)\n", elf_isa_to_string(header->instruction_set), (unsigned) header->instruction_set);
	printf("ELF Version:            %u\n", (unsigned) header->elf_version);

	printf("Entry Point:            0x%0*llX\n", w, (unsigned long long) header->program_entry_offset);
	printf("Program Header Offset:  0x%0*llX\n", w, (unsigned long long) header->program_header_offset);
	printf("Section Header Offset:  0x%0*llX\n", w, (unsigned long long) header->section_header_offset);

	printf("Flags:                  0x%08X\n", (unsigned) header->flags);

	printf("Header Size:            %u bytes\n", (unsigned) header->header_size);
	printf("Program Entry Size:     %u bytes\n", (unsigned) header->program_header_entry_size);
	printf("Program Entry Count:    %u\n", (unsigned) header->program_header_entry_count);

	printf("Section Entry Size:     %u bytes\n", (unsigned) header->section_entry_size);
	printf("Section Entry Count:    %u\n", (unsigned) header->section_entry_count);

	printf("Section String Table:   %u\n", (unsigned) header->section_string_table_index);

	printf("================================\n");
}

void print_elf_program_header(const elf_program_header* ph, const uint16_t index, const bool is_64_bit) {
	if (ph == NULL) {
		printf("Program Header %u: NULL\n", (unsigned) index);
		return;
	}

	const int w = is_64_bit ? 16 : 8;

	printf("---------- Program Header %u ----------\n", (unsigned) index);
	printf("Type:                   %s (0x%08X)\n", elf_pt_to_string(ph->type), (unsigned) ph->type_raw);
	printf("Flags:                  %s (0x%X)\n", elf_pf_to_string(ph->flags), (unsigned) ph->flags_raw);
	printf("Offset:                 0x%0*llX\n", w, (unsigned long long) ph->offset);
	printf("Virtual Address:        0x%0*llX\n", w, (unsigned long long) ph->virtual_address);
	printf("Physical Address:       0x%0*llX\n", w, (unsigned long long) ph->physical_address);
	printf("File Size:              0x%llX (%llu bytes)\n", (unsigned long long) ph->file_size, (unsigned long long) ph->file_size);
	printf("Memory Size:            0x%llX (%llu bytes)\n", (unsigned long long) ph->memory_size, (unsigned long long) ph->memory_size);
	printf("Alignment:              0x%llX\n", (unsigned long long) ph->alignment);
}

void print_elf_section_header(const elf_section_header* sh, const uint16_t index, const bool is_64_bit) {
	if (sh == NULL) {
		printf("Section Header %u: NULL\n", (unsigned) index);
		return;
	}

	const int w = is_64_bit ? 16 : 8;
	char flags[ELF_SHF_STRING_MAX];
	elf_shf_to_string(sh->flags, flags, sizeof(flags));

	printf("---------- Section Header %u ----------\n", (unsigned) index);
	printf("Name:                   %s (offset 0x%X)\n", sh->name ? sh->name : "<none>", (unsigned) sh->name_offset);
	printf("Type:                   %s (0x%08X)\n", elf_sht_to_string(sh->type), (unsigned) sh->type_raw);
	printf("Flags:                  %s (0x%llX)\n", flags, (unsigned long long) sh->flags_raw);
	printf("Address:                0x%0*llX\n", w, (unsigned long long) sh->address);
	printf("Offset:                 0x%0*llX\n", w, (unsigned long long) sh->offset);
	printf("Size:                   0x%llX (%llu bytes)\n", (unsigned long long) sh->size, (unsigned long long) sh->size);
	printf("Link:                   %u\n", (unsigned) sh->link);
	printf("Info:                   %u\n", (unsigned) sh->info);
	printf("Alignment:              0x%llX\n", (unsigned long long) sh->alignment);
	printf("Entry Size:             0x%llX\n", (unsigned long long) sh->entry_size);
}

/* Prints a string as a single whitespace-free token (spaces become '_'). */
static void print_token(const char* s) {
	if (!s || !*s) {
		printf("-");
		return;
	}
	for (; *s; s++) {
		display_putc(*s == ' ' ? '_' : *s);
	}
}

/*
 * Compact format: one line per item, space-separated, every value is a single token.
 *   HEADER class=ELF64 data=LE abi=... type=... isa=... entry=0x... (key=value pairs)
 *   PHDR <idx> <type_raw> <type> <flags> <offset> <vaddr> <paddr> <filesz> <memsz> <align>
 *   SHDR <idx> <type_raw> <type> <flags> <addr> <offset> <size> <link> <info> <align> <entsize> <name>
 * Empty values print as "-". The section name is last.
 */
void print_elf_header_compact(const elf_header* header) {
	if (header == NULL) {
		return;
	}

	printf("HEADER class=%s data=%s abi=", header->is_64_bit ? "ELF64" : "ELF32", header->is_le ? "LE" : "BE");
	print_token(elf_abi_to_string(header->abi));
	printf(" type=");
	print_token(elf_type_to_string(header->type));
	printf(" isa=");
	print_token(elf_isa_to_string(header->instruction_set));

	printf(
		" elfver=%u hdrver=%u entry=0x%llX phoff=0x%llX shoff=0x%llX flags=0x%X",
		(unsigned) header->elf_version,
		(unsigned) header->header_version,
		(unsigned long long) header->program_entry_offset,
		(unsigned long long) header->program_header_offset,
		(unsigned long long) header->section_header_offset,
		(unsigned) header->flags
	);

	printf(
		" ehsize=%u phentsize=%u phnum=%u shentsize=%u shnum=%u shstrndx=%u\n",
		(unsigned) header->header_size,
		(unsigned) header->program_header_entry_size,
		(unsigned) header->program_header_entry_count,
		(unsigned) header->section_entry_size,
		(unsigned) header->section_entry_count,
		(unsigned) header->section_string_table_index
	);
}

void print_elf_program_headers_compact(const elf_file_t* file) {
	if (file == NULL || file->program_headers == NULL) {
		return;
	}

	for (uint16_t i = 0; i < file->program_header_count; i++) {
		const elf_program_header* ph = &file->program_headers[i];

		printf("PHDR %u 0x%X ", (unsigned) i, (unsigned) ph->type_raw);
		print_token(elf_pt_to_string(ph->type));
		printf(
			" %s 0x%llX 0x%llX 0x%llX 0x%llX 0x%llX 0x%llX\n",
			elf_pf_to_string(ph->flags),
			(unsigned long long) ph->offset,
			(unsigned long long) ph->virtual_address,
			(unsigned long long) ph->physical_address,
			(unsigned long long) ph->file_size,
			(unsigned long long) ph->memory_size,
			(unsigned long long) ph->alignment
		);
	}
}

void print_elf_section_headers_compact(const elf_file_t* file) {
	if (file == NULL || file->section_headers == NULL) {
		return;
	}

	for (uint16_t i = 0; i < file->section_header_count; i++) {
		const elf_section_header* sh = &file->section_headers[i];

		char flags[ELF_SHF_STRING_MAX];
		elf_shf_to_string(sh->flags, flags, sizeof(flags));

		printf("SHDR %u 0x%X ", (unsigned) i, (unsigned) sh->type_raw);
		print_token(elf_sht_to_string(sh->type));
		printf(" ");
		print_token(flags);
		printf(
			" 0x%llX 0x%llX 0x%llX %u %u 0x%llX 0x%llX ",
			(unsigned long long) sh->address,
			(unsigned long long) sh->offset,
			(unsigned long long) sh->size,
			(unsigned) sh->link,
			(unsigned) sh->info,
			(unsigned long long) sh->alignment,
			(unsigned long long) sh->entry_size
		);
		print_token(sh->name);
		printf("\n");
	}
}

static void print_elf_program_headers(const elf_file_t* file) {
	printf("========== Program Headers (%u) ==========\n", (unsigned) file->program_header_count);

	if (file->program_headers == NULL || file->program_header_count == 0) {
		printf("None\n");
		return;
	}

	for (uint16_t i = 0; i < file->program_header_count; i++) {
		print_elf_program_header(&file->program_headers[i], i, file->header.is_64_bit);
		printf("\n");
	}
}

static void print_elf_section_headers(const elf_file_t* file) {
	printf("========== Section Headers (%u) ==========\n", (unsigned) file->section_header_count);

	if (file->section_headers == NULL || file->section_header_count == 0) {
		printf("None\n");
		return;
	}

	for (uint16_t i = 0; i < file->section_header_count; i++) {
		print_elf_section_header(&file->section_headers[i], i, file->header.is_64_bit);
		printf("\n");
	}
}

void print_elf_file_ex(const elf_file_t* file, const uint32_t flags) {
	if (file == NULL) {
		printf("ELF File: NULL\n");
		return;
	}

	const bool compact = (flags & ELF_PRINT_COMPACT) != 0;
	bool printed = false;

	if (flags & ELF_PRINT_HEADER) {
		if (compact) {
			print_elf_header_compact(&file->header);
		} else {
			print_elf_header(&file->header);
		}
		printed = true;
	}

	if (flags & ELF_PRINT_PROGRAM) {
		if (compact) {
			print_elf_program_headers_compact(file);
		} else {
			if (printed) printf("\n");
			print_elf_program_headers(file);
		}
		printed = true;
	}

	if (flags & ELF_PRINT_SECTIONS) {
		if (compact) {
			print_elf_section_headers_compact(file);
		} else {
			if (printed) printf("\n");
			print_elf_section_headers(file);
		}
	}
}

void print_elf_file(const elf_file_t* file) {
	print_elf_file_ex(file, ELF_PRINT_ALL);
}