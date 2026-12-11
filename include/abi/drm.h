#pragma once

#include <stdint.h>

namespace abi {

// Linux DRM / DRI / GEM / KMS-inspired user-space graphics protocol over /dev/dri/card0.
// Clients submit binary DrmReq packets via write() (SHM zero-copy or inline) and read
// DrmResp packets via read(). Command streams (kDrmCsSubmit) carry packed 2D (and future
// 3D) GPU commands in a single IPC submission.

enum class DrmOp : uint32_t {
    kGetResources = 1, // Query display mode, VRAM size, capabilities, driver name
    kGemCreate    = 2, // Allocate GEM buffer object (VRAM scanout or SHM-backed BO)
    kGemClose     = 3, // Destroy GEM buffer object by handle
    kModeSetCrtc  = 4, // Bind GEM handle as active CRTC scanout framebuffer
    kPageFlip     = 5, // Flip / damage-present GEM handle to hardware scanout
    kCsSubmit     = 6, // Submit packed 2D/3D GPU command stream buffer
};

// Capability bits reported in DrmResp::caps
constexpr uint32_t kDrmCapDumbBuffer = 1u << 0; // CPU-accessible SHM GEM buffers
constexpr uint32_t kDrmCapVramBo     = 1u << 1; // VRAM-backed scanout/offscreen BOs
constexpr uint32_t kDrmCapPageFlip   = 1u << 2; // KMS page flip & damage present
constexpr uint32_t kDrmCap2dAccel    = 1u << 3; // 2D command stream (fill, blit, text)
constexpr uint32_t kDrmCap3dAccel    = 1u << 4; // 3D command stream (future VirGL/Matrox)

// GEM allocation flags (DrmReq::flags for kGemCreate)
constexpr uint32_t kGemFlagShm       = 1u << 0; // Kernel SHM-backed (zero-copy CPU mmap)
constexpr uint32_t kGemFlagVram      = 1u << 1; // Hardware VRAM-backed (scanout/offscreen)
constexpr uint32_t kGemFlagScanout   = 1u << 2; // Primary scanout framebuffer BO

// Special GEM handle 0 always refers to the active CRTC scanout framebuffer.
constexpr uint32_t kDrmHandleScanout = 0u;

// Fixed 64-byte request packet written to /dev/dri/card0.
// For kDrmCsSubmit, packed GpuCmd packets follow immediately after DrmReq in the same
// write buffer (total length = sizeof(DrmReq) + cs_bytes), or via SHM zero-copy.
struct alignas(8) DrmReq {
    uint32_t op;         // DrmOp
    uint32_t flags;      // Op-specific flags (e.g. kGemFlag*)
    uint32_t handle;     // GEM handle (kGemClose, kModeSetCrtc, kPageFlip)
    uint32_t width;      // Width in pixels (or damage rect w)
    uint32_t height;     // Height in pixels (or damage rect h)
    uint32_t bpp;        // Bits per pixel (32)
    uint32_t x;          // X offset (CRTC / damage rect)
    uint32_t y;          // Y offset (CRTC / damage rect)
    uint32_t cs_bytes;   // Byte length of command stream payload following DrmReq
    uint32_t cs_shm_id;  // Optional SHM id for large command stream (0 = inline after DrmReq)
    uint32_t cs_shm_off; // Offset inside cs_shm_id
    uint32_t reserved[5];
};
static_assert(sizeof(DrmReq) == 64, "DrmReq must be 64 bytes");

// Fixed 64-byte response packet read from /dev/dri/card0.
struct alignas(8) DrmResp {
    int32_t  status;     // 0 on success, negative kErr* on failure
    uint32_t op;         // Echoed DrmOp
    uint32_t handle;     // Allocated GEM handle (kGemCreate) or active CRTC handle
    uint32_t width;      // Active mode width
    uint32_t height;     // Active mode height
    uint32_t pitch;      // Bytes per scanline
    uint32_t bpp;        // Bits per pixel
    uint32_t size;       // BO size in bytes or total VRAM bytes
    uint32_t shm_id;     // Kernel SHM id for kGemFlagShm BO (map via kShmMap)
    uint32_t caps;       // kDrmCap* bitmask
    uint32_t vram_off;   // Offset in hardware VRAM for kGemFlagVram BO
    uint32_t fence_seq;  // Monotonic completion fence sequence number
    char     driver[16]; // Null-terminated driver name (e.g. "boot-fb", "bochs-vbe")
};
static_assert(sizeof(DrmResp) == 64, "DrmResp must be 64 bytes");

// GPU Command Stream opcodes (packed sequentially inside kDrmCsSubmit payload).
// Every command starts with a 4-byte header: (op:u16, words:u16) where `words` is the
// total command size in 32-bit words (including the 1-word header), enabling forward-
// compatible skipping and future 3D command extensions (0x0100+).
enum class GpuCmdOp : uint16_t {
    kNop          = 0x0000,
    // 2D Engine (0x0001..0x00FF)
    kFillRect     = 0x0001, // [hdr, dst_handle, x, y, w, h, rgb] (7 words)
    kBlit2d       = 0x0002, // [hdr, dst_handle, src_handle, dst_x, dst_y, src_x, src_y, w, h] (9 words)
    kBlitMono1bpp = 0x0003, // [hdr, dst_handle, x, y, w, h, fg_rgb, bg_rgb, packed_1bpp_bits...] (8+N words)
    kPresent      = 0x0004, // [hdr, src_handle, x, y, w, h] (6 words)
    // 3D Engine (0x0100+, hardware Matrox G400 Gouraud / TMU textured / future WARP & VirGL)
    k3dClear       = 0x0100, // [hdr, dst_handle, rgb] (3 words)
    k3dSetState    = 0x0101,
    k3dDrawTris    = 0x0102, // [hdr, dst_handle, tri_count, (x0,y0,rgb0, x1,y1,rgb1, x2,y2,rgb2)...]
    kTexUpload     = 0x0103, // [hdr, tex_handle, x, y, w, h, packed_argb8888_pixels...] (6+w*h words)
    k3dDrawTexTris = 0x0104, // [hdr, dst_handle, tex_handle, tri_count, GpuTexVertex3d[3*tri_count]...]
};

struct alignas(4) GpuVertex3d {
    int32_t  x;
    int32_t  y;
    uint32_t rgb; // 0x00RRGGBB
};
static_assert(sizeof(GpuVertex3d) == 12, "GpuVertex3d must be 12 bytes");

struct alignas(4) GpuTexVertex3d {
    int32_t  x;   // screen X (pixels)
    int32_t  y;   // screen Y (pixels)
    uint32_t rgb; // diffuse lighting modulation 0x00RRGGBB (0x00FFFFFF = unlit/full)
    int32_t  u;   // normalized U in 16.16 fixed-point (65536 = 1.0)
    int32_t  v;   // normalized V in 16.16 fixed-point (65536 = 1.0)
    int32_t  q;   // perspective 1/w in 16.16 fixed-point (65536 = 1.0 affine)
};
static_assert(sizeof(GpuTexVertex3d) == 24, "GpuTexVertex3d must be 24 bytes");

inline constexpr uint32_t gpu_cmd_hdr(GpuCmdOp op, uint16_t words) {
    return static_cast<uint32_t>(static_cast<uint16_t>(op)) |
           (static_cast<uint32_t>(words) << 16);
}

inline constexpr GpuCmdOp gpu_cmd_op(uint32_t hdr) {
    return static_cast<GpuCmdOp>(hdr & 0xFFFFu);
}

inline constexpr uint16_t gpu_cmd_words(uint32_t hdr) {
    return static_cast<uint16_t>((hdr >> 16) & 0xFFFFu);
}

} // namespace abi
