#include <drivers/serial.h>
#include <filesystem/filesystems.h>
#include <filesystem/vfs.h>
#include <loading/elf/elf.h>
#include <memory/kernel_alloc.h>
#include <terminal/wall_shell.h>

static const ws_command_argument_t elf_clielf_args[] = {
	{WS_ARG_TYPE_GENERIC, true, "path", NULL, "Path of the ELF file to inspect."},
	{WS_ARG_TYPE_FLAG, false, "info", "i", "Print everything: file header, program headers and section headers (the default)."},
	{WS_ARG_TYPE_FLAG, false, "header", "H", "Print the ELF file header."},
	{WS_ARG_TYPE_FLAG, false, "program-header", "ph", "Print the program headers (segments)."},
	{WS_ARG_TYPE_FLAG, false, "section-header", "sh", "Print the section headers."},
	{WS_ARG_TYPE_FLAG, false, "compact", "c", "Compact, one-line-per-entry output that is easy to parse."},
};

// elf_read_file_vfs() only says yes or no.
// if it says no, we need to try to figure out why
static const char* elf_cli_diagnose(VFS_FD fd) {
	uint8_t ident[6];
	size_t got = 0;

	if (VFS_Seek(fd, 0, VFS_SEEK_SET, NULL) != VFS_OK || VFS_Read(fd, ident, sizeof(ident), &got) != VFS_OK) {
		return "could not read the start of the file";
	}
	if (got < 4 || ident[0] != 0x7F || ident[1] != 'E' || ident[2] != 'L' || ident[3] != 'F') {
		return "not an ELF file (bad magic)";
	}
	if (got >= 6 && ((ident[4] != 1 && ident[4] != 2) || (ident[5] != 1 && ident[5] != 2))) {
		return "invalid ELF class or endianness";
	}
	return "ELF header or a header table is truncated or malformed";
}

int elf_cli(int argc, char** argv) {
	ws_context_t* ctx = ws_getCurrentContext();
	if (!ws_parse_args(ctx, argc, argv)) {
		return 1; // The user already got told what was wrong by the terminal
	}

	if (!ws_has_arg(ctx, "path")) {
		printf("elf: missing path\n");
		return 1;
	}

	char path[VFS_PATH_MAX];
	if (!filesystem_resolve_path(ws_getCWD(), ws_get_generic(ctx, "path"), path, VFS_PATH_MAX)) {
		printf("elf: invalid path\n");
		return 2;
	}

	VFS_FD fd;
	VFS_Status vst = VFS_Open(path, VFS_O_RDONLY, &fd);
	if (vst != VFS_OK) {
		printf("elf: cannot open '%s'\n", path);
		printf_serial("[elf] VFS_Open('%s') failed, VFS status %d\r\n", path, (int) vst);
		return 3;
	}

	int ret = 0;
	elf_file_t* file = NULL;

	// Seek to the end to learn the file size.
	// elf_read_file_vfs() seeks around on its own, so there's no need to go back.
	uint64_t size = 0;
	vst = VFS_Seek(fd, 0, VFS_SEEK_END, &size);
	if (vst != VFS_OK) {
		printf("elf: cannot determine the size of '%s'\n", path);
		printf_serial("[elf] VFS_Seek(END) failed, VFS status %d (the filesystem needs to support seek)\r\n", (int) vst);
		ret = 4;
		goto done;
	}
	if (size == 0) {
		printf("elf: '%s' is empty\n", path);
		ret = 4;
		goto done;
	}

	file = kcalloc(1, sizeof(elf_file_t));
	if (!file) {
		printf("elf: out of memory\n");
		printf_serial("[elf] kcalloc(%lu) for elf_file_t failed\r\n", (unsigned long) sizeof(elf_file_t));
		ret = 5;
		goto done;
	}

	if (!elf_read_file_vfs(fd, size, file)) {
		printf("elf: '%s': %s\n", path, elf_cli_diagnose(fd));
		printf_serial("[elf] elf_read_file_vfs rejected '%s' (%llu bytes)\r\n", path, (unsigned long long) size);
		ret = 7;
		goto done;
	}

	printf_serial(
		"[elf] parsed '%s': %llu bytes, %s %s, %u program headers, %u section headers\r\n",
		path,
		(unsigned long long) size,
		file->header.is_64_bit ? "ELF64" : "ELF32",
		file->header.is_le ? "LE" : "BE",
		(unsigned) file->program_header_count,
		(unsigned) file->section_header_count
	);

	uint32_t print_flags = 0;
	if (ws_get_flag(ctx, "info")) print_flags |= ELF_PRINT_ALL;
	if (ws_get_flag(ctx, "header")) print_flags |= ELF_PRINT_HEADER;
	if (ws_get_flag(ctx, "program-header")) print_flags |= ELF_PRINT_PROGRAM;
	if (ws_get_flag(ctx, "section-header")) print_flags |= ELF_PRINT_SECTIONS;

	// no selection flag given: print everything
	if (print_flags == 0) print_flags = ELF_PRINT_ALL;

	// -c is a modifier on top of whatever was selected, not a selection by itself
	if (ws_get_flag(ctx, "compact")) print_flags |= ELF_PRINT_COMPACT;

	print_elf_file_ex(file, print_flags);

done:
	if (file) {
		elf_free_file(file); // frees the program/section headers and name table
		kfree(file);
	}
	VFS_Close(fd);

	return ret;
}

void elf_cli_register(void) {
	ws_registerCommand((ws_command_t) {
		.command_name = "elf",
		.main_func = elf_cli,
		.arguments = elf_clielf_args,
		.arguments_count = sizeof(elf_clielf_args) / sizeof(elf_clielf_args[0])
	});
}