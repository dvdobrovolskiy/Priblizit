#pragma once
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include "protocol.h"
enum { WIDTH = 480, HEIGHT = 360, STRIDE = WIDTH * 3 };
typedef struct {
  BYTE bgr[HEIGHT][STRIDE];
} Frame;
typedef struct Imaging Imaging;
typedef struct Camera Camera;
Imaging *imaging(void);
void release_imaging(Imaging *im);
int encode(Imaging *im, Frame *src, BYTE *data);
int decode(Imaging *im, const BYTE *data, int length, Frame *dst);
Camera *open_camera(void);
int capture(Camera *c, Frame *dst);
void close_camera(Camera *c);
typedef struct Audio Audio;
Audio *open_audio(int input);
void close_audio(Audio *a);
int record_audio(Audio *a, BYTE *pcm);
void play_audio(Audio *a, const BYTE *pcm);
