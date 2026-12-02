#pragma once
#include <cstdint>

// ABI is scalar and pointer-only: FFmpeg is compiled with ordinary int
// enums and Vita's runtime with short enums. Decoder-owned data remains
// valid until the next call. Only MPEG-PS/Sofdec video and ADX audio are
// admitted; the caller owns timing, presentation, and guest state.
extern "C" {
struct VitaMovieFrame {
    uint32_t kind; // 1 = planar YUV420 video; 2 = signed 16-bit planar audio
    uint32_t width,height,samples,rate,channels;
    int64_t duration_us; // 0 if unknown
    int64_t pts_us; // INT64_MIN if not present
    const uint8_t* plane[3];
    int32_t stride[3];
    uint32_t full_range;
};
void* vita_movie_open(const char* path);
// Explicit native MPEG slice worker count (1 or 2), for codec parity tests.
void* vita_movie_open_workers(const char* path,unsigned workers);
// Native preview decode with MPEG reduced-resolution IDCT (0 = full size).
void* vita_movie_open_scaled(const char* path,unsigned workers,unsigned lowres);
void vita_movie_close(void* decoder);
const char* vita_movie_last_error(); // thread-local open stage and FFmpeg error
int vita_movie_next(void* decoder,VitaMovieFrame* frame); // 1 frame, 0 EOF, -1 invalid
}
