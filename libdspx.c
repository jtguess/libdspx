#include <stdatomic.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

typedef struct {
  uint16_t fmt_type;
  uint16_t num_channels;
  uint32_t sample_rate;
  uint32_t byte_rate;
  uint16_t block_align;
  uint16_t bits_per_sample;
} WavFmtInfo;

typedef struct {
  int num_channels;
  int num_frames;
  float **data;
} AudioBuffer;

typedef void (*decoder_planar_fn)(const uint8_t *in, AudioBuffer *out, int frames, int channels);

void decode_pcm16_planar(const uint8_t *in, AudioBuffer *out, int frames, int channels);
void decode_pcm24_planar(const uint8_t *in, AudioBuffer *out, int frames, int channels);
void decode_pcm32_planar(const uint8_t *in, AudioBuffer *out, int frames, int channels);
void decode_f32_planar(const uint8_t *in, AudioBuffer *out, int frames, int channels);

static AudioBuffer *ab_alloc(int channels, int frames) {
  AudioBuffer *ab = (AudioBuffer*)malloc(sizeof *ab);
  if (!ab) return NULL;
  ab->num_channels = channels;
  ab->num_frames = frames;
  ab->data = (float**)malloc((size_t)channels * sizeof *ab->data);
  if (!ab->data) { free(ab); return NULL; }
  for (int ch = 0; ch < channels; ch++) {
    ab->data[ch] = (float*)malloc((size_t)frames * sizeof *ab->data[ch]);
    if (!ab->data[ch]) {
      for (int k = 0; k < ch; k++) free(ab->data[k]);
      free(ab->data); free(ab); return NULL;
    }
  }
  return ab;
}

static void ab_free(AudioBuffer *ab) {
  if (!ab) return;
  for (int ch = 0; ch < ab->num_channels; ch++) {
    free(ab->data);
    free(ab);
  }
}

// reads 4 bytes from file, little endian
static int read_u32_le(FILE *fp, uint32_t *v) {
  uint8_t b[4];
  if (fread(b, 1, 4, fp) != 4) {
    return 0;
  }
  *v = (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
  return 1;
}

// reads 2 bytes from file, little endian
static int read_u16_le(FILE *fp, uint16_t *v) {
  uint8_t b[2];
  if (fread(b, 1, 2, fp) != 2) {
    return 0;
  }
  *v = (uint16_t)b[0] | ((uint16_t)b[1] << 8);
  return 1;
}

int main() {
  const char *path = "input.wav";
  FILE *fp = fopen(path, "rb");
  if (!fp) {
    perror("open");
    return 1;
  }

  char riff[4], wave[4];
  uint32_t riff_size;

  // ensure file starts with "RIFF" (4 bytes)
  if (fread(riff, 1, 4, fp) != 4 || memcmp(riff, "RIFF", 4) != 0) {
    fprintf(stderr, "Not RIFF\n");
    return 1;
  }

  // read file size (4 bytes)
  if (!read_u32_le(fp, &riff_size)) {
    fprintf(stderr, "Short file\n");
    return 1;
  }

  // read "WAVE" (4 bytes)
  if (fread(wave, 1, 4, fp) != 4 || memcmp(riff, "WAVE", 4) != 0) {
    fprintf(stderr, "Not WAVE\n");
    return 1;
  }

  // scan chunks until we find fmt and data
  WavFmtInfo fmt = {0};
  long data_offset = -1;
  uint32_t data_size = 0;

  while (1) {
    char id[4];
    uint32_t size;

    // "fmt "
    if (fread(id, 1, 4, fp) != 4) {
      // EOF
      break;
    }

    // fmt length (bytes)
    if (!read_u32_le(fp, &size)) {
      fprintf(stderr, "Truncated chunk\n");
      return 1;
    }

    if (!memcmp(id, "fmt ", 4)) {
      // read fmt body
      // fmt length?
      if (!read_u16_le(fp, &fmt.fmt_type)) {fprintf(stderr, "fmt read err\n"); return 1;}
      if (!read_u16_le(fp, &fmt.num_channels)) return 1;
      if (!read_u32_le(fp, &fmt.sample_rate)) return 1;
      uint32_t byte_rate;
      if (!read_u32_le(fp, &byte_rate)) return 1;
      if (!read_u16_le(fp, &fmt.block_align)) return 1;
      if (!read_u16_le(fp, &fmt.bits_per_sample)) return 1;

      // skip any fmt extension bytes for now
      uint32_t consumed = 16; //bytes
      if (size > consumed) {
        fseek(fp, (long)(size - consumed), SEEK_CUR);
      }
    }
    else if (!memcmp(id, "data", 4)) {
      data_offset = ftell(fp);
      data_size = size;
      // break here, sample bytes follow immediately
      break;
    }
    else {
      // skip unknown chunk
      fseek(fp, (long)size, SEEK_CUR);
    }

    // if odd, skip one pad byte to even size
    if (size & 1) {
      fseek(fp, 1, SEEK_CUR);
    }
  }

  if (fmt.num_channels == 0 || data_offset < 0) {
    fprintf(stderr, "Missing fmt or data chunk\n");
    return 1;
  }

  // compute frame count / basic validation
  const int channels = fmt.num_channels;
  const int bps = fmt.bits_per_sample;
  const int bytes_per_sample = bps / 8;
  const int block_align = channels * bytes_per_sample;
  if (block_align == 0 || (data_size % block_align) != 0) {
    fprintf(stderr, "Corrupt data size or unsupported bit length\n");
    return 1;
  }
  const int frames = (int)(data_size / block_align);

  // --- Read raw sample bytes ---
  if (fseek(fp, data_offset, SEEK_SET) != 0) {
    perror("seek data");
    return 1;
  }
  uint8_t *raw = (uint8_t*)malloc(data_size);
  if (!raw) {
    fprintf(stderr, "OOM raw\n");
    return 1;
  }
  if (fread(raw, 1, data_size, fp) != data_size) {
    fprintf(stderr, "Short read\n");
    free(raw);
    return 1;
  }
  fclose(fp);

  // Allocate audio buffer
  AudioBuffer *ab = ab_alloc(channels, frames);
  if (!ab) { fprintf(stderr, "OOM AudioBuffer\n"); free(raw); return 1;}

  // Choose decoder
  decoder_planar_fn dec = NULL;
  if (fmt.fmt_type == 1) { // fmt type PCM Integer
    if (bps == 16) dec = decode_pcm16_planar;
    else if (bps == 24) dec = decode_pcm24_planar;
    else if (bps == 32) dec = decode_pcm32_planar;
  } else if (fmt.fmt_type == 3) { // fmt type IEEE float
    if (bps == 32) dec = decode_f32_planar;
    // maybe support bps 64 later
  }
  if (!dec) {
    fprintf(stderr, "Unsupported WAV format: fmt=%u, bits=%u\n", fmt.fmt_type, bps);
    // free and exit
    free(raw); ab_free(ab); return 1;
  }

  // decode raw samples
  dec(raw, ab, frames, channels);

  free(raw);
  ab_free(ab);
}



void decode_pcm32_planar(const uint8_t *in, AudioBuffer *out, int frames, int channels) {
    const int bytes_per_sample = 4;
    const int frame_bytes = channels * bytes_per_sample;
    const float inv_scale = 1.0f / 2147483648.0f; // 2^31

    for (int i = 0; i < frames; i++) {
        const uint8_t *p = in + i * frame_bytes;
        for (int j = 0; j < channels; j++) {
            const uint8_t *s = p + j * bytes_per_sample;
            // assemble 4 bytes, little-endian
            int32_t v = (int32_t)((uint32_t)s[0] |
                                  ((uint32_t)s[1] << 8)  |
                                  ((uint32_t)s[2] << 16) |
                                  ((uint32_t)s[3] << 24));

            // normalize between -1, 1
            out->data[j][i] = (float)v * inv_scale;
        }
    }
}

void decode_pcm16_planar(const uint8_t *in, AudioBuffer *out, int frames, int channels) {
  const int bytes_per_sample = 2;
  const int frame_bytes = channels * bytes_per_sample;
  const float inv_scale = 1.0f / 32768.0f;

  for (int i = 0; i < frames; i++) {
    const uint8_t *p = in + i * frame_bytes;
    for (int j = 0; j < channels; j++) {
      const uint8_t *s = p + j * bytes_per_sample;
      // assemble 2 bytes, little-endian
      int16_t sample = (int16_t)( (uint16_t)s[0] | ((uint16_t)s[1] << 8));
      // normalize between -1, 1
      out->data[j][i] = (float) sample * inv_scale; 
    }
  }
}

void decode_pcm24_planar(const uint8_t *in, AudioBuffer *out, int frames, int channels) {
  const int bytes_per_sample = 3;
  const int frame_bytes = channels * bytes_per_sample;
  const float inv_scale = 1.0f / 8388608.0f; // 2^23
  
  for (int i = 0; i < frames; i++) {
    const uint8_t *p = in + (size_t)i * frame_bytes;
    for (int j = 0; j < channels; j++) {
      const uint8_t *s = p + j * bytes_per_sample;
      // assemble 3 bytes, little endian
      int32_t sample = (int32_t)((uint32_t)s[0] | ((uint32_t)s[1] << 8) | ((uint32_t)s[2] << 16));
      // sign-extend bit 23
      if (sample & 0x00800000) sample |= 0xFF000000;
      // normalize between -1, 1
      out->data[j][i] = (float)sample * inv_scale;
    }
  }
}

void decode_f32_planar(const uint8_t *in, AudioBuffer *out, int frames, int channels) {
  const int bytes_per_sample = 4;
  const int frame_bytes = channels * bytes_per_sample;

  for (int i = 0; i < frames; i++) {
    const uint8_t *p = in + (size_t)i * frame_bytes;
    for (int ch = 0; ch < channels; ch++) {
      const uint8_t *s = p + ch * bytes_per_sample;
      uint32_t sample = (uint32_t)s[0] | ((uint32_t)s[1] << 8) | ((uint32_t)s[2] << 16) | ((uint32_t)s[3] << 24);
      float f; memcpy(&f, &sample, sizeof f);
      if (!isfinite(f)) f = 0.0f;
      out->data[ch][i] = f;
      // TODO potentially clamp to -1, 1
    }
  }
}

