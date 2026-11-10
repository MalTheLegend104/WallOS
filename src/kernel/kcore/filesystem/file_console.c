#include <drivers/serial.h>
#include <input/input_text.h>
#include <stdio.h>
#include <string.h>

#include <filesystem/file.h>
#include <syscall/syscall_returns.h>


// ------------------------------------------------------------------------------------------------
// Console
// ------------------------------------------------------------------------------------------------
static void console_emit(const char* s, size_t n) {
	for (size_t i = 0; i < n; i++) {
		// TODO: This really shouldn't be just a printf wrapper
		// printf has some more protections than any version of putc we have
		printf("%c", s[i]);
	}
}

static int console_write(file_t* f, const void* kbuf, size_t n, size_t* put) {
	(void) f;
	console_emit(kbuf, n);
	*put = n;
	return 0;
}

static int console_read(file_t* f, void* kbuf, size_t n, size_t* got) {
	(void) f;
	(void) kbuf;
	(void) n;

	// TODO: actually hook this up. i was too lazy to deal with it when writing this
	// need to figure out how to handle input across different programs
	// need to deal with FILE_NONBLOCK (which the input handler already does)

	*got = 0;
	return 0;
}

static int console_isatty(file_t* f) {
	(void) f;
	return 1;
}

static void console_release(file_t* f) {
	// this in theory should never run
	// the kernel maintains a reference meaning something *very* wrong happened if we get here
	(void) f;
	printf_serial("Console was somehow released...\r\n");
}

static const file_ops_t console_ops = {
	.read = console_read,
	.write = console_write,
	.isatty = console_isatty,
	.release = console_release,
};

static file_t console_file = {
	.ops = &console_ops,
	.refcount = 1, // the kernel keeps a permanent reference
	.flags = FILE_RDWR,
};

file_t* file_console(void) {
	return file_ref(&console_file);
}

// ------------------------------------------------------------------------------------------------
// /dev/null
// ------------------------------------------------------------------------------------------------
// TODO: need to actually make the /dev/ FS for the VFS
static int null_read(file_t* f, void* kbuf, size_t n, size_t* got) {
	(void) f;
	(void) kbuf;
	(void) n;
	*got = 0; /* always EOF */
	return 0;
}

static int null_write(file_t* f, const void* kbuf, size_t n, size_t* put) {
	(void) f;
	(void) kbuf;
	*put = n; /* swallowed */
	return 0;
}

static void null_release(file_t* f) {
	(void) f;
	// same as consoles, this should never get deref'd
	printf_serial("/dev/null was somehow released...\r\n");
}

static const file_ops_t null_ops = {
	.read = null_read,
	.write = null_write,
	.release = null_release,
};

static file_t null_file = {
	.ops = &null_ops,
	.refcount = 1,
	.flags = FILE_RDWR,
};

file_t* file_null(void) {
	return file_ref(&null_file);
}