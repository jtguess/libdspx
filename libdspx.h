// libdspx.h
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  uint16_t fmt_type;      // 1 = PCM, 3 = IEEE float
  uint16_t num_channels;
  uint32_t sample_rate;
  uint32_t byte_rate;
  uint16_t block_align;
  uint16_t bits_per_sample;
} dspx_wav_info;

typedef struct {
  int num_channels;
  int num_frames;
  float **data; // [channels][frame]
} dspx_buffer;

// Returns 0 on success, non-zero on error
int dspx_wav_load(const char *path, dspx_buffer **out_buf, dspx_wav_info *out_info);

// Free buffer returned by dspx_wav_load
void dspx_buffer_free(dspx_buffer *buf);

#ifdef __cplusplus
}
#endif
