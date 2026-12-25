#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <android/log.h>

#define LOG_TAG "mapper4_arm_hook"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

struct native_handle_t {
    int version;
    int numFds;
    int numInts;
    int data[0];
};

struct HidlString {
    const char* mBuffer;
    uint32_t mSize;
    bool mOwnsBuffer;
};

struct MetadataType {
    HidlString name;
    int64_t value;
};

struct HidlVecU8 {
    uint8_t* mBuffer;
    uint32_t mSize;
    bool mOwnsBuffer;
};

// Matches libc++ std::__1::function<void(Error, const hidl_vec<uint8_t>&)> (48 bytes on aarch64)
struct StdFunctionStub {
    alignas(16) uint8_t storage[48];
};

// Matches android::hardware::Return<void> (at most 48 bytes; passed via x8 indirect return)
struct ReturnVoidStub {
    alignas(16) uint8_t storage[48];
};

// No-op std::function target matching libc++ __func<...> vtable layout
struct NoopFuncVtbl {
    void* destroy_clone;
    void* clone;
    void* destroy;
    void* destroy_dealloc;
    void (*invoke)(void*, int32_t*, const HidlVecU8*);
    void* target;
    void* target_type;
};
static void noop_invoke(void*, int32_t*, const HidlVecU8*) {}
static void noop_void(void*) {}
static NoopFuncVtbl g_noop_vtbl = {
    (void*)noop_void, (void*)noop_void, (void*)noop_void,
    (void*)noop_void, noop_invoke, (void*)noop_void, (void*)noop_void
};

struct NoopCallback {
    void* vtbl;
    uint64_t pad[5];
};

// Helper to invoke libc++ std::function<void(Error, const hidl_vec<uint8_t>&)>
// In libc++ on aarch64, __f_ is at offset 32 (sizeof(__buf_) = 24? Wait: 3 pointers = 24, __f_ at offset 24 or 32)
// Let's check: __buf_ is aligned_storage<24>::type (24 bytes), __f_ is at offset 24!
// Wait: to be 100% immune to __f_ offset, we don't even need to invoke cb manually if we don't know __f_ offset,
// OR we can check __f_ offset in mapper4.so in 1 second!
using GetFn = ReturnVoidStub (*)(void* this_ptr, void* buffer, const MetadataType* type, const StdFunctionStub* cb);
static GetFn g_orig_get = nullptr;

// From libGLES_mali.so 0x790588..0x7905a0:
// [sp, #0x60] = cb; [sp, #0x80] (offset +0x20 = 32!) = __f_!
// And vtable slot +0x30 (48) or +0x30? In 0x79054c:
// Let's use a tiny C++ std::function with the exact same NDK libc++ ABI!
#include <functional>
using GetFnCpp = ReturnVoidStub (*)(void* this_ptr, void* buffer, const MetadataType* type,
                                    const std::function<void(int32_t, const HidlVecU8&)>& cb);

static ReturnVoidStub hooked_get(void* this_ptr, void* buffer, const MetadataType* type,
                                 const std::function<void(int32_t, const HidlVecU8&)>& cb) {
    if (type && type->name.mBuffer &&
        std::strcmp(type->name.mBuffer, "arm.graphics.ArmMetadataType") == 0) {
        const native_handle_t* h = reinterpret_cast<const native_handle_t*>(buffer);
        if (h && h->numFds >= 1 && h->data[0] >= 0) {
            uint64_t count = 1;
            // Check HandleMeta magic 'MALI' at ints[0], num_planes at ints[35] (after hw_pad[28])
            if (h->numInts >= 36 && static_cast<uint32_t>(h->data[h->numFds]) == 0x4D414C49u) {
                uint32_t np = static_cast<uint32_t>(h->data[h->numFds + 35]);
                if (np >= 1 && np <= 4) count = np;
            }
            int64_t payload[5] = { static_cast<int64_t>(count), h->data[0], h->data[0], h->data[0], h->data[0] };
            HidlVecU8 vec = {
                reinterpret_cast<uint8_t*>(payload),
                static_cast<uint32_t>(8 + count * 8),
                false
            };
            cb(0 /* Error::NONE */, vec);
            // Construct a valid Return<void> by calling orig_get with an unknown metadata type & noop cb
            MetadataType dummy = { { "hook.noop", 9, false }, 0 };
            std::function<void(int32_t, const HidlVecU8&)> noop = [](int32_t, const HidlVecU8&) {};
            return reinterpret_cast<GetFnCpp>(g_orig_get)(this_ptr, buffer, &dummy, noop);
        }
    }
    return reinterpret_cast<GetFnCpp>(g_orig_get)(this_ptr, buffer, type, cb);
}

extern "C" void* HIDL_FETCH_IMapper(const char* name) {
    static void* orig_lib = nullptr;
    static void* (*orig_fetch)(const char*) = nullptr;
    if (!orig_lib) {
        orig_lib = dlopen("/vendor/lib64/hw/mapper4_minigbm_orig.so", RTLD_NOW);
        if (!orig_lib) {
            ALOGE("Failed to dlopen mapper4_minigbm_orig.so: %s", dlerror());
            return nullptr;
        }
        orig_fetch = reinterpret_cast<void* (*)(const char*)>(dlsym(orig_lib, "HIDL_FETCH_IMapper"));
    }
    if (!orig_fetch) return nullptr;
    void* mapper = orig_fetch(name);
    if (!mapper) return nullptr;

    void** orig_vtbl = *reinterpret_cast<void***>(mapper);
    static void* table_buf[64];
    static bool initialized = false;
    if (!initialized) {
        // Preserve negative vtable metadata slots (vbase_offset, offset_to_top, RTTI) at orig_vtbl[-8..-1]
        std::memcpy(table_buf, orig_vtbl - 8, 48 * sizeof(void*));
        g_orig_get = reinterpret_cast<GetFn>(orig_vtbl[23]);
        table_buf[8 + 23] = reinterpret_cast<void*>(hooked_get);
        initialized = true;
        ALOGI("IMapper::get wrapped (%p -> %p) for arm.graphics.ArmMetadataType", g_orig_get, hooked_get);
    }
    *reinterpret_cast<void***>(mapper) = &table_buf[8];
    return mapper;
}
