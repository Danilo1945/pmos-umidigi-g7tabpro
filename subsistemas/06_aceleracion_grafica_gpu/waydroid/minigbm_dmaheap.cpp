#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <errno.h>
#include <fcntl.h>
#include <functional>
#include <linux/dma-buf.h>
#include <linux/dma-heap.h>
#include <mutex>
#include <poll.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <unordered_map>
#include <android/log.h>

#define LOG_TAG "minigbm_dmaheap"
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)

// Minimal native_handle_t definition matching cutils/native_handle.h
typedef struct native_handle {
    int version;
    int numFds;
    int numInts;
    int data[0];
} native_handle_t;
typedef const native_handle_t* buffer_handle_t;

extern "C" {
native_handle_t* native_handle_create(int numFds, int numInts);
int native_handle_delete(native_handle_t* h);
int native_handle_close(const native_handle_t* h);
}

#define FOURCC(a, b, c, d) \
    ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))

#define DRM_FORMAT_INVALID   FOURCC('0', '0', '0', '0')
#define DRM_FORMAT_R8        FOURCC('R', '8', ' ', ' ')
#define DRM_FORMAT_RGB565    FOURCC('R', 'G', '1', '6')
#define DRM_FORMAT_BGR888    FOURCC('B', 'G', '2', '4')
#define DRM_FORMAT_RGB888    FOURCC('R', 'G', '2', '4')
#define DRM_FORMAT_ARGB8888  FOURCC('A', 'R', '2', '4')
#define DRM_FORMAT_ABGR8888  FOURCC('A', 'B', '2', '4')
#define DRM_FORMAT_XBGR8888  FOURCC('X', 'B', '2', '4')
#define DRM_FORMAT_ABGR2101010 FOURCC('A', 'B', '3', '0')
#define DRM_FORMAT_ABGR16161616F FOURCC('A', 'B', '4', 'H')
#define DRM_FORMAT_NV12      FOURCC('N', 'V', '1', '2')
#define DRM_FORMAT_NV21      FOURCC('N', 'V', '2', '1')
#define DRM_FORMAT_YVU420    FOURCC('Y', 'V', '1', '2')
#define DRM_FORMAT_FLEX_YCbCr_420_888 FOURCC('9', '9', '9', '8')

// Android HAL pixel formats
enum {
    HAL_FMT_RGBA_8888 = 1,
    HAL_FMT_RGBX_8888 = 2,
    HAL_FMT_RGB_888 = 3,
    HAL_FMT_RGB_565 = 4,
    HAL_FMT_BGRA_8888 = 5,
    HAL_FMT_YCBCR_422_SP = 0x10,
    HAL_FMT_YCRCB_420_SP = 0x11,
    HAL_FMT_RGBA_FP16 = 0x16,
    HAL_FMT_RAW16 = 0x20,
    HAL_FMT_BLOB = 0x21,
    HAL_FMT_IMPLEMENTATION_DEFINED = 0x22,
    HAL_FMT_YCBCR_420_888 = 0x23,
    HAL_FMT_RGBA_1010102 = 0x2B,
    HAL_FMT_YV12 = 0x32315659,
};

struct rectangle {
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
};

struct cros_gralloc_buffer_descriptor {
    uint32_t width;
    uint32_t height;
    uint32_t droid_format;
    uint32_t droid_usage;
    uint32_t drm_format;
    uint32_t pad0;
    uint64_t use_flags;
    uint64_t reserved_region_size;
    std::string name;
};

static constexpr uint32_t MALI_GRALLOC_MAGIC = 0x4D414C49u; // 'MALI'
static constexpr int MAX_PLANES = 4;

struct cros_gralloc_handle {
    native_handle_t base;
    // Note: base.numFds can be 1 or 2, so we access ints dynamically via helper!
};

struct HandleMeta {
    uint32_t magic;
    uint32_t hw_pad[28]; // Reserves +0x14..+0x80 for fixed cros_gralloc_handle fields read by hwcomposer/mapper4
    uint32_t width;
    uint32_t height;
    uint32_t droid_format;
    uint32_t drm_format;
    uint32_t usage_lo;
    uint32_t usage_hi;
    uint32_t num_planes;
    uint32_t plane_offset[MAX_PLANES];
    uint32_t plane_stride[MAX_PLANES];
    uint32_t plane_size[MAX_PLANES];
    uint32_t total_size_lo;
    uint32_t total_size_hi;
    uint32_t id_lo;
    uint32_t id_hi;
    uint32_t res_size_lo;
    uint32_t res_size_hi;
    uint32_t has_reserved_fd;
};

static constexpr int NUM_META_INTS = sizeof(HandleMeta) / sizeof(int);

static inline const HandleMeta* get_meta(const native_handle_t* h) {
    if (!h || h->numInts < NUM_META_INTS) return nullptr;
    const HandleMeta* m = reinterpret_cast<const HandleMeta*>(&h->data[h->numFds]);
    if (m->magic != MALI_GRALLOC_MAGIC) return nullptr;
    return m;
}

static inline HandleMeta* get_meta_mut(native_handle_t* h) {
    return reinterpret_cast<HandleMeta*>(&h->data[h->numFds]);
}

static inline uint32_t align_up(uint32_t val, uint32_t align) {
    return (val + align - 1) & ~(align - 1);
}

static int wait_and_close_fence(int fence_fd) {
    if (fence_fd < 0) return 0;
    struct pollfd pfd = { fence_fd, POLLIN, 0 };
    int ret;
    do {
        ret = poll(&pfd, 1, 3000);
    } while (ret == -1 && errno == EINTR);
    // Do NOT close(fence_fd) here: acquire_fence is owned by Gralloc4Mapper::lock (unique_fd);
    // closing it here triggers fdsan SIGABRT in Android 13 (e.g. TikTok Surface::lock).
    return (ret > 0) ? 0 : -errno;
}

static void dmabuf_sync(int fd, uint64_t flags) {
    if (fd < 0) return;
    struct dma_buf_sync sync = {};
    sync.flags = flags;
    ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync);
}

extern "C" {

uint32_t drv_get_standard_fourcc(uint32_t fourcc) {
    if (fourcc == DRM_FORMAT_FLEX_YCbCr_420_888) return DRM_FORMAT_NV12;
    return fourcc;
}

size_t drv_num_planes_from_format(uint32_t fourcc) {
    switch (fourcc) {
        case DRM_FORMAT_NV12:
        case DRM_FORMAT_NV21:
            return 2;
        case DRM_FORMAT_YVU420:
            return 3;
        case DRM_FORMAT_INVALID:
            return 0;
        default:
            return 1;
    }
}

} // extern "C"

std::string get_drm_format_string(uint32_t drm_format) {
    char buf[5] = {
        (char)(drm_format & 0xFF),
        (char)((drm_format >> 8) & 0xFF),
        (char)((drm_format >> 16) & 0xFF),
        (char)((drm_format >> 24) & 0xFF),
        0
    };
    return std::string(buf);
}

uint32_t cros_gralloc_convert_format(int format) {
    switch (format) {
        case HAL_FMT_RGBA_8888: return DRM_FORMAT_ABGR8888;
        case HAL_FMT_RGBX_8888: return DRM_FORMAT_XBGR8888;
        case HAL_FMT_RGB_888:   return DRM_FORMAT_BGR888;
        case HAL_FMT_RGB_565:   return DRM_FORMAT_RGB565;
        case HAL_FMT_BGRA_8888: return DRM_FORMAT_ARGB8888;
        case HAL_FMT_RGBA_1010102: return DRM_FORMAT_ABGR2101010;
        case HAL_FMT_RGBA_FP16: return DRM_FORMAT_ABGR16161616F;
        case HAL_FMT_BLOB:      return DRM_FORMAT_R8;
        case HAL_FMT_RAW16:     return DRM_FORMAT_R8;
        case HAL_FMT_IMPLEMENTATION_DEFINED: return DRM_FORMAT_ABGR8888;
        case HAL_FMT_YCBCR_420_888: return DRM_FORMAT_FLEX_YCbCr_420_888;
        case HAL_FMT_YCRCB_420_SP:  return DRM_FORMAT_NV21;
        case HAL_FMT_YV12:          return DRM_FORMAT_YVU420;
        default:                    return DRM_FORMAT_INVALID;
    }
}

uint64_t cros_gralloc_convert_usage(uint64_t usage) {
    return usage;
}

uint32_t cros_gralloc_convert_map_usage(uint64_t usage) {
    return static_cast<uint32_t>(usage & 0xFFFFFFFFu);
}

const cros_gralloc_handle* cros_gralloc_convert_handle(buffer_handle_t handle) {
    if (!get_meta(handle)) return nullptr;
    return reinterpret_cast<const cros_gralloc_handle*>(handle);
}

class cros_gralloc_buffer {
public:
    cros_gralloc_buffer(const native_handle_t* h) : handle_(h) {
        const HandleMeta* m = get_meta(h);
        if (m) meta_ = *m;
    }

    ~cros_gralloc_buffer() {
        if (mapped_addr_) {
            munmap(mapped_addr_, get_total_size());
            mapped_addr_ = nullptr;
        }
        if (reserved_addr_ && get_reserved_size() > 0) {
            munmap(reserved_addr_, get_reserved_size());
            reserved_addr_ = nullptr;
        }
    }

    uint32_t get_width() const;
    uint32_t get_height() const;
    uint32_t get_format() const;
    uint32_t get_android_format() const;
    uint64_t get_android_usage() const;
    uint64_t get_format_modifier() const;
    uint32_t get_num_planes() const;
    uint32_t get_plane_offset(uint32_t plane) const;
    uint32_t get_plane_stride(uint32_t plane) const;
    uint32_t get_plane_size(uint32_t plane) const;
    uint32_t get_total_size() const;
    uint64_t get_id() const;
    uint64_t get_reserved_size() const {
        return (static_cast<uint64_t>(meta_.res_size_hi) << 32) | meta_.res_size_lo;
    }

    int32_t get_reserved_region(void** out_addr, uint64_t* out_size) const;

    int lock(int32_t acquire_fence, bool map_write, uint8_t* addr[MAX_PLANES]) {
        wait_and_close_fence(acquire_fence);
        if (!handle_ || handle_->numFds < 1 || handle_->data[0] < 0) return -EINVAL;
        size_t sz = get_total_size();
        if (!mapped_addr_) {
            void* p = mmap(nullptr, sz, PROT_READ | PROT_WRITE, MAP_SHARED, handle_->data[0], 0);
            if (p == MAP_FAILED) {
                ALOGE("mmap dmabuf fd=%d sz=%zu failed: %s", handle_->data[0], sz, strerror(errno));
                return -errno;
            }
            mapped_addr_ = p;
        }
        uint64_t sync_flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ | (map_write ? DMA_BUF_SYNC_WRITE : 0);
        dmabuf_sync(handle_->data[0], sync_flags);
        last_map_write_ = map_write;
        for (uint32_t i = 0; i < meta_.num_planes && i < MAX_PLANES; i++) {
            addr[i] = static_cast<uint8_t*>(mapped_addr_) + meta_.plane_offset[i];
        }
        for (uint32_t i = meta_.num_planes; i < MAX_PLANES; i++) {
            addr[i] = nullptr;
        }
        return 0;
    }

    int unlock(int32_t* release_fence) {
        if (handle_ && handle_->numFds >= 1 && handle_->data[0] >= 0) {
            uint64_t sync_flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ | (last_map_write_ ? DMA_BUF_SYNC_WRITE : 0);
            dmabuf_sync(handle_->data[0], sync_flags);
        }
        if (release_fence) *release_fence = -1;
        return 0;
    }

    int invalidate() {
        if (handle_ && handle_->numFds >= 1 && handle_->data[0] >= 0) {
            dmabuf_sync(handle_->data[0], DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ);
        }
        return 0;
    }

    int flush(int32_t* release_fence) {
        if (handle_ && handle_->numFds >= 1 && handle_->data[0] >= 0) {
            dmabuf_sync(handle_->data[0], DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ | DMA_BUF_SYNC_WRITE);
        }
        if (release_fence) *release_fence = -1;
        return 0;
    }

    int ref_count = 1;
    bool owns_handle = false;

private:
    const native_handle_t* handle_ = nullptr;
    HandleMeta meta_ = {};
    void* mapped_addr_ = nullptr;
    mutable void* reserved_addr_ = nullptr;
    bool last_map_write_ = false;
};

uint32_t cros_gralloc_buffer::get_width() const { return meta_.width; }
uint32_t cros_gralloc_buffer::get_height() const { return meta_.height; }
uint32_t cros_gralloc_buffer::get_format() const { return meta_.drm_format; }
uint32_t cros_gralloc_buffer::get_android_format() const { return meta_.droid_format; }
uint64_t cros_gralloc_buffer::get_android_usage() const {
    return (static_cast<uint64_t>(meta_.usage_hi) << 32) | meta_.usage_lo;
}
uint64_t cros_gralloc_buffer::get_format_modifier() const { return 0; }
uint32_t cros_gralloc_buffer::get_num_planes() const { return meta_.num_planes; }
uint32_t cros_gralloc_buffer::get_plane_offset(uint32_t plane) const {
    return plane < MAX_PLANES ? meta_.plane_offset[plane] : 0;
}
uint32_t cros_gralloc_buffer::get_plane_stride(uint32_t plane) const {
    return plane < MAX_PLANES ? meta_.plane_stride[plane] : 0;
}
uint32_t cros_gralloc_buffer::get_plane_size(uint32_t plane) const {
    return plane < MAX_PLANES ? meta_.plane_size[plane] : 0;
}
uint32_t cros_gralloc_buffer::get_total_size() const { return meta_.total_size_lo; }
uint64_t cros_gralloc_buffer::get_id() const {
    return (static_cast<uint64_t>(meta_.id_hi) << 32) | meta_.id_lo;
}
int32_t cros_gralloc_buffer::get_reserved_region(void** out_addr, uint64_t* out_size) const {
    uint64_t rsize = get_reserved_size();
    if (rsize == 0 || !meta_.has_reserved_fd || !handle_ || handle_->numFds < 2) {
        *out_addr = nullptr;
        *out_size = 0;
        return -EINVAL;
    }
    if (!reserved_addr_) {
        void* p = mmap(nullptr, rsize, PROT_READ | PROT_WRITE, MAP_SHARED, handle_->data[1], 0);
        if (p == MAP_FAILED) return -errno;
        reserved_addr_ = p;
    }
    *out_addr = reserved_addr_;
    *out_size = rsize;
    return 0;
}

class cros_gralloc_driver {
public:
    static cros_gralloc_driver* get_instance();

    bool is_supported(const cros_gralloc_buffer_descriptor* descriptor);
    int32_t allocate(const cros_gralloc_buffer_descriptor* descriptor, native_handle_t** out_handle);
    int32_t retain(buffer_handle_t handle);
    int32_t release(buffer_handle_t handle);
    int32_t lock(buffer_handle_t handle, int32_t acquire_fence, bool map_write,
                 const rectangle* rect, uint32_t map_usage, uint8_t* addr[MAX_PLANES]);
    int32_t unlock(buffer_handle_t handle, int32_t* release_fence);
    int32_t invalidate(buffer_handle_t handle);
    int32_t flush(buffer_handle_t handle, int32_t* release_fence);
    int32_t get_reserved_region(buffer_handle_t handle, void** addr, uint64_t* size);
    uint32_t get_resolved_drm_format(uint32_t drm_format, uint64_t use_flags);
    int32_t with_buffer(const cros_gralloc_handle* hnd,
                        const std::function<void(cros_gralloc_buffer*)>& func)
        __asm__("_ZN19cros_gralloc_driver11with_bufferEPK19cros_gralloc_handleRKNSt3__18functionIFvP19cros_gralloc_bufferEEE");
    void with_each_buffer(const std::function<void(cros_gralloc_buffer*)>& func)
        __asm__("_ZN19cros_gralloc_driver16with_each_bufferERKNSt3__18functionIFvP19cros_gralloc_bufferEEE");

private:
    cros_gralloc_driver() {
        heap_fd_ = open("/dev/dma_heap/system", O_RDONLY | O_CLOEXEC);
        if (heap_fd_ < 0) {
            heap_fd_ = open("/dev/dma_heap/system-uncached", O_RDONLY | O_CLOEXEC);
        }
        if (heap_fd_ < 0) {
            ALOGE("Failed to open /dev/dma_heap/system: %s", strerror(errno));
        } else {
            ALOGI("Opened dma_heap fd=%d", heap_fd_);
        }
    }

    int alloc_dmabuf(size_t size) {
        if (heap_fd_ < 0) return -ENODEV;
        struct dma_heap_allocation_data data = {};
        data.len = size;
        data.fd_flags = O_RDWR | O_CLOEXEC;
        if (ioctl(heap_fd_, DMA_HEAP_IOCTL_ALLOC, &data) < 0) {
            ALOGE("DMA_HEAP_IOCTL_ALLOC(%zu) failed: %s", size, strerror(errno));
            return -errno;
        }
        return static_cast<int>(data.fd);
    }

    int heap_fd_ = -1;
    std::mutex mutex_;
    std::unordered_map<const native_handle_t*, cros_gralloc_buffer*> buffers_;
    std::atomic<uint64_t> next_id_{1};
};

cros_gralloc_driver* cros_gralloc_driver::get_instance() {
    static cros_gralloc_driver instance;
    return &instance;
}

uint32_t cros_gralloc_driver::get_resolved_drm_format(uint32_t drm_format, uint64_t /*use_flags*/) {
    if (drm_format == DRM_FORMAT_FLEX_YCbCr_420_888) return DRM_FORMAT_NV12;
    return drm_format;
}

bool cros_gralloc_driver::is_supported(const cros_gralloc_buffer_descriptor* descriptor) {
    if (!descriptor) return false;
    return descriptor->drm_format != DRM_FORMAT_INVALID && descriptor->width > 0 && descriptor->height > 0;
}

int32_t cros_gralloc_driver::allocate(const cros_gralloc_buffer_descriptor* descriptor,
                                      native_handle_t** out_handle) {
    if (!descriptor || !out_handle) return -EINVAL;

    uint32_t drm_fmt = get_resolved_drm_format(descriptor->drm_format, descriptor->use_flags);
    uint32_t w = descriptor->width;
    uint32_t h = descriptor->height;

    HandleMeta meta = {};
    meta.magic = MALI_GRALLOC_MAGIC;
    meta.width = w;
    meta.height = h;
    meta.droid_format = descriptor->droid_format;
    meta.drm_format = drm_fmt;
    meta.usage_lo = static_cast<uint32_t>(descriptor->use_flags & 0xFFFFFFFFu);
    meta.usage_hi = static_cast<uint32_t>(descriptor->use_flags >> 32);

    size_t total_size = 0;
    if (drm_fmt == DRM_FORMAT_NV12 || drm_fmt == DRM_FORMAT_NV21) {
        uint32_t stride = align_up(w, 64);
        uint32_t y_size = stride * align_up(h, 2);
        uint32_t uv_size = stride * (align_up(h, 2) / 2);
        meta.num_planes = 2;
        meta.plane_offset[0] = 0;
        meta.plane_stride[0] = stride;
        meta.plane_size[0] = y_size;
        meta.plane_offset[1] = y_size;
        meta.plane_stride[1] = stride;
        meta.plane_size[1] = uv_size;
        total_size = y_size + uv_size;
    } else if (drm_fmt == DRM_FORMAT_YVU420) {
        // Align Y stride to 128 so c_stride = y_stride / 2 satisfies both Android YV12 spec
        // (ALIGN(y_stride/2, 16)) and Mali 64-byte alignment simultaneously.
        uint32_t y_stride = align_up(w, 128);
        uint32_t c_stride = y_stride / 2;
        uint32_t y_size = y_stride * h;
        uint32_t c_size = c_stride * (h / 2);
        meta.num_planes = 3;
        meta.plane_offset[0] = 0;
        meta.plane_stride[0] = y_stride;
        meta.plane_size[0] = y_size;
        meta.plane_offset[1] = y_size;
        meta.plane_stride[1] = c_stride;
        meta.plane_size[1] = c_size;
        meta.plane_offset[2] = y_size + c_size;
        meta.plane_stride[2] = c_stride;
        meta.plane_size[2] = c_size;
        total_size = y_size + 2 * c_size;
    } else {
        uint32_t bpp = 4;
        switch (drm_fmt) {
            case DRM_FORMAT_R8: bpp = 1; break;
            case DRM_FORMAT_RGB565: bpp = 2; break;
            case DRM_FORMAT_BGR888:
            case DRM_FORMAT_RGB888: bpp = 3; break;
            case DRM_FORMAT_ABGR16161616F: bpp = 8; break;
            default: bpp = 4; break;
        }
        uint32_t stride_bytes = align_up(w * bpp, 64);
        total_size = static_cast<size_t>(stride_bytes) * h;
        meta.num_planes = 1;
        meta.plane_offset[0] = 0;
        meta.plane_stride[0] = stride_bytes;
        meta.plane_size[0] = static_cast<uint32_t>(total_size);
    }

    size_t alloc_size = total_size;
    if (meta.num_planes == 1 && drm_fmt != DRM_FORMAT_R8) {
        size_t min_rgba_sz = static_cast<size_t>(align_up(w * 4, 64)) * h;
        if (alloc_size < min_rgba_sz) alloc_size = min_rgba_sz;
    }
    size_t page_sz = 4096;
    total_size = (total_size + page_sz - 1) & ~(page_sz - 1);
    if (total_size == 0) total_size = page_sz;
    alloc_size = (alloc_size + page_sz - 1) & ~(page_sz - 1);
    if (alloc_size == 0) alloc_size = page_sz;

    int dmabuf_fd = alloc_dmabuf(alloc_size);
    if (dmabuf_fd < 0) return dmabuf_fd;

    int res_fd = -1;
    uint64_t rsize = descriptor->reserved_region_size;
    if (rsize > 0) {
        res_fd = static_cast<int>(syscall(__NR_memfd_create, "gralloc_res", MFD_CLOEXEC));
        if (res_fd >= 0) {
            if (ftruncate(res_fd, static_cast<off_t>(rsize)) < 0) {
                close(res_fd);
                res_fd = -1;
            }
        }
    }

    int num_fds = (res_fd >= 0) ? 2 : 1;
    native_handle_t* hnd = native_handle_create(num_fds, NUM_META_INTS);
    if (!hnd) {
        close(dmabuf_fd);
        if (res_fd >= 0) close(res_fd);
        return -ENOMEM;
    }

    hnd->data[0] = dmabuf_fd;
    if (res_fd >= 0) {
        hnd->data[1] = res_fd;
        meta.has_reserved_fd = 1;
        meta.res_size_lo = static_cast<uint32_t>(rsize & 0xFFFFFFFFu);
        meta.res_size_hi = static_cast<uint32_t>(rsize >> 32);
    }

    uint64_t id = next_id_.fetch_add(1, std::memory_order_relaxed);
    meta.id_lo = static_cast<uint32_t>(id & 0xFFFFFFFFu);
    meta.id_hi = static_cast<uint32_t>(id >> 32);
    meta.total_size_lo = static_cast<uint32_t>(alloc_size & 0xFFFFFFFFu);
    meta.total_size_hi = static_cast<uint32_t>(alloc_size >> 32);

    std::memcpy(get_meta_mut(hnd), &meta, sizeof(meta));
    uint32_t bpp = 4;
    switch (drm_fmt) {
        case DRM_FORMAT_R8: bpp = 1; break;
        case DRM_FORMAT_RGB565: bpp = 2; break;
        case DRM_FORMAT_BGR888:
        case DRM_FORMAT_RGB888: bpp = 3; break;
        case DRM_FORMAT_ABGR16161616F: bpp = 8; break;
        default: bpp = 4; break;
    }
    uint32_t pixel_stride = (drm_fmt == DRM_FORMAT_NV12 || drm_fmt == DRM_FORMAT_NV21 || drm_fmt == DRM_FORMAT_YVU420)
                                ? meta.plane_stride[0]
                                : (meta.plane_stride[0] / bpp);
    auto* raw = reinterpret_cast<uint32_t*>(hnd);
    raw[0x20 / 4] = meta.plane_stride[0];
    raw[0x30 / 4] = meta.plane_offset[0];
    raw[0x54 / 4] = w;
    raw[0x58 / 4] = h;
    raw[0x5c / 4] = drm_fmt;
    raw[0x64 / 4] = 0; // format_modifier lo (LINEAR)
    raw[0x68 / 4] = 0; // format_modifier hi
    raw[0x78 / 4] = pixel_stride;
    raw[0x7c / 4] = descriptor->droid_format;
    *out_handle = hnd;
    return 0;
}

int32_t cros_gralloc_driver::retain(buffer_handle_t handle) {
    if (!get_meta(handle)) return -EINVAL;
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = buffers_.find(handle);
    if (it != buffers_.end()) {
        it->second->ref_count++;
    } else {
        buffers_[handle] = new cros_gralloc_buffer(handle);
    }
    return 0;
}

int32_t cros_gralloc_driver::release(buffer_handle_t handle) {
    if (!handle) return -EINVAL;
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = buffers_.find(handle);
    if (it != buffers_.end()) {
        if (--it->second->ref_count <= 0) {
            bool owns = it->second->owns_handle;
            delete it->second;
            buffers_.erase(it);
            if (owns) {
                native_handle_close(handle);
                native_handle_delete(const_cast<native_handle_t*>(handle));
            }
        }
        return 0;
    }
    // Allocator service calls native_handle_close/delete itself right after release().
    return 0;
}

int32_t cros_gralloc_driver::lock(buffer_handle_t handle, int32_t acquire_fence, bool map_write,
                                  const rectangle* /*rect*/, uint32_t /*map_usage*/,
                                  uint8_t* addr[MAX_PLANES]) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = buffers_.find(handle);
    if (it == buffers_.end()) {
        auto* buf = new cros_gralloc_buffer(handle);
        buffers_[handle] = buf;
        return buf->lock(acquire_fence, map_write, addr);
    }
    return it->second->lock(acquire_fence, map_write, addr);
}

int32_t cros_gralloc_driver::unlock(buffer_handle_t handle, int32_t* release_fence) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = buffers_.find(handle);
    if (it != buffers_.end()) {
        return it->second->unlock(release_fence);
    }
    cros_gralloc_buffer tmp(handle);
    return tmp.unlock(release_fence);
}

int32_t cros_gralloc_driver::invalidate(buffer_handle_t handle) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = buffers_.find(handle);
    if (it != buffers_.end()) {
        return it->second->invalidate();
    }
    cros_gralloc_buffer tmp(handle);
    return tmp.invalidate();
}

int32_t cros_gralloc_driver::flush(buffer_handle_t handle, int32_t* release_fence) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = buffers_.find(handle);
    if (it != buffers_.end()) {
        return it->second->flush(release_fence);
    }
    cros_gralloc_buffer tmp(handle);
    return tmp.flush(release_fence);
}

int32_t cros_gralloc_driver::get_reserved_region(buffer_handle_t handle, void** addr, uint64_t* size) {
    if (!handle || !addr || !size) return -EINVAL;
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = buffers_.find(handle);
    if (it != buffers_.end()) {
        return it->second->get_reserved_region(addr, size);
    }
    // Unretained handle (e.g. from allocator@4.0): map transiently in a ring without
    // caching by handle pointer, since allocator frees the handle right after IPC reply.
    const HandleMeta* m = get_meta(handle);
    if (!m || !m->has_reserved_fd || handle->numFds < 2) return -EINVAL;
    uint64_t rsize = static_cast<uint64_t>(m->res_size_lo) | (static_cast<uint64_t>(m->res_size_hi) << 32);
    if (rsize == 0) return -EINVAL;
    int res_fd = handle->data[1];
    if (res_fd < 0) return -EINVAL;
    void* p = mmap(nullptr, static_cast<size_t>(rsize), PROT_READ | PROT_WRITE, MAP_SHARED, res_fd, 0);
    if (p == MAP_FAILED) return -errno;
    struct RingSlot { void* p = nullptr; size_t sz = 0; };
    static RingSlot ring[32];
    static size_t ring_idx = 0;
    if (ring[ring_idx].p) {
        munmap(ring[ring_idx].p, ring[ring_idx].sz);
    }
    ring[ring_idx] = {p, static_cast<size_t>(rsize)};
    ring_idx = (ring_idx + 1) % 32;
    *addr = p;
    *size = rsize;
    return 0;
}

int32_t cros_gralloc_driver::with_buffer(const cros_gralloc_handle* hnd,
                                         const std::function<void(cros_gralloc_buffer*)>& func) {
    const native_handle_t* h = reinterpret_cast<const native_handle_t*>(hnd);
    if (!get_meta(h)) return -EINVAL;
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = buffers_.find(h);
    if (it != buffers_.end()) {
        func(it->second);
        return 0;
    }
    cros_gralloc_buffer tmp(h);
    func(&tmp);
    return 0;
}

void cros_gralloc_driver::with_each_buffer(const std::function<void(cros_gralloc_buffer*)>& func) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& kv : buffers_) {
        func(kv.second);
    }
}
