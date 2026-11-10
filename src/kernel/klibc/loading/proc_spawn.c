#include <filesystem/fd_tables.h>
#include <filesystem/filesystems.h>
#include <filesystem/vfs.h>
#include <loading/elf/elf.h>
#include <memory/kernel_alloc.h>
#include <memory/physical_mem.h>
#include <memory/virtual_mem.h>
#include <scheduler/scheduler.h>
#include <scheduler/task.h>
#include <string.h>
#include <terminal/wall_shell.h>

#include <drivers/serial.h>

#define PROC_MAX_IMAGE  (32u * 1024 * 1024) // refuse images bigger than this
#define PROC_COPY_CHUNK 4096u               // bounce buffer used to stream segment data from the VFS into the address space
#define PROC_STACK_SIZE (1024u * 1024)      // initial user stack, the top of it is demand-paged

// Another day, another need for a universal errno...
typedef enum {
	PROC_OK = 0,
	PROC_ERR_NOENT = -1,  // no such file
	PROC_ERR_IO = -2,     // VFS error
	PROC_ERR_FORMAT = -3, // not an ELF we can run
	PROC_ERR_NOMEM = -4,
	PROC_ERR_LIMIT = -5,  // file or argv too big
} proc_status;

// Handed to the new task as its (scheduler-owned) argument.
typedef struct {
	uintptr_t entry;
	uintptr_t sp;
	address_space_t* as;
} user_start_t;

// Runs in kernel mode on the task's own kernel stack. arch_enter_user() never returns.
static void user_task_entry(void* arg) {
	user_start_t* s = arg;
	arch_enter_user(s->entry, s->sp, s->as);
}

static inline void unlock_vfs(bool* locked) {
	if (*locked) {
		vfs_big_unlock();
		*locked = false;
	}
}

// ------------------------------------------------------------------------------------------------
// File Loading
// ------------------------------------------------------------------------------------------------

/* Opens the file and checks that it looks like something worth parsing.
 * Nothing is read here.
 */
static proc_status open_image(const char* path, VFS_FD* out_fd, uint64_t* out_size) {
	VFS_FD fd;
	VFS_Status st = VFS_Open(path, VFS_O_RDONLY, &fd);
	if (st != VFS_OK) {
		printf("[proc] Open: VFS_Open('%s') failed, VFS status %d\n", path, (int) st);
		return st == VFS_ERR_NOENT ? PROC_ERR_NOENT : PROC_ERR_IO;
	}

	proc_status result = PROC_ERR_IO;

	VFS_FileStat info;
	VFS_Status fst = VFS_Fstat(fd, &info);
	if (fst != VFS_OK) {
		printf("[proc] Open: VFS_Fstat failed, VFS status %d\n", (int) fst);
		goto fail;
	}
	if (info.is_directory) {
		printf("[proc] Open: '%s' is a directory\n", path);
		result = PROC_ERR_FORMAT;
		goto fail;
	}
	if (info.size == 0 || info.size > PROC_MAX_IMAGE) {
		printf("[proc] Open: file size %lu is 0 or exceeds limit %lu\n", (unsigned long) info.size, (unsigned long) PROC_MAX_IMAGE);
		result = PROC_ERR_LIMIT;
		goto fail;
	}

	*out_fd = fd;
	*out_size = info.size;
	return PROC_OK;

fail:
	VFS_Close(fd);
	return result;
}

/* Streams a segment's file data into the address space through a bounce buffer.
 * The caller must ensure that offset+length lies in the file
 */
static proc_status copy_segment_data(address_space_t* as, VFS_FD fd, uintptr_t vaddr, uint64_t offset, uint64_t length, uint8_t* chunk) {
	if (offset > (uint64_t) INT64_MAX || VFS_Seek(fd, (int64_t) offset, VFS_SEEK_SET, NULL) != VFS_OK) {
		printf("[proc] Segments: VFS_Seek to %lx failed\n", (unsigned long) offset);
		return PROC_ERR_IO;
	}

	uint64_t done = 0;
	while (done < length) {
		const uint64_t left = length - done;
		const size_t want = left < PROC_COPY_CHUNK ? (size_t) left : PROC_COPY_CHUNK;

		size_t got = 0;
		VFS_Status rst = VFS_Read(fd, chunk, want, &got);
		if (rst != VFS_OK) {
			printf("[proc] Segments: VFS_Read failed at file offset %lx, VFS status %d\n", (unsigned long) (offset + done), (int) rst);
			return PROC_ERR_IO;
		}
		if (got == 0) { // file is shorter than its own headers claim, or changed under us
			printf("[proc] Segments: unexpected EOF at file offset %lx (wanted %lx more bytes)\n", (unsigned long) (offset + done), (unsigned long) left);
			return PROC_ERR_IO;
		}

		if (vmm_write_address_space(as, vaddr + (uintptr_t) done, chunk, got) != VMM_OK) {
			printf("[proc] Segments: vmm_write_address_space(%lx, %lx bytes) failed\n", (unsigned long) (vaddr + done), (unsigned long) got);
			return PROC_ERR_NOMEM;
		}
		done += got;
	}

	return PROC_OK;
}

/* Maps all the PT_LOAD segments.
 * Each is mapped with RW, filled, and then mprotect() to it's real perms
 * Segments must be ascending, page-disjoint and inside [USER_VIRTUAL_BASE, USER_MMAP_BASE).
 * File data is read from @p fd as it is needed. @p size is the file size, used only for bounds checks.
 */
static proc_status map_segments(address_space_t* as, const elf_file_t* elf, VFS_FD fd, uint64_t size, uintptr_t* out_entry) {
	const uint64_t entry = elf->header.program_entry_offset;
	bool entry_ok = false;
	uintptr_t prev_end = 0;
	proc_status result = PROC_ERR_FORMAT;

	uint8_t* chunk = kalloc(PROC_COPY_CHUNK);
	if (!chunk) {
		printf("[proc] Segments: kalloc(%lu) for copy buffer failed\n", (unsigned long) PROC_COPY_CHUNK);
		return PROC_ERR_NOMEM;
	}

	for (uint16_t i = 0; i < elf->program_header_count; i++) {
		const elf_program_header* ph = &elf->program_headers[i];

		// Static executables only. Dynamic linking is a later feature.
		if (ph->type == ELF_PT_INTERP || ph->type == ELF_PT_DYNAMIC) {
			printf("[proc] Segments: ph[%d] is NOT static (PT_INTERP/PT_DYNAMIC)\n", (int) i);
			result = PROC_ERR_FORMAT;
			goto done;
		}

		if (ph->type != ELF_PT_LOAD || ph->memory_size == 0) continue;

		// None of these come from us, so check all of it
		if (ph->file_size > ph->memory_size) {
			printf("[proc] Segments: ph[%d] file_size %lx > memory_size %lx\n", (int) i, (unsigned long) ph->file_size, (unsigned long) ph->memory_size);
			result = PROC_ERR_FORMAT;
			goto done;
		}
		if (ph->offset > size || ph->file_size > size - ph->offset) {
			printf("[proc] Segments: ph[%d] file data out of bounds (offset %lx, file_size %lx, image size %lx)\n", (int) i, (unsigned long) ph->offset, (unsigned long) ph->file_size, (unsigned long) size);
			result = PROC_ERR_FORMAT;
			goto done;
		}
		if (ph->virtual_address < USER_VIRTUAL_BASE || ph->virtual_address >= USER_MMAP_BASE || ph->memory_size > USER_MMAP_BASE - ph->virtual_address) {
			printf("[proc] Segments: ph[%d] vaddr %lx (size %lx) outside user range [%lx, %lx)\n", (int) i, (unsigned long) ph->virtual_address, (unsigned long) ph->memory_size, (unsigned long) USER_VIRTUAL_BASE, (unsigned long) USER_MMAP_BASE);
			result = PROC_ERR_FORMAT;
			goto done;
		}

		const uint32_t pf = ph->flags_raw;
		if ((pf & ELF_PF_W) && (pf & ELF_PF_X)) {
			printf("[proc] Segments: ph[%d] is writable and executable (flags %x), refused by W^X\n", (int) i, (unsigned) pf);
			result = PROC_ERR_FORMAT;
			goto done;
		}

		uint32_t prot = VMM_PROT_READ; // x86 can't do execute-only or write-only anyway
		if (pf & ELF_PF_W) prot |= VMM_PROT_WRITE;
		if (pf & ELF_PF_X) prot |= VMM_PROT_EXEC;

		const uintptr_t start = ALIGN_DOWN((uintptr_t) ph->virtual_address, PAGE_SIZE);
		const uintptr_t end = ALIGN_UP((uintptr_t) (ph->virtual_address + ph->memory_size), PAGE_SIZE);

		// Two segments sharing a page can't have different permissions.
		// Easiest way is to link with -z separate-code -z max-page-size=4096.
		if (start < prev_end) {
			printf(
				"[proc] Segments: ph[%d] page range starts at %lx but previous segment ended at %lx (overlap or not ascending. link with -z separate-code -z max-page-size=4096)\n",
				(int) i,
				(unsigned long) start,
				(unsigned long) prev_end
			);
			result = PROC_ERR_FORMAT;
			goto done;
		}
		prev_end = end;

		intptr_t r = vmm_mmap(as, start, end - start, VMM_PROT_READ | VMM_PROT_WRITE, VMM_MAP_FIXED_NOREPLACE);
		if (r < 0) {
			printf("[proc] Segments: ph[%d] vmm_mmap(%lx, %lx) failed, code %d\n", (int) i, (unsigned long) start, (unsigned long) (end - start), (int) r);
			result = r == VMM_ENOMEM ? PROC_ERR_NOMEM : PROC_ERR_FORMAT;
			goto done;
		}

		// Only the file-backed part is copied. The rest of the mapping (.bss) is demand-zero.
		if (ph->file_size) {
			proc_status cst = copy_segment_data(as, fd, (uintptr_t) ph->virtual_address, ph->offset, ph->file_size, chunk);
			if (cst != PROC_OK) {
				printf("[proc] Segments: ph[%d] copying %lx bytes of file data failed (status %d)\n", (int) i, (unsigned long) ph->file_size, (int) cst);
				result = cst;
				goto done;
			}
		}

		if (prot != (VMM_PROT_READ | VMM_PROT_WRITE) && vmm_mprotect(as, start, end - start, prot) != VMM_OK) {
			printf("[proc] Segments: ph[%d] vmm_mprotect(%lx, %lx, prot %x) failed\n", (int) i, (unsigned long) start, (unsigned long) (end - start), (unsigned) prot);
			result = PROC_ERR_NOMEM;
			goto done;
		}

		if ((pf & ELF_PF_X) && entry >= ph->virtual_address && entry < ph->virtual_address + ph->memory_size) entry_ok = true;
	}

	if (!entry_ok) { // no segments, or the entry point isn't inside executable code
		printf("[proc] Segments: entry point %lx is not inside any executable PT_LOAD segment (or there were no loadable segments)\n", (unsigned long) entry);
		result = PROC_ERR_FORMAT;
		goto done;
	}

	*out_entry = (uintptr_t) entry;
	result = PROC_OK;

done:
	kfree(chunk);
	return result;
}

/**
 * @brief Maps the stack and writes the initial frame for the SysV ABI
 *
 *   sp ->  argc
 *          argv[0] .. argv[argc-1]
 *          NULL
 *          NULL                      (empty envp)
 *          AT_NULL, 0                (empty auxv)
 *          ... argument strings ...
 *   USER_STACK_TOP
 *
 * rsp must be 16-byte aligned at _start, which is why sp is aligned down after the frame size is subtracted.
 */
static proc_status build_user_stack(address_space_t* as, int argc, char** argv, uintptr_t* out_sp) {
	const uintptr_t stack_lo = USER_STACK_TOP - PROC_STACK_SIZE;

	intptr_t r = vmm_mmap(as, stack_lo, PROC_STACK_SIZE, VMM_PROT_READ | VMM_PROT_WRITE, VMM_MAP_FIXED_NOREPLACE | VMM_MAP_GROWSDOWN);
	if (r < 0) {
		printf("[proc] stack: vmm_mmap(%lx, %lx) failed, code %d\n", (unsigned long) stack_lo, (unsigned long) PROC_STACK_SIZE, (int) r);
		return r == VMM_ENOMEM ? PROC_ERR_NOMEM : PROC_ERR_FORMAT;
	}

	const size_t words = (size_t) argc + 5;
	uint64_t* frame = kcalloc(words, sizeof(uint64_t));
	if (!frame) {
		printf("[proc] stack: kcalloc for %lu-word initial frame failed\n", (unsigned long) words);
		return PROC_ERR_NOMEM;
	}

	proc_status result = PROC_ERR_NOMEM;
	uintptr_t str = USER_STACK_TOP;

	frame[0] = (uint64_t) argc;
	for (int i = argc - 1; i >= 0; i--) {
		size_t n = strlen(argv[i]) + 1;
		str -= n;
		if (str < stack_lo + PAGE_SIZE) {
			printf("[proc] stack: argv[%d] strings don't fit in the stack\n", i);
			result = PROC_ERR_LIMIT;
			goto done;
		}
		if (vmm_write_address_space(as, str, argv[i], n) != VMM_OK) {
			printf("[proc] stack: vmm_write_address_space for argv[%d] at %lx failed\n", i, (unsigned long) str);
			goto done;
		}
		frame[1 + i] = str;
	}
	// frame[1 + argc] (argv terminator), the envp terminator and the AT_NULL pair are already zero from kcalloc

	uintptr_t sp = ALIGN_DOWN(ALIGN_DOWN(str, 16) - words * sizeof(uint64_t), 16);
	if (sp < stack_lo + PAGE_SIZE) {
		printf("[proc] stack: initial frame doesn't fit (sp would be %lx, limit %lx)\n", (unsigned long) sp, (unsigned long) (stack_lo + PAGE_SIZE));
		result = PROC_ERR_LIMIT;
		goto done;
	}
	if (vmm_write_address_space(as, sp, frame, words * sizeof(uint64_t)) != VMM_OK) {
		printf("[proc] stack: vmm_write_address_space for initial frame at %lx failed\n", (unsigned long) sp);
		goto done;
	}

	*out_sp = sp;
	result = PROC_OK;

done:
	kfree(frame);
	return result;
}

/**
 * @brief Loads the ELF at @p path and starts it as a user task.
 *
 * The new task is a child of the caller, so task_wait(*out_id, &info) collects its exit status.
 * @param argv Copied, so it only has to stay valid for the duration of the call.
 * @return PROC_OK and the task id in *out_id, or a PROC_ERR_* code.
 */
proc_status proc_spawn(const char* path, int argc, char** argv, task_id_t* out_id) {
	if (!path || argc < 0 || (argc > 0 && !argv) || !out_id) {
		printf("[proc] spawn: invalid arguments (path=%p, argc=%d, argv=%p, out_id=%p)\n", (const void*) path, argc, (void*) argv, (void*) out_id);
		return PROC_ERR_FORMAT;
	}

	size_t argv_bytes = ((size_t) argc + 1) * sizeof(char*);
	for (int i = 0; i < argc; i++) {
		if (!argv[i]) {
			printf("[proc] spawn: argv[%d] is NULL\n", i);
			return PROC_ERR_FORMAT;
		}
		argv_bytes += strlen(argv[i]) + 1;
		if (argv_bytes > TASK_ARGV_MAX_BYTES) {
			printf("[proc] spawn: argv too big (%lu bytes, max %lu)\n", (unsigned long) argv_bytes, (unsigned long) TASK_ARGV_MAX_BYTES);
			return PROC_ERR_LIMIT;
		}
	}

	vfs_big_lock();
	bool locked = true;

	VFS_FD fd = VFS_FD_INVALID;
	uint64_t image_size = 0;
	proc_status st = open_image(path, &fd, &image_size);
	if (st != PROC_OK) {
		unlock_vfs(&locked);
		printf("[proc] spawn: could not open '%s' (status %d)\n", path, (int) st);
		return st;
	}

	// Reads only the headers (and section names) from the file, not the whole image
	elf_file_t elf;
	if (!elf_read_file_vfs(fd, image_size, &elf)) {
		printf("[proc] spawn: elf_read_file_vfs rejected '%s' (%lu bytes), not a valid ELF\n", path, (unsigned long) image_size);
		VFS_Close(fd);
		unlock_vfs(&locked);
		return PROC_ERR_FORMAT;
	}

	address_space_t* as = NULL;
	user_start_t* start = NULL;
	uintptr_t entry = 0;
	uintptr_t sp = 0;

	if (!elf.header.is_64_bit || !elf.header.is_le || elf.header.instruction_set != ELF_ISA_X86_64 || elf.header.type != ELF_EXECUTABLE) {
		printf("[proc] spawn: unsupported ELF (is_64_bit=%d, is_le=%d, isa=%d, type=%d); need 64-bit LE x86-64 ET_EXEC\n", (int) elf.header.is_64_bit, (int) elf.header.is_le, (int) elf.header.instruction_set, (int) elf.header.type);
		st = PROC_ERR_FORMAT;
		goto fail;
	}

	as = vmm_create_address_space();
	if (!as) {
		printf("[proc] spawn: vmm_create_address_space failed\n");
		st = PROC_ERR_NOMEM;
		goto fail;
	}

	st = map_segments(as, &elf, fd, image_size, &entry);
	if (st != PROC_OK) {
		printf("[proc] spawn: map_segments failed (status %d)\n", (int) st);
		goto fail;
	}

	// Everything the file had to give us is in the address space now
	VFS_Close(fd);
	fd = VFS_FD_INVALID;
	elf_free_file(&elf);
	unlock_vfs(&locked);

	st = build_user_stack(as, argc, argv, &sp);
	if (st != PROC_OK) {
		printf("[proc] spawn: build_user_stack failed (status %d)\n", (int) st);
		goto fail;
	}

	uint64_t dbg[6];
	if (vmm_read_address_space(as, sp, dbg, sizeof dbg) == VMM_OK) {
		printf_serial("[loader] sp=0x%llx: %llu 0x%llx 0x%llx 0x%llx 0x%llx 0x%llx\r\n", (uint64_t) sp, dbg[0], dbg[1], dbg[2], dbg[3], dbg[4], dbg[5]);
	}


	start = kalloc(sizeof *start);
	if (!start) {
		printf("[proc] spawn: kalloc for user_start_t failed\n");
		st = PROC_ERR_NOMEM;
		goto fail;
	}
	start->entry = entry;
	start->sp = sp;
	start->as = as;

	const char* name = strrchr(path, '/');
	name = name ? name + 1 : path;

	task_create_info_t info = TASK_INFO(name, user_task_entry, start);
	info.flags |= TASK_CREATE_OWN_ARG; // the scheduler frees `start` when the task is destroyed
	info.as = as; // and destroys the address space
	info.fd_mode = FD_INHERIT_CONSOLE;

	task_id_t id = task_create(&info);
	if (id == TASK_ID_INVALID) {
		printf("[proc] spawn: task_create('%s') returned TASK_ID_INVALID\n", name);
		st = PROC_ERR_NOMEM;
		goto fail;
	}

	*out_id = id;
	return PROC_OK;

fail:
	if (start) {
		kfree(start);
	}
	if (as) {
		vmm_destroy_address_space(as);
	}
	if (fd != VFS_FD_INVALID) {
		VFS_Close(fd);
	}
	elf_free_file(&elf); // safe on an already-freed or zeroed elf
	unlock_vfs(&locked);
	return st;
}


#include <terminal/terminal.h>

const ws_command_argument_t proc_cli_args[] = {
	{WS_ARG_TYPE_FLAG, false, "silent", "s", "Don't print the task id / exit summary."},
	{WS_ARG_TYPE_FLAG, false, "background", "b", "Don't wait for the program to exit."},
	{WS_ARG_TYPE_FLAG, false, "exit-code", "x", "Return the program's exit status as the command's result."},
	{WS_ARG_TYPE_GENERIC, true, "path", NULL, "Absolute path to the file to load."},
	{WS_ARG_TYPE_GENERIC, false, "argv", NULL, "argv to be passed to the spawned program."},
};
const size_t proc_cli_args_count = sizeof(proc_cli_args) / sizeof(proc_cli_args[0]);

static const char* exit_reason_str(int reason) {
	switch (reason) {
		case TASK_EXIT_NONE:   return "NONE";
		case TASK_EXIT_NORMAL: return "NORMAL";
		case TASK_EXIT_KILLED: return "KILLED";
		case TASK_EXIT_FAULT:  return "FAULT";
		default:               return "UNKNOWN";
	}
}

int proc(int argc, char** argv) {
	// Every proc option is a value-less flag, so the first argument that doesn't start with '-' is the path
	// anything after the path isn't included in our search
	int first = 1;
	while (first < argc && argv[first] && argv[first][0] == '-' && argv[first][1] != '\0') first++;

	ws_context_t* ctx = ws_getCurrentContext();
	int parse_argc = first < argc ? first + 1 : argc;
	if (!ctx || !ws_parse_args(ctx, parse_argc, argv)) {
		return 0; // ws_parse_args already printed what was wrong
	}

	if (first >= argc || !argv[first] || argv[first][0] == '\0') {
		printf("usage: proc [options] <path> [args...]\r\n");
		return 0;
	}

	const bool silent = ws_get_flag(ctx, "silent");
	const bool background = ws_get_flag(ctx, "background");
	const bool want_code = ws_get_flag(ctx, "exit-code");

	if (background && want_code) {
		printf("--exit-code makes no sense together with --background\r\n");
		return 0;
	}

	char path[VFS_PATH_MAX];
	if (!filesystem_resolve_path(ws_getCWD(), argv[first], path, sizeof path)) {
		printf("Could not resolve path '%s'\r\n", argv[first]);
		return 0;
	}

	task_id_t t_id;

	// The program sees: argv[0] = the path as typed, argv[1..] = whatever followed it
	proc_status status = proc_spawn(path, argc - first, argv + first, &t_id);
	if (status != PROC_OK) {
		printf("Failed to spawn '%s', status %d\n", path, (int) status);
		return status;
	}

	if (background) {
		if (!silent) printf("Started task t_id: %d\n", t_id);
		return 0;
	}

	task_exit_info_t out;
	task_wait(t_id, &out);

	if (!silent) {
		printf("Created new task as t_id: %d\n", t_id);
		printf("Exit reason: %s\n", exit_reason_str(out.reason));
		printf("Exit status: %d\n", out.status);
	}

	return want_code ? out.status : 0;
}