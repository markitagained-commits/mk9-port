// bc_decode.h (fix/play-crash, build 4): BC1-BC5 block decoders for the guard's BC fallback (devices without
// textureCompressionBC, e.g. Mali-G68). Plain C, no allocation, used by mk9guard.c and its host test.
// Same math as the renderer's own CPU path (app/src/renut_engine/gpu/render/format.cpp, DecodeColorBlock /
// DecodeAlphaBlock): 565 endpoints expanded with rounding, BC1 3-colour mode only when c0 <= c1 (BC2/BC3 colour is
// always 4-colour), BC4/BC5 8- or 6-value palettes.
#ifndef MK9_BC_DECODE_H
#define MK9_BC_DECODE_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>

// What a BC image is decoded to.
typedef enum {
  BCK_NONE = 0,
  BCK_BC1_RGBA,  // -> RGBA8 (code 3 transparent black in 3-colour mode)
  BCK_BC1_RGB,   // -> RG8: the only BC1_RGB user is k_CTX1 (sa2_native_draws TranscodeCtx1: X in red, Y in green)
  BCK_BC2,       // -> RGBA8
  BCK_BC3,       // -> RGBA8
  BCK_BC4,       // -> R8
  BCK_BC5,       // -> RG8
} BcKind;

static inline uint32_t bc_block_bytes(BcKind k) { return (k == BCK_BC1_RGBA || k == BCK_BC1_RGB || k == BCK_BC4) ? 8u : 16u; }
static inline uint32_t bc_out_bpp(BcKind k) {
  switch (k) { case BCK_BC4: return 1; case BCK_BC5: case BCK_BC1_RGB: return 2; case BCK_NONE: return 0; default: return 4; }
}

static inline uint8_t bc_expand(uint32_t v, uint32_t bits) { uint32_t m = (1u << bits) - 1; return (uint8_t)((v * 255u + m / 2) / m); }

// 4x4 RGBA palette-indexed colour block into a 16-texel RGBA array (row-major).
static inline void bc_color_block(const uint8_t* s, uint8_t out[16][4], int four_only, int transparent_ok) {
  uint16_t c0 = (uint16_t)(s[0] | (s[1] << 8)), c1 = (uint16_t)(s[2] | (s[3] << 8));
  uint32_t bits = (uint32_t)s[4] | ((uint32_t)s[5] << 8) | ((uint32_t)s[6] << 16) | ((uint32_t)s[7] << 24);
  uint8_t p[4][4];
  p[0][0] = bc_expand((c0 >> 11) & 31, 5); p[0][1] = bc_expand((c0 >> 5) & 63, 6); p[0][2] = bc_expand(c0 & 31, 5);
  p[1][0] = bc_expand((c1 >> 11) & 31, 5); p[1][1] = bc_expand((c1 >> 5) & 63, 6); p[1][2] = bc_expand(c1 & 31, 5);
  p[0][3] = p[1][3] = 255;
  if (c0 > c1 || four_only) {
    for (int c = 0; c < 3; c++) {
      p[2][c] = (uint8_t)((2 * p[0][c] + p[1][c] + 1) / 3);
      p[3][c] = (uint8_t)((p[0][c] + 2 * p[1][c] + 1) / 3);
    }
    p[2][3] = p[3][3] = 255;
  } else {
    for (int c = 0; c < 3; c++) { p[2][c] = (uint8_t)((p[0][c] + p[1][c] + 1) / 2); p[3][c] = 0; }
    p[2][3] = 255; p[3][3] = transparent_ok ? 0 : 255;
  }
  for (int i = 0; i < 16; i++) memcpy(out[i], p[(bits >> (2 * i)) & 3], 4);
}

// BC4-style 8-byte block (BC3 alpha, BC4 red, BC5 red/green) into 16 values.
static inline void bc_alpha_block(const uint8_t* s, uint8_t out[16]) {
  uint32_t a0 = s[0], a1 = s[1]; uint8_t p[8];
  p[0] = (uint8_t)a0; p[1] = (uint8_t)a1;
  if (a0 > a1) { for (uint32_t i = 1; i < 7; i++) p[i + 1] = (uint8_t)(((7 - i) * a0 + i * a1 + 3) / 7); }
  else { for (uint32_t i = 1; i < 5; i++) p[i + 1] = (uint8_t)(((5 - i) * a0 + i * a1 + 2) / 5); p[6] = 0; p[7] = 255; }
  uint64_t bits = 0; for (int i = 0; i < 6; i++) bits |= (uint64_t)s[2 + i] << (8 * i);
  for (int i = 0; i < 16; i++) out[i] = p[(bits >> (3 * i)) & 7];
}

// One block -> 16 texels of bc_out_bpp(k) bytes each (row-major 4x4).
static inline void bc_decode_block(BcKind k, const uint8_t* s, uint8_t* texels) {
  uint8_t c[16][4], a[16], g[16]; uint32_t bpp = bc_out_bpp(k);
  switch (k) {
    case BCK_BC1_RGBA: bc_color_block(s, c, 0, 1); memcpy(texels, c, 64); break;
    case BCK_BC1_RGB: bc_color_block(s, c, 0, 0); for (int i = 0; i < 16; i++) { texels[i * 2] = c[i][0]; texels[i * 2 + 1] = c[i][1]; } break;
    case BCK_BC2:
      bc_color_block(s + 8, c, 1, 0);
      for (int i = 0; i < 16; i++) c[i][3] = (uint8_t)(((s[i / 2] >> (4 * (i & 1))) & 15) * 17);
      memcpy(texels, c, 64); break;
    case BCK_BC3: bc_color_block(s + 8, c, 1, 0); bc_alpha_block(s, a); for (int i = 0; i < 16; i++) c[i][3] = a[i]; memcpy(texels, c, 64); break;
    case BCK_BC4: bc_alpha_block(s, a); memcpy(texels, a, 16); break;
    case BCK_BC5: bc_alpha_block(s, a); bc_alpha_block(s + 8, g); for (int i = 0; i < 16; i++) { texels[i * 2] = a[i]; texels[i * 2 + 1] = g[i]; } break;
    default: memset(texels, 0, 16 * (bpp ? bpp : 4)); break;
  }
}

// Decodes a w x h texel rectangle stored as BC blocks (row_blocks blocks per row in src, src_size bytes available)
// into dst (dst_pitch bytes per row, tightly packed texels of bc_out_bpp(k)). Edge blocks are clipped to w x h.
// Returns 0 on success, -1 if src is too small (nothing past src_size is ever read; missing blocks decode as zero).
static inline int bc_decode_rect(BcKind k, const uint8_t* src, size_t src_size, uint32_t row_blocks, uint32_t w, uint32_t h,
                                 uint8_t* dst, size_t dst_pitch) {
  uint32_t bb = bc_block_bytes(k), bpp = bc_out_bpp(k), bw = (w + 3) / 4, bh = (h + 3) / 4; int short_src = 0;
  uint8_t t[64];
  for (uint32_t by = 0; by < bh; by++)
    for (uint32_t bx = 0; bx < bw; bx++) {
      size_t off = ((size_t)by * row_blocks + bx) * bb;
      if (off + bb > src_size) { memset(t, 0, sizeof t); short_src = 1; } else bc_decode_block(k, src + off, t);
      for (uint32_t y = 0; y < 4 && by * 4 + y < h; y++) {
        uint32_t n = (w - bx * 4) < 4 ? (w - bx * 4) : 4;
        memcpy(dst + (size_t)(by * 4 + y) * dst_pitch + (size_t)bx * 4 * bpp, t + (size_t)y * 4 * bpp, (size_t)n * bpp);
      }
    }
  return short_src ? -1 : 0;
}
#endif
