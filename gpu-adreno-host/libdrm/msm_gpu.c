#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "msm_gpu.h"

#define MAX_CONN 16
#define MAX_MAP  16384
#define MSM_MAX_HANDLE 2048u   /* the kernel's SG_MAX_BO */

// A connection is found by the identity (device, inode) of its file, not by the fd number: Mesa dup()s the fd it is given
// (fd_device_new_dup), and the copy has to find the same connection.
static struct { dev_t dev; ino_t ino; void *conn; const struct msm_backend *be; uint8_t wc[MSM_MAX_HANDLE / 8 + 1]; } g_conn[MAX_CONN];
static struct { void *addr; size_t size; uint64_t handle; dev_t dev; ino_t ino; } g_map[MAX_MAP];
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static const struct msm_backend *g_backend = &msm_backend_iokit;

void msm_set_backend(const struct msm_backend *backend) { g_backend = backend ? backend : &msm_backend_iokit; }
const char *msm_backend_name(void) { return g_backend->name; }

// A real fd with an inode of its own (an unlinked temporary file; /dev/null would give every connection the same identity).
static int open_anon(struct stat *st)
{
	char buf[256];
	const char *tmp = getenv("TMPDIR");
	snprintf(buf, sizeof buf, "%s/msm-dev-XXXXXX", tmp ? tmp : "/tmp");
	int fd = mkstemp(buf);
	if (fd < 0) {
		snprintf(buf, sizeof buf, "/tmp/msm-dev-XXXXXX");
		fd = mkstemp(buf);
	}
	if (fd < 0) return -errno;
	unlink(buf);
	fcntl(fd, F_SETFD, FD_CLOEXEC);
	if (fstat(fd, st) < 0) { int e = errno; close(fd); return -e; }
	return fd;
}

int msm_open(void)
{
	struct stat st;
	int fd = open_anon(&st);
	if (fd < 0) return fd;
	void *conn = NULL;
	int r = g_backend->open(&conn);
	if (r) { close(fd); return r; }
	pthread_mutex_lock(&g_lock);
	for (int i = 0; i < MAX_CONN; i++) {
		if (!g_conn[i].be) {
			g_conn[i].dev = st.st_dev; g_conn[i].ino = st.st_ino; g_conn[i].conn = conn; g_conn[i].be = g_backend;
			memset(g_conn[i].wc, 0, sizeof g_conn[i].wc);
			pthread_mutex_unlock(&g_lock);
			return fd;
		}
	}
	pthread_mutex_unlock(&g_lock);
	g_backend->close(conn);
	close(fd);
	return -EMFILE;
}

static int find_id(dev_t dev, ino_t ino)
{
	for (int i = 0; i < MAX_CONN; i++) if (g_conn[i].be && g_conn[i].dev == dev && g_conn[i].ino == ino) return i;
	return -1;
}

static int find(int fd)
{
	struct stat st;
	if (fd < 0 || fstat(fd, &st) < 0) return -1;
	return find_id(st.st_dev, st.st_ino);
}

bool msm_is_fd(int fd)
{
	pthread_mutex_lock(&g_lock);
	bool r = find(fd) >= 0;
	pthread_mutex_unlock(&g_lock);
	return r;
}

void msm_note_bo(int fd, uint32_t handle, bool wc)
{
	if (handle == 0 || handle > MSM_MAX_HANDLE) return;
	pthread_mutex_lock(&g_lock);
	int i = find(fd);
	if (i >= 0) {
		if (wc)
			g_conn[i].wc[handle >> 3] |= (uint8_t)(1u << (handle & 7));
		else
			g_conn[i].wc[handle >> 3] &= (uint8_t)~(1u << (handle & 7));
	}
	pthread_mutex_unlock(&g_lock);
}

bool msm_bo_is_wc(int fd, uint32_t handle)
{
	if (handle == 0 || handle > MSM_MAX_HANDLE)
		return false;
	pthread_mutex_lock(&g_lock);
	int i = find(fd);
	bool r = i >= 0 && ((g_conn[i].wc[handle >> 3] >> (handle & 7)) & 1u);
	pthread_mutex_unlock(&g_lock);
	return r;
}

int msm_close(int fd)
{
	pthread_mutex_lock(&g_lock);
	int i = find(fd);
	if (i < 0) { pthread_mutex_unlock(&g_lock); return -EBADF; }
	void *conn = g_conn[i].conn;
	const struct msm_backend *be = g_conn[i].be;
	g_conn[i].be = NULL;
	pthread_mutex_unlock(&g_lock);
	be->close(conn);
	return close(fd) ? -errno : 0;
}

int msm_call(int fd, uint32_t selector, const void *in, size_t insz, void *out, size_t outsz)
{
	pthread_mutex_lock(&g_lock);
	int i = find(fd);
	void *conn = i >= 0 ? g_conn[i].conn : NULL;
	const struct msm_backend *be = i >= 0 ? g_conn[i].be : NULL;
	pthread_mutex_unlock(&g_lock);
	return be ? be->call(conn, selector, in, insz, out, outsz) : -EBADF;
}

int msm_call_scalar(int fd, uint32_t selector, const uint64_t *in, uint32_t n)
{
	pthread_mutex_lock(&g_lock);
	int i = find(fd);
	void *conn = i >= 0 ? g_conn[i].conn : NULL;
	const struct msm_backend *be = i >= 0 ? g_conn[i].be : NULL;
	pthread_mutex_unlock(&g_lock);
	return be ? be->call_scalar(conn, selector, in, n) : -EBADF;
}

void *msm_map(int fd, uint64_t handle, size_t size)
{
	pthread_mutex_lock(&g_lock);
	int i = find(fd);
	void *conn = i >= 0 ? g_conn[i].conn : NULL;
	const struct msm_backend *be = i >= 0 ? g_conn[i].be : NULL;
	bool wc = i >= 0 && handle >= 1 && handle <= MSM_MAX_HANDLE && ((g_conn[i].wc[handle >> 3] >> (handle & 7)) & 1u);
	if (wc) {
		static int n;
		if (n++ < 8)
			fprintf(stderr, "VMG: map handle %llu size %zu write-combined\n", (unsigned long long)handle, size);
	}
	pthread_mutex_unlock(&g_lock);
	if (!be) { errno = EBADF; return NULL; }
	void *a = be->map(conn, handle, size, wc);
	if (!a) { if (!errno) errno = ENOMEM; return NULL; }
	pthread_mutex_lock(&g_lock);
	for (int k = 0; k < MAX_MAP; k++) {
		if (!g_map[k].addr) {
			struct stat st;
			if (fstat(fd, &st) < 0) { st.st_dev = 0; st.st_ino = 0; }
			g_map[k].addr = a; g_map[k].size = size; g_map[k].handle = handle; g_map[k].dev = st.st_dev; g_map[k].ino = st.st_ino;
			pthread_mutex_unlock(&g_lock);
			return a;
		}
	}
	pthread_mutex_unlock(&g_lock);
	be->unmap(conn, handle, a, size);
	errno = ENOMEM;
	return NULL;
}

int msm_unmap(void *addr, size_t size)
{
	(void)size;
	pthread_mutex_lock(&g_lock);
	for (int k = 0; k < MAX_MAP; k++) {
		if (g_map[k].addr == addr) {
			int i = find_id(g_map[k].dev, g_map[k].ino);
			void *conn = i >= 0 ? g_conn[i].conn : NULL;
			const struct msm_backend *be = i >= 0 ? g_conn[i].be : NULL;
			uint64_t h = g_map[k].handle;
			size_t sz = g_map[k].size;
			g_map[k].addr = NULL;
			pthread_mutex_unlock(&g_lock);
			return be ? be->unmap(conn, h, addr, sz) : -EBADF;
		}
	}
	pthread_mutex_unlock(&g_lock);
	return -EINVAL;
}

size_t msm_mappings(void)
{
	size_t n = 0;
	pthread_mutex_lock(&g_lock);
	for (int k = 0; k < MAX_MAP; k++) if (g_map[k].addr) n++;
	pthread_mutex_unlock(&g_lock);
	return n;
}



#ifdef __APPLE__
#include <IOKit/IOKitLib.h>

static int io_errno(kern_return_t kr)
{
	switch (kr) {
	case kIOReturnSuccess:     return 0;
	case kIOReturnNoMemory:    return ENOMEM;
	case kIOReturnBadArgument: return EINVAL;
	case kIOReturnNotReady:    return ENXIO;
	case kIOReturnBusy:        return EBUSY;
	case kIOReturnTimeout:     return ETIMEDOUT;
	case kIOReturnUnsupported: return ENOSYS;
	default:                   return EIO;
	}
}

static int io_open(void **conn)
{
	io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("SweetGPU"));
	if (!s) return -ENODEV;
	io_connect_t c = 0;
	kern_return_t kr = IOServiceOpen(s, mach_task_self(), 0x76677075u, &c);
	IOObjectRelease(s);
	if (kr) return -ENODEV;
	*conn = (void *)(uintptr_t)c;
	return 0;
}

static void io_close(void *conn) { IOServiceClose((io_connect_t)(uintptr_t)conn); }

static int io_call(void *conn, uint32_t sel, const void *in, size_t insz, void *out, size_t outsz)
{
	size_t o = outsz;
	return -io_errno(IOConnectCallStructMethod((io_connect_t)(uintptr_t)conn, sel, in, insz, out, out ? &o : NULL));
}

static int io_call_scalar(void *conn, uint32_t sel, const uint64_t *in, uint32_t n)
{
	return -io_errno(IOConnectCallScalarMethod((io_connect_t)(uintptr_t)conn, sel, in, n, NULL, NULL));
}

static void *io_map(void *conn, uint64_t handle, size_t size, bool wc)
{
	mach_vm_address_t a = 0;
	mach_vm_size_t len = size;
	kern_return_t kr = IOConnectMapMemory64((io_connect_t)(uintptr_t)conn, (uint32_t)handle, mach_task_self(), &a, &len, kIOMapAnywhere | (wc ? kIOMapWriteCombineCache : 0));
	if (kr) { errno = io_errno(kr); return NULL; }
	return (void *)(uintptr_t)a;
}

static int io_unmap(void *conn, uint64_t handle, void *addr, size_t size)
{
	(void)size;
	return -io_errno(IOConnectUnmapMemory64((io_connect_t)(uintptr_t)conn, (uint32_t)handle, mach_task_self(), (mach_vm_address_t)(uintptr_t)addr));
}

const struct msm_backend msm_backend_iokit = { "iokit", io_open, io_close, io_call, io_call_scalar, io_map, io_unmap };
#else
static int no_open(void **c) { (void)c; return -ENODEV; }
static void no_close(void *c) { (void)c; }
static int no_call(void *c, uint32_t s, const void *i, size_t is, void *o, size_t os) { (void)c; (void)s; (void)i; (void)is; (void)o; (void)os; return -ENODEV; }
static int no_scalar(void *c, uint32_t s, const uint64_t *i, uint32_t n) { (void)c; (void)s; (void)i; (void)n; return -ENODEV; }
static void *no_map(void *c, uint64_t h, size_t s, bool wc) { (void)c; (void)h; (void)s; (void)wc; errno = ENODEV; return NULL; }
static int no_unmap(void *c, uint64_t h, void *a, size_t s) { (void)c; (void)h; (void)a; (void)s; return -ENODEV; }
const struct msm_backend msm_backend_iokit = { "none", no_open, no_close, no_call, no_scalar, no_map, no_unmap };
#endif
