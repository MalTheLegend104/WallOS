#include <filesystem/vfs.h>
#include <memory/kernel_alloc.h>
#include <memory/virtual_mem.h>
#include <stddef.h>
#include <stdint.h>
#include <syscall/syscall.h>
#include <syscall/syscall_returns.h>

#include <drivers/serial.h>

// In theory we support file based mappings
// I don't have a per-process FD table yet
// this is a problem for when I actually need it
int proc_fd_to_vfs(int fd, VFS_FD* out) {
	(void) fd;
	(void) out;
	printf_serial("\r\n[SYSCALL] PROC_FS_TO_VFS CALLED. NOT IMPL.\r\n");
	return -1;
}

// ------------------------------------------------------------------------------------------------
// Helpers
// ------------------------------------------------------------------------------------------------

static int vmm_status(intptr_t rc) {
	switch (rc) {
		case VMM_OK:     return 0;
		case VMM_ENOMEM: return E_NOMEM;
		case VMM_EACCES: return E_ACCESS;
		case VMM_EFAULT: return E_FAULT;
		case VMM_EEXIST: return E_EXIST;
		default:         return E_INVALID;
	}
}

// The address space of the calling user task. NULL if we were called from a kernel task, which has no user mappings to edit.
static address_space_t* user_as(void) {
	address_space_t* as = vmm_current_address_space();
	return as == vmm_kernel_address_space() ? NULL : as;
}

static int translate_prot(int prot, uint32_t* out) {
	if (prot & ~(WALL_PROT_READ | WALL_PROT_WRITE | WALL_PROT_EXEC)) {
		return E_INVALID;
	}
	uint32_t p = VMM_PROT_NONE;
	if (prot & WALL_PROT_READ) {
		p |= VMM_PROT_READ;
	}
	if (prot & WALL_PROT_WRITE) {
		p |= VMM_PROT_WRITE;
	}
	if (prot & WALL_PROT_EXEC) {
		p |= VMM_PROT_EXEC;
	}
	*out = p;
	return 0;
}

// Anything not listed is refused rather than silently ignored
// Something that relies on a flag we don't have finds out immediately
// It's very easy to get disjoint between the kernel and the libc if we aren't careful
// I'm bad about making consistent APIs
static int translate_flags(int flags, uint32_t* out, bool* anon) {
	const int known = WALL_MAP_SHARED | WALL_MAP_PRIVATE | WALL_MAP_FIXED | WALL_MAP_ANONYMOUS | WALL_MAP_GROWSDOWN | WALL_MAP_NORESERVE | WALL_MAP_POPULATE | WALL_MAP_STACK | WALL_MAP_HUGETLB | WALL_MAP_FIXED_NOREPLACE;
	if (flags & ~known) {
		return E_INVALID;
	}

	// Exactly one of shared / private
	bool shared = flags & WALL_MAP_SHARED;
	bool priv = flags & WALL_MAP_PRIVATE;
	if (shared == priv) {
		return E_INVALID;
	}
	if (shared) {
		// The VMM only shares pages through a backing object (vmm_mmap_backed), and there is no shared memory object yet
		return E_NOTIMPL;
	}

	uint32_t v = 0;
	if (flags & WALL_MAP_FIXED) {
		v |= VMM_MAP_FIXED;
	}
	if (flags & WALL_MAP_FIXED_NOREPLACE) {
		v |= VMM_MAP_FIXED_NOREPLACE;
	}
	if (flags & WALL_MAP_GROWSDOWN) {
		v |= VMM_MAP_GROWSDOWN;
	}
	if (flags & WALL_MAP_POPULATE) {
		v |= VMM_MAP_POPULATE;
	}
	if (flags & WALL_MAP_HUGETLB) {
		v |= VMM_MAP_HUGE;
	}

	*out = v;
	*anon = flags & WALL_MAP_ANONYMOUS;
	return 0;
}

// What the VMM actually reserves for a request, so an undo unmaps the whole thing
static size_t mapped_len(size_t len, uint32_t vflags) {
	size_t gran = (vflags & VMM_MAP_HUGE) ? PAGE_2MB_SIZE : PAGE_4KB_SIZE;
	return (len + gran - 1) & ~(gran - 1);
}

// ------------------------------------------------------------------------------------------------
// File-backed mappings
// ------------------------------------------------------------------------------------------------

/* The VMM's fault hook runs with interrupts off and can't block, and a VFS read can do disk IO, so file mappings are filled eagerly instead. */
static int fill_from_file(address_space_t* as, uintptr_t dst, size_t len, VFS_FD fd, uint64_t off) {
	uint8_t* buf = kalloc(PAGE_4KB_SIZE);
	if (!buf) {
		return E_NOMEM;
	}

	// mmap must not move the file position the process sees, so put it back afterwards
	uint64_t saved = 0;
	if (VFS_Seek(fd, 0, VFS_SEEK_CUR, &saved) != VFS_OK) {
		kfree(buf);
		return E_IO; // this filesystem can't seek, so it can't be mapped
	}
	if (VFS_Seek(fd, (int64_t) off, VFS_SEEK_SET, NULL) != VFS_OK) {
		VFS_Seek(fd, (int64_t) saved, VFS_SEEK_SET, NULL);
		kfree(buf);
		return E_IO;
	}

	int err = 0;
	size_t done = 0;
	while (done < len) {
		size_t want = len - done < PAGE_4KB_SIZE ? len - done : PAGE_4KB_SIZE;
		size_t got = 0;
		if (VFS_Read(fd, buf, want, &got) != VFS_OK) {
			err = E_IO;
			break;
		}
		if (got == 0) {
			break; // EOF, the rest stays zero
		}
		int rc = vmm_write_address_space(as, dst + done, buf, got);
		if (rc != VMM_OK) {
			err = vmm_status(rc);
			break;
		}
		done += got;
	}

	VFS_Seek(fd, (int64_t) saved, VFS_SEEK_SET, NULL);
	kfree(buf);
	return err;
}

static int map_file(address_space_t* as, const mmap_args_t* a, uint32_t prot, uint32_t vflags, intptr_t* out) {
	if (vflags & (VMM_MAP_HUGE | VMM_MAP_GROWSDOWN)) {
		return E_INVALID;
	}
	if (a->fd < 0 || a->off < 0 || (a->off & (PAGE_4KB_SIZE - 1))) {
		return E_INVALID;
	}

	VFS_FD vfd;
	if (proc_fd_to_vfs(a->fd, &vfd) != 0) {
		return E_BADF;
	}

	// Map RW so we are allowed to fill it
	// RW+X in one step is refused, so we mprotect after
	// The pages are touched by the fill anyway, so POPULATE has nothing left to do here
	intptr_t base = vmm_mmap(as, (uintptr_t) a->hint, (size_t) a->len, VMM_PROT_READ | VMM_PROT_WRITE, vflags & ~VMM_MAP_POPULATE);
	if (base < 0) {
		return vmm_status(base);
	}

	int err = fill_from_file(as, (uintptr_t) base, (size_t) a->len, vfd, (uint64_t) a->off);
	if (!err && prot != (VMM_PROT_READ | VMM_PROT_WRITE)) {
		err = vmm_status(vmm_mprotect(as, (uintptr_t) base, (size_t) a->len, prot));
	}
	if (err) {
		vmm_munmap(as, (uintptr_t) base, mapped_len((size_t) a->len, vflags));
		return err;
	}

	*out = base;
	return 0;
}

// ------------------------------------------------------------------------------------------------
// Syscalls
// ------------------------------------------------------------------------------------------------

int sys_mmap(arguments_t* args) {
	address_space_t* as = user_as();
	if (!as) {
		return E_INVALID;
	}

	mmap_args_t a;
	if (copy_from_user(&a, (const void*) args->arg0, sizeof a)) {
		return E_FAULT;
	}
	if (a.len == 0) {
		return E_INVALID;
	}

	uint32_t prot;
	uint32_t vflags;
	bool anon = false;
	int err = translate_prot(a.prot, &prot);
	if (!err) {
		err = translate_flags(a.flags, &vflags, &anon);
	}
	if (err) {
		return err;
	}

	intptr_t addr;
	if (anon) {
		addr = vmm_mmap(as, (uintptr_t) a.hint, (size_t) a.len, prot, vflags);
		if (addr < 0) {
			return vmm_status(addr);
		}
	} else {
		err = map_file(as, &a, prot, vflags, &addr);
		if (err) {
			return err;
		}
	}

	// The result goes back through the user struct, and only on success.
	// If that write fails (the struct vanished under us) the caller can never learn the address, so undo the mapping.
	uint64_t result = (uint64_t) addr;
	if (copy_to_user((void*) ((uintptr_t) args->arg0 + offsetof(mmap_args_t, result)), &result, sizeof result)) {
		vmm_munmap(as, (uintptr_t) addr, mapped_len((size_t) a.len, vflags));
		return E_FAULT;
	}
	return 0;
}

int sys_munmap(arguments_t* args) {
	address_space_t* as = user_as();
	if (!as) {
		return E_INVALID;
	}
	// Like POSIX, unmapping a range with nothing in it is fine
	return vmm_status(vmm_munmap(as, (uintptr_t) args->arg0, (size_t) args->arg1));
}

int sys_mprotect(arguments_t* args) {
	address_space_t* as = user_as();
	if (!as) {
		return E_INVALID;
	}
	uint32_t prot;
	int err = translate_prot((int) args->arg2, &prot);
	if (err) {
		return err;
	}
	return vmm_status(vmm_mprotect(as, (uintptr_t) args->arg0, (size_t) args->arg1, prot));
}