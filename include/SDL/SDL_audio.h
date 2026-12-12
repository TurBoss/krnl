// Minimal SDL2 audio API declarations for krnl
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint16_t SDL_AudioFormat;

#define AUDIO_U8     0x0008u
#define AUDIO_S8     0x8008u
#define AUDIO_U16LSB 0x0010u
#define AUDIO_S16LSB 0x8010u
#define AUDIO_U16MSB 0x1010u
#define AUDIO_S16MSB 0x9010u
#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
#define AUDIO_S16SYS AUDIO_S16MSB
#else
#define AUDIO_S16SYS AUDIO_S16LSB
#endif

typedef void (*SDL_AudioCallback)(void* userdata, uint8_t* stream, int len);

typedef struct SDL_AudioSpec {
    int               freq;
    SDL_AudioFormat   format;
    uint8_t           channels;
    uint8_t           silence;
    uint16_t          samples;
    uint16_t          padding;
    uint32_t          size;
    SDL_AudioCallback callback;
    void*             userdata;
} SDL_AudioSpec;

int  SDL_OpenAudio(SDL_AudioSpec* desired, SDL_AudioSpec* obtained);
void SDL_PauseAudio(int pause_on);
void SDL_LockAudio(void);
void SDL_UnlockAudio(void);
void SDL_CloseAudio(void);

#ifdef __cplusplus
}
#endif
