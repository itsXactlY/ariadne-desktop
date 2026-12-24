// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

// X11Capture implementation (PLAN.md §6): MIT-SHM / XGetImage screen grab,
// native SHA-256, libpng PNG encoding with a hard size bound (§9.1).
//
// Pixel convention (shared with tests/capture_test.cpp):
//   encodePng input  = ARGB rows, top-down, 4 bytes/px, byte order [A,R,G,B].
//   X11 z-priority / endianness handling happens in X11Capture::capture()
//   before the rows reach encodePng.

#include "desktop/capture.hpp"
#include "desktop/x_alive.hpp"

#include <png.h>

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XShm.h>

#include <sys/ipc.h>
#include <sys/shm.h>
#include <sys/stat.h>

#include <chrono>
#include <csetjmp>
#include <cstdlib>
#include <cstring>

namespace desktop {

// ---------------------------------------------------------------------------
// SHA-256 (FIPS 180-4), native, no external crypto dependency.
// ---------------------------------------------------------------------------
namespace {

struct Sha256 {
    std::uint32_t h[8];
    std::uint64_t bitlen = 0;
    std::size_t buflen = 0;
    std::uint8_t buf[128];  // second block needed when rem >= 56
};

inline std::uint32_t rotr(std::uint32_t x, int n) {
    return (x >> n) | (x << (32 - n));
}

const std::uint32_t K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu,
    0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u,
    0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u,
    0xc19bf174u, 0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau, 0x983e5152u,
    0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u,
    0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu,
    0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u,
    0xd6990624u, 0xf40e3585u, 0x106aa070u, 0x19a4c116u, 0x1e376c08u,
    0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu,
    0x682e6ff3u, 0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

void sha256Transform(Sha256& s, const std::uint8_t* p) {
    std::uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        w[i] = (std::uint32_t(p[i * 4]) << 24) | (std::uint32_t(p[i * 4 + 1]) << 16) |
               (std::uint32_t(p[i * 4 + 2]) << 8) | std::uint32_t(p[i * 4 + 3]);
    }
    for (int i = 16; i < 64; ++i) {
        const std::uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const std::uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    std::uint32_t a = s.h[0], b = s.h[1], c = s.h[2], d = s.h[3];
    std::uint32_t e = s.h[4], f = s.h[5], g = s.h[6], hh = s.h[7];
    for (int i = 0; i < 64; ++i) {
        const std::uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        const std::uint32_t ch = (e & f) ^ (~e & g);
        const std::uint32_t t1 = hh + S1 + ch + K[i] + w[i];
        const std::uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const std::uint32_t t2 = S0 + maj;
        hh = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    s.h[0] += a; s.h[1] += b; s.h[2] += c; s.h[3] += d;
    s.h[4] += e; s.h[5] += f; s.h[6] += g; s.h[7] += hh;
}

void sha256Update(Sha256& s, const std::uint8_t* data, std::size_t n) {
    for (std::size_t i = 0; i < n; ++i) {
        s.buf[s.buflen++] = data[i];
        if (s.buflen == 64) {
            sha256Transform(s, s.buf);
            s.buflen = 0;
        }
    }
    s.bitlen += std::uint64_t(n) * 8;
}

void sha256Final(Sha256& s, std::uint8_t out[32]) {
    const std::size_t rem = s.buflen;
    s.buf[rem] = 0x80;
    // Zero-fill from rem+1 up to the 56/120-byte boundary, then the 64-bit
    // big-endian bit length. The rem >= 56 case needs a second 64-byte block.
    const std::size_t boundary = (rem < 56) ? 56 : 120;
    for (std::size_t i = rem + 1; i < boundary; ++i) s.buf[i] = 0x00;
    for (int i = 0; i < 8; ++i) {
        s.buf[boundary + i] = std::uint8_t(s.bitlen >> (56 - 8 * i));
    }
    for (std::size_t off = 0; off < boundary; off += 64) {
        sha256Transform(s, s.buf + off);
    }
    for (int i = 0; i < 8; ++i) {
        out[i * 4 + 0] = std::uint8_t(s.h[i] >> 24);
        out[i * 4 + 1] = std::uint8_t(s.h[i] >> 16);
        out[i * 4 + 2] = std::uint8_t(s.h[i] >> 8);
        out[i * 4 + 3] = std::uint8_t(s.h[i]);
    }
}

}  // namespace

std::string sha256Hex(const std::uint8_t* data, std::size_t n) {
    Sha256 s = {
        {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
         0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u},
        0, 0, {}};
    sha256Update(s, data, n);
    std::uint8_t digest[32];
    sha256Final(s, digest);
    static const char* hex = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (int i = 0; i < 32; ++i) {
        out.push_back(hex[digest[i] >> 4]);
        out.push_back(hex[digest[i] & 0xf]);
    }
    return out;
}

// ---------------------------------------------------------------------------
// encodePng — ARGB top-down rows -> PNG via libpng, hard size bound.
// ---------------------------------------------------------------------------
namespace {

struct PngSink {
    std::string* bytes = nullptr;
    std::size_t max_bytes = 0;
    bool exceeded = false;
};

void pngSinkWriteCb(png_structp png, png_bytep data, png_size_t length) {
    auto* sink = static_cast<PngSink*>(png_get_io_ptr(png));
    if (sink->bytes->size() + length > sink->max_bytes) {
        sink->exceeded = true;
        png_error(png, "resource exhausted: encoded PNG exceeds max_bytes");
        return;  // not reached (png_error longjmps)
    }
    sink->bytes->append(reinterpret_cast<const char*>(data), length);
}

// Suppress libpng's default stderr printing; just unwind to encodePng's
// setjmp. The jmpbuf is armed before any png_* call that can error.
void pngErrCb(png_structp png, png_const_charp /*msg*/) {
    longjmp(png_jmpbuf(png), 1);
}

}  // namespace

bool encodePng(const std::uint8_t* argb_rows, int width, int height,
               int max_bytes, std::vector<std::uint8_t>& out, std::string& err) {
    out.clear();
    err.clear();
    if (argb_rows == nullptr || width <= 0 || height <= 0) {
        err = "encodePng: invalid dimensions or null pixel data";
        return false;
    }
    if (max_bytes <= 0) {
        err = "resource exhausted: max_bytes must be positive";
        return false;
    }

    // ARGB [A,R,G,B] -> PNG RGBA byte order.
    const std::size_t npix = std::size_t(width) * std::size_t(height);
    std::vector<std::uint8_t> rgba(npix * 4);
    for (std::size_t i = 0; i < npix; ++i) {
        const std::uint8_t a = argb_rows[i * 4 + 0];
        rgba[i * 4 + 0] = argb_rows[i * 4 + 1];  // R
        rgba[i * 4 + 1] = argb_rows[i * 4 + 2];  // G
        rgba[i * 4 + 2] = argb_rows[i * 4 + 3];  // B
        rgba[i * 4 + 3] = a;                     // A
    }

    png_structp png =
        png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, pngErrCb, nullptr);
    if (png == nullptr) {
        err = "encodePng: png_create_write_struct failed";
        return false;
    }
    png_infop info = png_create_info_struct(png);
    if (info == nullptr) {
        png_destroy_write_struct(&png, nullptr);
        err = "encodePng: png_create_info_struct failed";
        return false;
    }

    std::string buf;
    PngSink sink{&buf, std::size_t(max_bytes), false};
    // Declared before setjmp so longjmp paths cannot skip its destructor.
    std::vector<png_bytep> rows;
    if (setjmp(png_jmpbuf(png)) != 0) {
        png_destroy_write_struct(&png, &info);
        if (sink.exceeded) {
            err = "resource exhausted: encoded PNG would exceed max_bytes (" +
                  std::to_string(max_bytes) + "); frame rejected, not truncated";
        } else {
            err = "encodePng: libpng write error";
        }
        return false;
    }
    png_set_write_fn(png, &sink, pngSinkWriteCb, nullptr);
    png_set_IHDR(png, info, std::uint32_t(width), std::uint32_t(height), 8,
                 PNG_COLOR_TYPE_RGBA, PNG_COMPRESSION_TYPE_DEFAULT,
                 PNG_FILTER_TYPE_DEFAULT, PNG_INTERLACE_NONE);
    png_write_info(png, info);
    rows.resize(std::size_t(height));
    for (int y = 0; y < height; ++y) {
        rows[y] = reinterpret_cast<png_bytep>(&rgba[std::size_t(y) * width * 4]);
    }
    png_write_image(png, rows.data());
    png_write_end(png, nullptr);
    png_destroy_write_struct(&png, &info);

    // Verify the encoding decodes and matches: same dimensions, same pixels.
    png_image verify{};
    verify.version = PNG_IMAGE_VERSION;  // required by the png_image API
    if (png_image_begin_read_from_memory(&verify, buf.data(), buf.size()) == 0) {
        err = "encodePng: verification failed — encoded bytes do not decode as PNG";
        return false;
    }
    if (int(verify.width) != width || int(verify.height) != height ||
        verify.format != PNG_FORMAT_RGBA) {
        err = "encodePng: verification failed — decoded dimensions/format mismatch";
        return false;
    }
    std::vector<std::uint8_t> decoded(npix * 4);
    if (png_image_finish_read(&verify, nullptr, decoded.data(),
                              png_int_32(width * 4), nullptr) == 0) {
        err = "encodePng: verification failed — decoded pixels unreadable";
        return false;
    }
    if (std::memcmp(decoded.data(), rgba.data(), decoded.size()) != 0) {
        err = "encodePng: verification failed — decoded pixels differ from input";
        return false;
    }

    out.assign(buf.begin(), buf.end());
    return true;
}

// ---------------------------------------------------------------------------
// X11Capture
// ---------------------------------------------------------------------------

struct X11Capture::Display {
    ::Display* xdisplay = nullptr;
    int screen = 0;
};

X11Capture::~X11Capture() { close(); }

DesktopResult<void> X11Capture::open(const std::string& display_str,
                                     const std::string& xauthority,
                                     const CaptureSettings& settings) {
    close();
    settings_ = settings;
    has_shm_ = false;
    backend_ = "none";

    // Honour an explicit xauthority only when it points at a real file;
    // otherwise leave the environment as-is.
    if (!xauthority.empty()) {
        struct stat st{};
        if (stat(xauthority.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
            setenv("XAUTHORITY", xauthority.c_str(), 1);
        }
    }

    ::Display* xdisplay = XOpenDisplay(display_str.empty() ? nullptr : display_str.c_str());
    if (xdisplay == nullptr) {
        return DesktopResult<void>::makeError(
            ErrorCode::Unavailable, "cannot open display '" + display_str + "'");
    }

    auto* impl = new Display{xdisplay, DefaultScreen(xdisplay)};
    display_ = impl;

    // MIT-SHM backend selection (§6): prefer SHM when the extension is
    // present AND a shared-memory segment can actually be allocated here;
    // otherwise record the XGetImage fallback. No mid-session fallback.
    if (settings_.prefer_shm && XShmQueryExtension(xdisplay)) {
        int shmid = shmget(IPC_PRIVATE, 4096, IPC_CREAT | 0600);
        if (shmid >= 0) {
            char* p = static_cast<char*>(shmat(shmid, nullptr, 0));
            const bool shm_usable = (p != reinterpret_cast<char*>(-1));
            if (shm_usable) shmdt(p);
            shmctl(shmid, IPC_RMID, nullptr);
            if (shm_usable) has_shm_ = true;
        }
    }
    backend_ = has_shm_ ? "shm" : "xgetimage";
    return DesktopResult<void>::makeOk();
}

void X11Capture::close() {
    if (display_ != nullptr) {
        xCloseDisplayMaybeDead(display_->xdisplay);
        delete display_;
        display_ = nullptr;
    }
    has_shm_ = false;
    backend_ = "none";
}

DesktopResult<CapturedFrame> X11Capture::capture(CaptureId id) {
    if (display_ == nullptr) {
        return DesktopResult<CapturedFrame>::makeError(
            ErrorCode::NotReady, "capture requested while X11Capture is closed");
    }
    if (!xConnAlive(display_->xdisplay)) {
        return DesktopResult<CapturedFrame>::makeError(
            ErrorCode::Unavailable, "X connection lost: display died");
    }
    ::Display* xdisplay = display_->xdisplay;
    const int screen = display_->screen;

    // Re-query geometry every capture: handles screen-size changes (§6).
    const int width = WidthOfScreen(ScreenOfDisplay(xdisplay, screen));
    const int height = HeightOfScreen(ScreenOfDisplay(xdisplay, screen));
    if (width <= 0 || height <= 0) {
        return DesktopResult<CapturedFrame>::makeError(
            ErrorCode::Unavailable, "display reports non-positive screen geometry");
    }
    const Window root = RootWindow(xdisplay, screen);
    Visual* visual = DefaultVisual(xdisplay, screen);
    const int depth = DefaultDepth(xdisplay, screen);

    std::vector<std::uint8_t> argb(std::size_t(width) * std::size_t(height) * 4);
    XImage* image = nullptr;
    bool shm_active = false;
    XShmSegmentInfo shminfo{};
    int shmid = -1;

    if (has_shm_) {
        image = XShmCreateImage(xdisplay, visual, std::uint32_t(depth), ZPixmap,
                                nullptr, &shminfo,
                                std::uint32_t(width), std::uint32_t(height));
        if (image == nullptr) {
            return DesktopResult<CapturedFrame>::makeError(
                ErrorCode::Unavailable, "XShmCreateImage failed");
        }
        const std::size_t nbytes = std::size_t(height) * image->bytes_per_line;
        shmid = shmget(IPC_PRIVATE, nbytes, IPC_CREAT | 0600);
        if (shmid < 0) {
            XDestroyImage(image);
            return DesktopResult<CapturedFrame>::makeError(
                ErrorCode::Unavailable, "shmget failed for MIT-SHM capture buffer");
        }
        shminfo.shmaddr = static_cast<char*>(shmat(shmid, nullptr, 0));
        if (shminfo.shmaddr == reinterpret_cast<char*>(-1)) {
            shmctl(shmid, IPC_RMID, nullptr);
            XDestroyImage(image);
            return DesktopResult<CapturedFrame>::makeError(
                ErrorCode::Unavailable, "shmat failed for MIT-SHM capture buffer");
        }
        shminfo.shmid = shmid;
        shminfo.readOnly = False;
        image->data = shminfo.shmaddr;
        shm_active = true;
        XShmAttach(xdisplay, &shminfo);
        XSync(xdisplay, False);
    } else {
        image = XGetImage(xdisplay, root, 0, 0, std::uint32_t(width),
                          std::uint32_t(height), AllPlanes, ZPixmap);
        if (image == nullptr) {
            return DesktopResult<CapturedFrame>::makeError(
                ErrorCode::Unavailable, "XGetImage failed");
        }
    }

    if (image->bytes_per_line != width * 4 || image->bits_per_pixel != 32) {
        const std::string msg = "unexpected root-window image format (bpp=" +
                                std::to_string(image->bits_per_pixel) +
                                ", bpl=" + std::to_string(image->bytes_per_line) + ")";
        if (shm_active) {
            XShmDetach(xdisplay, &shminfo);
            shmdt(shminfo.shmaddr);
            shmctl(shmid, IPC_RMID, nullptr);
        }
        XDestroyImage(image);
        return DesktopResult<CapturedFrame>::makeError(ErrorCode::Unavailable, msg);
    }

    bool grabbed = true;
    if (shm_active) {
        grabbed = XShmGetImage(xdisplay, root, image, 0, 0, AllPlanes) != 0;
    }
    if (!grabbed || image->data == nullptr) {
        if (shm_active) {
            XShmDetach(xdisplay, &shminfo);
            shmdt(shminfo.shmaddr);
            shmctl(shmid, IPC_RMID, nullptr);
        }
        XDestroyImage(image);
        return DesktopResult<CapturedFrame>::makeError(
            ErrorCode::Unavailable, "screen grab failed");
    }

    // Convert X11 ZPixmap pixels (little-endian memory order B,G,R,X) into
    // the [A,R,G,B] convention encodePng expects.
    for (int y = 0; y < height; ++y) {
        const std::uint8_t* row =
            reinterpret_cast<const std::uint8_t*>(image->data) +
            std::size_t(y) * image->bytes_per_line;
        for (int x = 0; x < width; ++x) {
            std::uint32_t px = 0;
            std::memcpy(&px, row + std::size_t(x) * 4, 4);
            std::uint8_t* dst = &argb[(std::size_t(y) * width + x) * 4];
            dst[0] = 0xffu;                 // A (opaque root pixels)
            dst[1] = std::uint8_t(px >> 16);  // R
            dst[2] = std::uint8_t(px >> 8);   // G
            dst[3] = std::uint8_t(px);        // B
        }
    }

    if (shm_active) {
        XShmDetach(xdisplay, &shminfo);
        shmdt(shminfo.shmaddr);
        shmctl(shmid, IPC_RMID, nullptr);
    }
    XDestroyImage(image);

    CapturedFrame frame;
    std::string err;
    if (!encodePng(argb.data(), width, height, settings_.max_bytes, frame.png, err)) {
        // §9: max_bytes is the response-size limit — exceeding it is a
        // protocol failure (the response can't be carried), not availability.
        // Other encode failures (bad dims, libpng/zlib init) stay Unavailable.
        const ErrorCode code = (err.rfind("resource exhausted", 0) == 0)
                                   ? ErrorCode::ProtocolError
                                   : ErrorCode::Unavailable;
        return DesktopResult<CapturedFrame>::makeError(code, err);
    }
    frame.id = id;
    frame.width = width;
    frame.height = height;
    frame.timestamp_ms = std::uint64_t(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count());
    frame.sha256 = sha256Hex(frame.png.data(), frame.png.size());
    return DesktopResult<CapturedFrame>::makeOk(std::move(frame));
}

}  // namespace desktop