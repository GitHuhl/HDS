// fx_wav.c -- WAV file decoding for the FX bus (NAM cab IRs) and the sequencer's audio clips.
// File I/O and malloc: call only from the main or a loader thread, never the audio thread. Kept
// out of fx_chain.c so the effect DSP files build and link without it.
#include "fx/fx_chain.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Reads an entire WAV file into a newly malloc'd interleaved float buffer. Moved here (from
// sequencer.c, its original home) because it now has TWO independent callers that don't share a
// translation unit: sequencer.c's own audio lanes (standalone-only, via hds_standalone.c) and
// FX_TYPE_NAM's cab IR loader just below (needed in every translation unit that runs the FX bus at
// all, including both CLAP plugins) -- fx_chain.c is the one file already #include'd by all three
// (backend.c, hence hds_standalone.c and clap_plugin.c, plus hds_fx_plugin.c directly), so this is
// where a function two of them need independently of each other has to live. Deliberately OUTSIDE
// the `#if HDS_NAM_ENABLED` guard just below -- sequencer.c's own use of it has nothing to do with
// NAM at all, so it must stay available even in a hypothetical build with NAM compiled out.
// Deliberately separate from load_sample_slot() (which only caches a short pre-roll and hands the
// rest to on-demand disk streaming) -- an audio lane's whole clip lives in RAM at once, so this is
// a plain one-shot full-file decode. Keeps every channel present in the file (unlike the sampler's
// mono/stereo-only pre-roll) since the caller, not this loader, should decide how to handle >2
// channels. Returns NULL on any failure (out_frames/out_channels/out_sample_rate left at 0).
float *seq_audio_load_wav_from_disk(const char *path, int *out_frames, int *out_channels, int *out_sample_rate) {
    *out_frames = 0; *out_channels = 0; *out_sample_rate = 0;
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "[seq-audio] failed to open '%s': %s\n", path, strerror(errno)); return NULL; }

    char chunk_id[4];
    fseek(f, 12, SEEK_SET);
    if (fread(chunk_id, 1, 4, f) != 4) { fclose(f); return NULL; }
    while (strncmp(chunk_id, "fmt ", 4) != 0) {
        unsigned int chunk_size;
        if (fread(&chunk_size, 4, 1, f) != 1) { fclose(f); return NULL; }
        fseek(f, chunk_size, SEEK_CUR);
        if (fread(chunk_id, 1, 4, f) != 4) { fclose(f); return NULL; }
    }

    unsigned int subchunk1_size; unsigned short audio_format, num_channels;
    unsigned int sample_rate, byte_rate; unsigned short block_align, bits_per_sample;
    if (fread(&subchunk1_size, 4, 1, f) != 1) { fclose(f); return NULL; }
    if (fread(&audio_format, 2, 1, f) != 1) { fclose(f); return NULL; }
    if (fread(&num_channels, 2, 1, f) != 1) { fclose(f); return NULL; }
    if (fread(&sample_rate, 4, 1, f) != 1) { fclose(f); return NULL; }
    if (fread(&byte_rate, 4, 1, f) != 1) { fclose(f); return NULL; }
    if (fread(&block_align, 2, 1, f) != 1) { fclose(f); return NULL; }
    if (fread(&bits_per_sample, 2, 1, f) != 1) { fclose(f); return NULL; }
    (void)byte_rate; (void)block_align;

    if (audio_format != 1 && audio_format != 3) {
        fprintf(stderr, "[seq-audio] '%s': unsupported WAV format tag %u (need 1=PCM or 3=float)\n", path, audio_format);
        fclose(f); return NULL;
    }
    if (audio_format == 1 && bits_per_sample != 16 && bits_per_sample != 24 && bits_per_sample != 32) {
        fprintf(stderr, "[seq-audio] '%s': unsupported %u-bit PCM\n", path, bits_per_sample);
        fclose(f); return NULL;
    }
    if (audio_format == 3 && bits_per_sample != 32) {
        fprintf(stderr, "[seq-audio] '%s': float WAV must be 32-bit\n", path);
        fclose(f); return NULL;
    }
    if (num_channels == 0) { fclose(f); return NULL; }
    if (subchunk1_size > 16) fseek(f, subchunk1_size - 16, SEEK_CUR);

    if (fread(chunk_id, 1, 4, f) != 4) { fclose(f); return NULL; }
    while (strncmp(chunk_id, "data", 4) != 0) {
        unsigned int chunk_size;
        if (fread(&chunk_size, 4, 1, f) != 1) { fclose(f); return NULL; }
        fseek(f, chunk_size, SEEK_CUR);
        if (fread(chunk_id, 1, 4, f) != 4) { fclose(f); return NULL; }
    }
    unsigned int data_size;
    if (fread(&data_size, 4, 1, f) != 1) { fclose(f); return NULL; }

    int bytes_per_sample = bits_per_sample / 8;
    unsigned int total_frames = data_size / (unsigned int)(num_channels * bytes_per_sample);
    if (total_frames == 0) { fclose(f); return NULL; }

    float *pcm = malloc((size_t)total_frames * num_channels * sizeof(float));
    if (!pcm) { fprintf(stderr, "[seq-audio] '%s': out of memory (%u frames x %u ch)\n", path, total_frames, num_channels); fclose(f); return NULL; }

    for (unsigned int i = 0; i < total_frames * num_channels; i++) {
        float sample = 0.0f;
        bool ok = true;
        if (audio_format == 1) {
            if (bits_per_sample == 16) {
                short raw16;
                if (fread(&raw16, 2, 1, f) != 1) ok = false; else sample = (float)raw16 / 32768.0f;
            } else if (bits_per_sample == 24) {
                unsigned char b24[3];
                if (fread(b24, 1, 3, f) != 3) ok = false;
                else { int v = (b24[0] << 8) | (b24[1] << 16) | (b24[2] << 24); sample = (float)v / 2147483648.0f; }
            } else {
                int raw32;
                if (fread(&raw32, 4, 1, f) != 1) ok = false; else sample = (float)raw32 / 2147483648.0f;
            }
        } else {
            if (fread(&sample, 4, 1, f) != 1) ok = false;
        }
        if (!ok) { fprintf(stderr, "[seq-audio] '%s': truncated read at sample %u\n", path, i); free(pcm); fclose(f); return NULL; }
        pcm[i] = sample;
    }
    fclose(f);
    *out_frames = (int)total_frames;
    *out_channels = (int)num_channels;
    *out_sample_rate = (int)sample_rate;
    return pcm;
}
