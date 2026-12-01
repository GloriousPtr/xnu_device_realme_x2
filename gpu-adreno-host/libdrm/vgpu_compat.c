// What the Mali tree's Metal driver still calls (vgpu.h, libdrm-xnu's XNU extensions), served on the msm client (msm_gpu.h).
// The sync/IOSurface extensions have no Adreno counterpart yet: they fail cleanly, and the driver's paths that use
// them are Panfrost-only (dev->panfrost is false).
#include <errno.h>
#include <execinfo.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>
#include "vgpu.h"
#include "msm_gpu.h"
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <stdatomic.h>

struct msm_surf_fd {
	int fd;
	uint32_t surface, plane;
	uint32_t handle;
	bool is_bo;
};
static struct msm_surf_fd g_sf[256];
static pthread_mutex_t g_sf_lock = PTHREAD_MUTEX_INITIALIZER;

int vgpu_open(void) { return msm_open(); }
int vgpu_close(int fd) { return msm_close(fd); }
bool vgpu_is_fd(int fd) { return msm_is_fd(fd); }
const char *vgpu_backend_name(void) { return msm_backend_name(); }

extern _Atomic uint64_t msm_submit_count;
void vgpu_counters(uint64_t calls[VGPU_SEL_COUNT], uint64_t *jobs)
{
	memset(calls, 0, sizeof(uint64_t) * VGPU_SEL_COUNT);
	*jobs = atomic_load_explicit(&msm_submit_count, memory_order_relaxed);
	calls[VGPU_SEL_SUBMIT] = *jobs;
}

int drmSurfacePromiseXNU(int fd, const uint32_t *surface_ids, uint32_t count, uint32_t timeout_ms, uint32_t *handle)
{ (void)fd; (void)surface_ids; (void)count; (void)timeout_ms; (void)handle; return -ENOSYS; }
int drmSyncobjCopyXNU(int fd, uint32_t dst, uint32_t src) { (void)fd; (void)dst; (void)src; return -ENOSYS; }
int drmSyncobjReleaseXNU(int fd, uint32_t handle) { (void)fd; (void)handle; return -ENOSYS; }

int vmg_drm_surface_fd(int device_fd, uint32_t surface_id, unsigned plane) {
	(void)device_fd;
	if (!surface_id || plane > 15u)
		return -1;
	char buf[256];
	const char *tmp = getenv("TMPDIR");
	snprintf(buf, sizeof buf, "%s/msm-surface-XXXXXX", tmp ? tmp : "/tmp");
	int fd = mkstemp(buf);
	if (fd < 0)
		return -1;
	unlink(buf);
	fcntl(fd, F_SETFD, FD_CLOEXEC);
	pthread_mutex_lock(&g_sf_lock);
	unsigned i = 0;
	while (i < 256 && g_sf[i].fd)
		i++;
	if (i < 256)
		g_sf[i] = (struct msm_surf_fd){ fd, surface_id, plane };
	pthread_mutex_unlock(&g_sf_lock);
	if (i == 256) {
		close(fd);
		return -1;
	}
	return fd;
}

bool msm_surface_fd_lookup(int fd, uint32_t *surface, uint32_t *plane, bool *is_bo, uint32_t *bo) {
	bool found = false;
	pthread_mutex_lock(&g_sf_lock);
	for (unsigned i = 0; i < 256; i++) {
		if (g_sf[i].fd == fd) {
			*surface = g_sf[i].surface;
			*plane = g_sf[i].plane;
			*is_bo = g_sf[i].is_bo;
			*bo = g_sf[i].handle;
			found = true;
			break;
		}
	}
	pthread_mutex_unlock(&g_sf_lock);
	return found;
}

int vmg_drm_bo_fd(int device_fd, uint32_t handle)
{
	(void)device_fd;
	int fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	pthread_mutex_lock(&g_sf_lock);
	unsigned i = 0;
	while (i < 256 && g_sf[i].fd)
		i++;
	if (i < 256)
		g_sf[i] = (struct msm_surf_fd){ .fd = fd, .is_bo = true, .handle = handle };
	pthread_mutex_unlock(&g_sf_lock);
	if (i == 256) { close(fd); return -1; }
	return fd;
}

void vmg_drm_surface_fd_close(int fd)
{
	pthread_mutex_lock(&g_sf_lock);
	for (unsigned i = 0; i < 256; i++) {
		if (g_sf[i].fd == fd) {
			g_sf[i].fd = 0;
		}
	}
	pthread_mutex_unlock(&g_sf_lock);
	if (fd >= 0)
		close(fd);
}


// Debug aid: a backtrace with symbol names on stderr (backboardd'"'"'s stderr is in the phone'"'"'s log) when the driver crashes.
// Then the default action runs, so ReportCrash and the kernel'"'"'s CRASH lines still happen. Remove once the crash is found.
static void msm_crash(int sig, siginfo_t *si, void *ctx)
{
	(void)ctx;
	void *bt[40];
	int n = backtrace(bt, 40);
	static const char hdr[] = "VMG: crash backtrace:\n";
	(void)!write(2, hdr, sizeof hdr - 1);
	backtrace_symbols_fd(bt, n, 2);
	(void)si;
	signal(sig, SIG_DFL);
	raise(sig);
}

__attribute__((constructor)) static void msm_install_crash_handler(void)
{
	fprintf(stderr, "VMG: shim built %s %s\n", __DATE__, __TIME__);
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sa.sa_sigaction = msm_crash;
	sa.sa_flags = SA_SIGINFO | SA_RESETHAND;
	sigaction(SIGSEGV, &sa, NULL);
	sigaction(SIGBUS, &sa, NULL);
	sigaction(SIGABRT, &sa, NULL);
}
