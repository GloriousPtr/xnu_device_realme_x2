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

int vgpu_open(void) { return msm_open(); }
int vgpu_close(int fd) { return msm_close(fd); }
bool vgpu_is_fd(int fd) { return msm_is_fd(fd); }
const char *vgpu_backend_name(void) { return msm_backend_name(); }

void vgpu_counters(uint64_t calls[VGPU_SEL_COUNT], uint64_t *jobs)
{
	memset(calls, 0, sizeof(uint64_t) * VGPU_SEL_COUNT);
	*jobs = 0;
}

int drmSurfacePromiseXNU(int fd, const uint32_t *surface_ids, uint32_t count, uint32_t timeout_ms, uint32_t *handle)
{ (void)fd; (void)surface_ids; (void)count; (void)timeout_ms; (void)handle; return -ENOSYS; }
int drmSyncobjCopyXNU(int fd, uint32_t dst, uint32_t src) { (void)fd; (void)dst; (void)src; return -ENOSYS; }
int drmSyncobjReleaseXNU(int fd, uint32_t handle) { (void)fd; (void)handle; return -ENOSYS; }

#define VMG_SURF_FD_TAG 0x40000000

int vmg_drm_surface_fd(int device_fd, uint32_t surface_id, unsigned plane)
{
	(void)device_fd;
	if (!surface_id || surface_id > 0x00ffffffu || plane > 15u) return -1;
	return (int)(VMG_SURF_FD_TAG | ((plane & 0xfu) << 24) | (surface_id & 0x00ffffffu));
}

int vmg_drm_bo_fd(int device_fd, uint32_t handle) { (void)device_fd; (void)handle; return -1; }

void vmg_drm_surface_fd_close(int fd)
{
	if (fd >= 0 && !(fd & VMG_SURF_FD_TAG)) close(fd);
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
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sa.sa_sigaction = msm_crash;
	sa.sa_flags = SA_SIGINFO | SA_RESETHAND;
	sigaction(SIGSEGV, &sa, NULL);
	sigaction(SIGBUS, &sa, NULL);
	sigaction(SIGABRT, &sa, NULL);
}
