import os, re, sys
# Edits the Mali tree's Metal driver sources so they build against freedreno instead of panfrost.
# usage: prepare-driver.py <mapple_gpu_mali checkout>
gpu_dir = sys.argv[1]

# Update vmg_screen.c: use fd_drm_screen_create_renderonly + disable Valhall ISA runtime branch
p_scr = f"{gpu_dir}/driver/vmg_screen.c"
s = open(p_scr).read()
decls = (
    '#include "freedreno/drm/freedreno_drm_public.h"\n'
    'struct renderonly;\n'
    'struct pipe_screen *fd_drm_screen_create_renderonly(int fd, struct renderonly *ro, const struct pipe_screen_config *config);\n'
    'int vgpu_open(void);\n'
    'int vgpu_close(int fd);\n'
    'const char *vgpu_backend_name(void);\n'
    'void panfrost_screen_bo_cache_empty(struct pipe_screen *screen) { (void)screen; }\n'
    'size_t panfrost_screen_bo_cache_bytes(struct pipe_screen *screen) { (void)screen; return 0; }\n'
)
assert '#include "panfrost/pan_public.h"' in s
s = s.replace('#include "panfrost/pan_public.h"', decls, 1)
s = s.replace('if (!which) which = "panfrost";', 'if (!which) which = "freedreno";')
s = re.sub(
    r'if \(!strcmp\(which, "panfrost"\)\) \{.*?g_gpu_product_id = 0x9093;',
    '''if (!strcmp(which, "freedreno") || !strcmp(which, "panfrost")) {
        dev->fd = vgpu_open();
        if (dev->fd < 0) {
            snprintf(error, error_size, "vgpu_open failed (%s back-end): %s", vgpu_backend_name(), strerror(-dev->fd));
            free(dev);
            return NULL;
        }
        static const driOptionDescription freedreno_driconf[] = {
#include "gallium/auxiliary/pipe-loader/driinfo_gallium.h"
#include "gallium/drivers/freedreno/driinfo_freedreno.h"
        };
        static driOptionCache info, options;
        static bool parsed = false;
        if (!parsed) {
            driConfigFileParseParams params = {0};
            params.driverName = "msm";
            driParseOptionInfo(&info, freedreno_driconf, ARRAY_SIZE(freedreno_driconf));
            driParseConfigFiles(&options, &info, &params);
            parsed = true;
        }
        struct pipe_screen_config config = {
            .driver_name_is_inferred = false,
            .options = &options,
            .options_info = &info,
        };
        setenv("FD_MESA_DEBUG", "noubwc", 0);
        setenv("VMG_TRACE_CB", "2", 0);
        setenv("VMG_TRACE_SURF", "1", 0);
        dev->screen = fd_drm_screen_create_renderonly(dev->fd, NULL, &config);
        dev->panfrost = true;''',
    s, count=1, flags=re.S)
s = s.replace('if (dev->panfrost) {\n        vmg_isa_options iopt;', 'if (0) {\n        vmg_isa_options iopt;')
s = s.replace('if (d->fragment && d->fragment->isa_in)', 'if (0 && d->fragment && d->fragment->isa_in)')
open(p_scr, "w").write(s)

# Replace driver/isa/*.c with a single clean stub file
for f in os.listdir(f"{gpu_dir}/driver/isa"):
    if f.endswith(".c"):
        os.remove(f"{gpu_dir}/driver/isa/{f}")
open(f"{gpu_dir}/driver/isa/vmg_isa_stub.c", "w").write("""
#include "vmg_isa.h"
#include "vmg_isa_api.h"
#include <string.h>
const char *const vmg_isa_feature_name[VMG_ISA_FEATURE_COUNT] = { 0 };
void vmg_isa_options_from_env(vmg_isa_options *o) { memset(o, 0, sizeof(*o)); }
void vmg_isa_options_key(const vmg_isa_options *o, char *buf, size_t size) { (void)o; if (size) buf[0] = 0; }
void vmg_isa_get_stats(vmg_isa_stats *out) { memset(out, 0, sizeof(*out)); }
void vmg_isa_counters(uint64_t *a, uint64_t *b, uint64_t *c, char *d, size_t e) { (void)a; (void)b; (void)c; if (d && e) d[0] = 0; }
struct vmg_isa_program *vmg_isa_compile(const vmg_air_input *in, const vmg_isa_options *opt, uint64_t gpu_id, uint32_t attached,
                                        vmg_reflection *refl, struct util_dynarray *pool, char **error) {
    (void)in; (void)opt; (void)gpu_id; (void)attached; (void)refl; (void)pool; (void)error; return NULL;
}
void vmg_isa_program_free(struct vmg_isa_program *p) { (void)p; }
struct nir_shader *vmg_isa_shell(struct vmg_isa_program *p, const struct nir_shader_compiler_options *options, const vmg_reflection *refl) {
    (void)p; (void)options; (void)refl; return NULL;
}
void vmg_isa_install_hooks(void) {}
const char *vmg_isa_program_name(const struct vmg_isa_program *p) { (void)p; return ""; }
int vmg_isa_program_stage(const struct vmg_isa_program *p) { (void)p; return 0; }
uint64_t vmg_isa_program_features(const struct vmg_isa_program *p) { (void)p; return 0; }
const void *vmg_isa_program_binary(const struct vmg_isa_program *p, size_t *size) { (void)p; if (size) *size = 0; return NULL; }
const struct pan_shader_info *vmg_isa_program_info(const struct vmg_isa_program *p) { (void)p; return NULL; }
void *vmg_isa_program_serialize(const struct vmg_isa_program *p, size_t *size) { (void)p; if (size) *size = 0; return NULL; }
struct vmg_isa_program *vmg_isa_program_deserialize(const void *data, size_t size) { (void)data; (void)size; return NULL; }
void vmg_isa_note(bool ok, const char *fn, const char *why, uint64_t us, bool cached) { (void)ok; (void)fn; (void)why; (void)us; (void)cached; }
void vmg_isa_set_input_hook(vmg_isa_input_hook h) { (void)h; }
void vmg_isa_program_set_input(struct vmg_isa_program *p, void *input) { (void)p; (void)input; }
""")


# vmg_exec.c: Panfrost's fence struct (pan_fence.h) is only used to read f->syncobj on a path that needs a promise,
# and promises exist only for Panfrost (vmg_surface_promise returns 0 otherwise). Drop the header.
p_ex = f"{gpu_dir}/driver/vmg_exec.c"
e = open(p_ex).read()
e, n = re.subn(r'#include "panfrost/pan_fence.h"[^\n]*\n', '', e, count=1)
assert n == 1, "pan_fence.h include not found in vmg_exec.c"
assert 'f->syncobj' in e
e = e.replace('f->syncobj', '0u')
promise_line = 'if (!dev->panfrost || !count || count > 16 || drmSurfacePromiseXNU(dev->fd, surface_ids, count, 0, &h)) return 0;'
assert promise_line in e, "vmg_surface_promise check not found in vmg_exec.c"
e = e.replace(promise_line, 'return 0; /* Freedreno fences do not export a raw syncobj handle */', 1)
open(p_ex, "w").write(e)

# Breadcrumbs on stderr (the phone's log shows backboardd's stderr as "|backboardd| ..."): where vmg_device_create gets to.
p_scr = f"{gpu_dir}/driver/vmg_screen.c"
t = open(p_scr).read()
def crumb(after, what, expr=None):
    global t
    assert t.count(after) == 1, "breadcrumb anchor not unique: " + after[:60]
    arg = ', ' + expr if expr else ''
    fmt = ' %p' if expr else ''
    t = t.replace(after, after + '    fprintf(stderr, "VMG: ' + what + fmt + '\\n"' + arg + ');\n', 1)
crumb('        dev->screen = fd_drm_screen_create_renderonly(dev->fd, NULL, &config);\n', 'screen', '(void *)dev->screen')
crumb('    dev->pipe = dev->screen->context_create(dev->screen, NULL, 0);\n', 'context', '(void *)dev->pipe')
crumb('    info->unified_memory = true;\n', 'info filled')
crumb('    dev->sampler_default = dev->pipe->create_sampler_state(dev->pipe, &ss);\n', 'sampler', '(void *)dev->sampler_default')
crumb('    dev->velems_empty = dev->pipe->create_vertex_elements_state(dev->pipe, 0, NULL);\n', 'velems', '(void *)dev->velems_empty')
crumb('    dev->blend_default = dev->pipe->create_blend_state(dev->pipe, &bs);\n', 'blend', '(void *)dev->blend_default')
crumb('    dev->dsa_default = dev->pipe->create_depth_stencil_alpha_state(dev->pipe, &dsa);\n', 'dsa', '(void *)dev->dsa_default')
crumb('        dev->fs_empty = dev->pipe->create_fs_state(dev->pipe, &fs);\n', 'fs_empty', '(void *)dev->fs_empty')
crumb('    dev->raster_dirty = true;\n', 'device ready, vmg_device_create at', '(void *)vmg_device_create')
open(p_scr, "w").write(t)

# Where do the NIR compiler options come from? The translator takes screen->nir_options[stage] (filled by Panfrost);
# if freedreno leaves them NULL, the first NIR build call after nir_builder_init_simple_shader dereferences NULL.
t = open(p_scr).read()
a = '    fprintf(stderr, "VMG: screen %p\\n", (void *)dev->screen);\n'
assert t.count(a) == 1
t = t.replace(a, a + '    fprintf(stderr, "VMG: nir_options VS %p FS %p CS %p\\n", (void *)dev->screen->nir_options[MESA_SHADER_VERTEX], (void *)dev->screen->nir_options[MESA_SHADER_FRAGMENT], (void *)dev->screen->nir_options[MESA_SHADER_COMPUTE]);\n', 1)
open(p_scr, "w").write(t)

t = open(p_scr).read()
anchor = '''            res = dev->screen->resource_from_handle(dev->screen, &templ, &wh, PIPE_HANDLE_USAGE_FRAMEBUFFER_WRITE);
        vmg_drm_surface_fd_close((int)wh.handle);
'''
assert t.count(anchor) == 1, "iosurface import anchor"
trace = '''        {
            static int imp_logged;
            if (imp_logged < 64) {
                imp_logged++;
                fprintf(stderr, "vmg: IOSurface %u plane %u %ux%u '%c%c%c%c' bpr %u mtl %u: %s (texture %ux%u %s, bind 0x%x)\\n",
                        surface_id, plane, sw, sh, sfmt >> 24, (sfmt >> 16) & 0xff, (sfmt >> 8) & 0xff, sfmt & 0xff, wh.stride,
                        d->mtl_format, res ? "imported in place" : "not imported", templ.width0, templ.height0,
                        util_format_short_name(templ.format), templ.bind);
            }
        }
'''
t = t.replace(anchor, anchor + trace, 1)
open(p_scr, "w").write(t)

# Metal guarantees [[color(n)]] reads are coherent in raster order. GL's default fbfetch isn't, which is why Mesa makes this opt-in.
# Mali's tile-buffer reads are coherent by design
p_air = f"{gpu_dir}/driver/vmg_air.c"
t = open(p_air).read()
a = 't->s->info.fs.uses_fbfetch_output = true;\n'
assert t.count(a) == 1
t = t.replace(a, a + 't->s->info.fs.fbfetch_coherent = true;\n', 1)
open(p_air, "w").write(t)
t = open(p_air).read()
a = 'var->data.fb_fetch_output = true;\n'
assert t.count(a) == 1
t = t.replace(a, a + 'var->data.access |= ACCESS_COHERENT;\n', 1)
open(p_air, "w").write(t)

# I/O locations must be assigned BEFORE screen->finalize_nir: freedreno's finalize (ir3_finalize_nir) lowers I/O with the
# driver_locations of that moment, so compacting them afterwards leaves the lowered intrinsics with stale bases
# ("failed assert: idx < ctx->ninputs"). Panfrost's finalize does not lower I/O, so the Mali tree never noticed.
t = open(p_scr).read()
start = t.index("    // Compact driver locations for varyings and fragment outputs")
end_marker = """    if (nir->info.stage == MESA_SHADER_FRAGMENT) {
        nir_assign_io_var_locations(nir, nir_var_shader_in);
        nir_assign_io_var_locations(nir, nir_var_shader_out);
    }
"""
end = t.index(end_marker, start) + len(end_marker)
block = t[start:end]
t = t[:start] + t[end:]
block += """    if (nir->info.stage == MESA_SHADER_VERTEX) {   // vertex inputs keep the attribute index: count them for ir3
        unsigned vs_in = 0;
        nir_foreach_shader_in_variable(var, nir)
            vs_in = MAX2(vs_in, var->data.driver_location + glsl_count_attribute_slots(var->type, true));
        nir->num_inputs = MAX2(nir->num_inputs, vs_in);
    }
"""
fin = "    if (dev->screen->finalize_nir) dev->screen->finalize_nir(dev->screen, nir, true);\n    vmg_shader *sh = calloc(1, sizeof *sh);\n"
assert t.count(fin) == 1, "finalize_nir anchor in vmg_shader_create"
t = t.replace(fin, block + fin, 1)
# the fragment variant works on lowered I/O: keep the cloned counts (compacting here would only renumber the variables)
va = "    nir_remove_dead_variables(nir, nir_var_shader_out, NULL);\n    nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));\n    nir_assign_io_var_locations(nir, nir_var_shader_out);\n"
assert t.count(va) == 1, "fragment_variant anchor"
t = t.replace(va, "    nir_remove_dead_variables(nir, nir_var_shader_out, NULL);\n    nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));\n", 1)
open(p_scr, "w").write(t)


e = open(p_ex).read()
old = """    if (dev->screen->finalize_nir) dev->screen->finalize_nir(dev->screen, s, true);
    nir_assign_io_var_locations(s, nir_var_shader_in);
    nir_assign_io_var_locations(s, nir_var_shader_out);
"""
assert e.count(old) == 1, "vmg_exec finalize/assign anchor"
e = e.replace(old, """    nir_assign_io_var_locations(s, nir_var_shader_in);
    nir_assign_io_var_locations(s, nir_var_shader_out);
    if (dev->screen->finalize_nir) dev->screen->finalize_nir(dev->screen, s, true);
""", 1)
open(p_ex, "w").write(e)

p_ex = f"{gpu_dir}/driver/vmg_exec.c"
e = open(p_ex).read()
anchor = "    uint64_t bytes = (uint64_t)util_format_get_stride(t->res->format, w) * util_format_get_nblocksy(t->res->format, h);\n"
assert e.count(anchor) == 1, "vmg_exec bytes anchor"
dump = '''    if (to_texture && s && t->res->format == PIPE_FORMAT_R8G8_UNORM && w <= 512 && h <= 512 && w > 1 && h > 1) {
        static int dumped;
        if (dumped < 3) {
            dumped++;
            static const char ramp[] = " .:-=+*#%@";
            for (unsigned ch = 0; ch < 2; ch++) {
                fprintf(stderr, "vmg: mask %u %ux%u channel %u:\\n", t->surface_id, w, h, ch);
                for (unsigned gy = 0; gy < 24; gy++) {
                    char line[72];
                    unsigned y = gy * (h - 1) / 23;
                    for (unsigned gx = 0; gx < 64; gx++) {
                        unsigned x = gx * (w - 1) / 63;
                        line[gx] = ramp[base[y * bpr + x * 2 + ch] * 9 / 255];
                    }
                    line[64] = 0;
                    fprintf(stderr, "vmg: |%s|\\n", line);
                }
            }
        }
    }
'''
e = e.replace(anchor, dump + anchor, 1)
open(p_ex, "w").write(e)

mesa_dir = os.environ.get("SRC", "external/mesa")
# ir3's shader disk cache keys itself on the GNU build-id of the library (it asserts a 20-byte SHA1). A Mach-O image has an
# LC_UUID of another length, or none: the assertion aborted backboardd inside the freedreno screen. No cache on this
# platform; with compiler->disk_cache NULL the rest of ir3 compiles every variant (the same state as IR3_SHADER_DEBUG=nocache).
p_ir3_cache = f"{mesa_dir}/src/freedreno/ir3/ir3_disk_cache.c"
c = open(p_ir3_cache).read()
m = re.search(r"void\s+ir3_disk_cache_init\(struct ir3_compiler \*compiler\)\s*\{", c)
assert m, "ir3_disk_cache_init not found in ir3_disk_cache.c"
c = c[:m.end()] + "\n   /* MAPPLE: no shader cache (no GNU build-id on Mach-O) */\n   return;\n" + c[m.end():]
open(p_ir3_cache, "w").write(c)

print("driver sources prepared")
