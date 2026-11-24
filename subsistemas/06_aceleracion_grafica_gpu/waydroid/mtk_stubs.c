#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

void* ged_create(void) { return (void*)1; }
void ged_destroy(void* h) {}
int ged_gpu_hint_cpu(void* h, int a, int b) { return 0; }
int ged_hint_force_mdp(void* h, int a, int b) { return 0; }
void* ged_swd_create(void) { return (void*)1; }
void ged_swd_destroy(void) {}
int ged_swd_push_fence(void* h, int a, int b) { return 0; }

int GpuAuxCheckAuxPath(void* a, void* b) { return 0; }
void* GpuAuxCreateContext(int a, int b) { return (void*)1; }
void GpuAuxDestoryContext(void* a) {}
int GpuAuxDoConversionIfNeedV2(void* a, void* b, void* c) { return 0; }
int GpuAuxGetAuxOutFormat(int a) { return a; }
void* GpuAuxGetCurrentAuxBuffer(void* a) { return 0; }
int GpuAuxGetCurrentIdx(void* a) { return 0; }
int GpuAuxIsSupportFormat(int a) { return 0; }
int GpuAuxPrepareBuffer(void* a, void* b) { return 0; }

char g_gpud_context[4096] = {0};
void gpudInitialize(void) {}
int gpudIsEnabled(void) { return 0; }
int gpudIsGlBindFramebufferDumpEnabled(void) { return 0; }
int gpudIsGlForceRGB8888(void) { return 0; }
void gpudAuxShowConversionStatus(void) {}
int gpudEglHackChooseConfig(void* a, void* b, void* c) { return 0; }
int gpudEglHackCreateWindowSurface(void* a, void* b, void* c) { return 0; }
void gpudGlShowCurrentContext(void) {}
void gpudGlDumpBindFramebuffer(void) {}
void gpudGlDumpCompressedTexImage2D(void) {}
void gpudGlDumpCompressedTexImage3D(void) {}
void gpudGlDumpCompressedTexSubImage2D(void) {}
void gpudGlDumpCompressedTexSubImage3D(void) {}
void gpudGlDumpCopyTexImage2D(void) {}
void gpudGlDumpCopyTexSubImage2D(void) {}
void gpudGlDumpCopyTexSubImage3D(void) {}
void gpudGlDumpEGLImageTargetTexture2DOES(void* a) {}
void gpudGlDumpPresentFrame(void) {}
void gpudGlDumpReadPixels(void) {}
void gpudGlDumpStateError(void) {}
void gpudGlDumpTexImage2D(void) {}
void gpudGlDumpTexImage3D(void) {}
void gpudGlDumpTexSubImage2D(void) {}
void gpudGlDumpTexSubImage3D(void) {}
void gpudGlHackClear(void) {}
void gpudGlHackClearColor(void) {}
void gpudGlHackClearDepthf(void) {}
void gpudGlHackClearStencil(void) {}
void gpudGlHackGetString(void) {}
void gpudGlHackOrDumpShaderSource(void) {}
void gpudGlHackPolygonOffset(void) {}
void gpudGlHackSamplerParameterf(void) {}
void gpudGlHackSamplerParameteri(void) {}
void gpudGlHackScissor(void) {}
void gpudGlHackTexParameterf(void) {}
void gpudGlHackTexParameteri(void) {}
void gpudGlHackUseProgram(void) {}
void gpudGlHackViewport(void) {}
void gpudVkDumpAllocateMemory(void* a) {}
void gpudVkDumpMapMemory(void) {}
void gpudVkHackCreateDevice(void) {}
void gpudVkHackCreateInstance(void) {}
void gpudVkHackGetPhysicalDeviceProperties(void) {}
void gpudVkHackGetPhysicalDeviceProperties2(void) {}
void gpudVkHackGetPhysicalDeviceQueueFamilyProperties(void) {}
void gpudVkHackGetPhysicalDeviceQueueFamilyProperties2(void) {}

int gralloc_extra_perform(void* h, int cmd, void* data) {
    if (getenv("MALI_STUB_LOG")) fprintf(stderr, "[STUB] gralloc_extra_perform(h=%p, cmd=0x%x, data=%p)\n", h, cmd, data);
    return -1;
}
int gralloc_extra_query(void* h, int attr, void* out) {
    if (getenv("MALI_STUB_LOG")) fprintf(stderr, "[STUB] gralloc_extra_query(h=%p, attr=0x%x, out=%p)\n", h, attr, out);
    return -1;
}
int gralloc_extra_sf_set_status(void* a, int b, int c) { return 0; }
