#include "media.h"
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wincodec.h>
#include <mmsystem.h>
#include <stdlib.h>

#define RELEASE(p)                                                                                 \
  do {                                                                                             \
    if (p) {                                                                                       \
      (p)->lpVtbl->Release(p);                                                                     \
      (p) = NULL;                                                                                  \
    }                                                                                              \
  } while (0)
#define CHECK(expr)                                                                                \
  do {                                                                                             \
    if (FAILED(expr))                                                                              \
      goto done;                                                                                   \
  } while (0)

struct Imaging {
  IWICImagingFactory *factory;
};
Imaging *imaging(void) {
  Imaging *im = calloc(1, sizeof *im);
  if (!im)
    return NULL;
  if (FAILED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                              &IID_IWICImagingFactory, (void **)&im->factory))) {
    free(im);
    return NULL;
  }
  return im;
}
void release_imaging(Imaging *im) {
  if (im) {
    RELEASE(im->factory);
    free(im);
  }
}
int encode(Imaging *im, Frame *src, BYTE *data) {
  IWICStream *s = NULL;
  IWICBitmapEncoder *enc = NULL;
  IWICBitmapFrameEncode *frame = NULL;
  IPropertyBag2 *options = NULL;
  WICPixelFormatGUID fmt = GUID_WICPixelFormat24bppBGR;
  ULONG n = 0;
  ULARGE_INTEGER end = {0};
  LARGE_INTEGER zero = {0};
  if (!im)
    return 0;
  CHECK(IWICImagingFactory_CreateStream(im->factory, &s));
  CHECK(IWICStream_InitializeFromMemory(s, data, MAX_MEDIA));
  CHECK(IWICImagingFactory_CreateEncoder(im->factory, &GUID_ContainerFormatJpeg, NULL, &enc));
  CHECK(IWICBitmapEncoder_Initialize(enc, (IStream *)s, WICBitmapEncoderNoCache));
  CHECK(IWICBitmapEncoder_CreateNewFrame(enc, &frame, &options));
  PROPBAG2 prop = {0};
  prop.pstrName = L"ImageQuality";
  VARIANT quality = {0};
  quality.vt = VT_R4;
  quality.fltVal = 0.61f;
  CHECK(IPropertyBag2_Write(options, 1, &prop, &quality));
  CHECK(IWICBitmapFrameEncode_Initialize(frame, options));
  CHECK(IWICBitmapFrameEncode_SetSize(frame, WIDTH, HEIGHT));
  CHECK(IWICBitmapFrameEncode_SetPixelFormat(frame, &fmt));
  if (!IsEqualGUID(&fmt, &GUID_WICPixelFormat24bppBGR))
    goto done;
  CHECK(IWICBitmapFrameEncode_WritePixels(frame, HEIGHT, STRIDE, sizeof *src, (BYTE *)src));
  CHECK(IWICBitmapFrameEncode_Commit(frame));
  CHECK(IWICBitmapEncoder_Commit(enc));
  CHECK(IStream_Seek((IStream *)s, zero, STREAM_SEEK_CUR, &end));
  if (end.QuadPart <= MAX_MEDIA)
    n = end.LowPart;
done:
  RELEASE(options);
  RELEASE(frame);
  RELEASE(enc);
  RELEASE(s);
  return (int)n;
}
int decode(Imaging *im, const BYTE *data, int length, Frame *dst) {
  if (!im || length < 4 || data[0] != 255 || data[1] != 216)
    return 0;
  IWICStream *s = NULL;
  IWICBitmapDecoder *dec = NULL;
  IWICBitmapFrameDecode *frame = NULL;
  IWICBitmapSource *pixels = NULL;
  int ok = 0;
  UINT w, h;
  CHECK(IWICImagingFactory_CreateStream(im->factory, &s));
  CHECK(IWICStream_InitializeFromMemory(s, (BYTE *)data, length));
  CHECK(IWICImagingFactory_CreateDecoder(im->factory, &GUID_ContainerFormatJpeg, NULL, &dec));
  CHECK(IWICBitmapDecoder_Initialize(dec, (IStream *)s, WICDecodeMetadataCacheOnDemand));
  CHECK(IWICBitmapDecoder_GetFrame(dec, 0, &frame));
  CHECK(IWICBitmapFrameDecode_GetSize(frame, &w, &h));
  if (w != WIDTH || h != HEIGHT)
    goto done;
  CHECK(WICConvertBitmapSource(&GUID_WICPixelFormat24bppBGR, (IWICBitmapSource *)frame, &pixels));
  CHECK(IWICBitmapSource_CopyPixels(pixels, NULL, STRIDE, sizeof *dst, (BYTE *)dst));
  ok = 1;
done:
  RELEASE(pixels);
  RELEASE(frame);
  RELEASE(dec);
  RELEASE(s);
  return ok;
}

struct Camera {
  IMFMediaSource *source;
  IMFSourceReader *reader;
  int w, h, stride, x_offset[WIDTH];
  LONGLONG next;
};
#define VIDEO MF_SOURCE_READER_FIRST_VIDEO_STREAM
void close_camera(Camera *c) {
  if (!c)
    return;
  RELEASE(c->reader);
  if (c->source)
    IMFMediaSource_Shutdown(c->source);
  RELEASE(c->source);
  free(c);
  MFShutdown();
}
Camera *open_camera(void) {
  if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_FULL)))
    return NULL;
  IMFAttributes *attr = NULL;
  IMFActivate **devices = NULL;
  IMFMediaType *rgb = NULL, *current = NULL, *best = NULL;
  UINT32 count = 0;
  UINT64 size = 0;
  int selected = 0, score = INT_MAX;
  Camera *c = calloc(1, sizeof *c);
  if (!c) {
    MFShutdown();
    return NULL;
  }
  CHECK(MFCreateAttributes(&attr, 2));
  CHECK(IMFAttributes_SetGUID(attr, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
                              &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID));
  CHECK(MFEnumDeviceSources(attr, &devices, &count));
  for (UINT32 i = 0; i < count && !c->source; i++)
    IMFActivate_ActivateObject(devices[i], &IID_IMFMediaSource, (void **)&c->source);
  if (!c->source)
    goto done;
  CHECK(IMFAttributes_SetUINT32(attr, &MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE));
  CHECK(MFCreateSourceReaderFromMediaSource(c->source, attr, &c->reader));
  for (DWORD i = 0; i < 256; i++) {
    IMFMediaType *t = NULL;
    if (FAILED(IMFSourceReader_GetNativeMediaType(c->reader, VIDEO, i, &t)))
      break;
    if (SUCCEEDED(IMFMediaType_GetUINT64(t, &MF_MT_FRAME_SIZE, &size))) {
      int w = (int)(size >> 32), h = (int)(UINT32)size;
      if (w > 0 && h > 0 && w <= 4096 && h <= 4096) {
        UINT64 rate = 0;
        IMFMediaType_GetUINT64(t, &MF_MT_FRAME_RATE, &rate);
        double fps = (UINT32)rate ? (double)(rate >> 32) / (UINT32)rate : 0;
        /* Prefer 30 fps over a slower mode at the same or a nearby size. */
        int d = abs(w - 640) + abs(h - 480) + (int)(max(0.0, 30.0 - fps) * 32);
        if (w < WIDTH || h < HEIGHT)
          d += 800;
        if (fps > 31)
          d += 10;
        if (d < score) {
          RELEASE(best);
          best = t;
          t = NULL;
          score = d;
        }
      }
    }
    RELEASE(t);
  }
  if (best)
    IMFSourceReader_SetCurrentMediaType(c->reader, VIDEO, NULL, best);
  CHECK(MFCreateMediaType(&rgb));
  CHECK(IMFMediaType_SetGUID(rgb, &MF_MT_MAJOR_TYPE, &MFMediaType_Video));
  CHECK(IMFMediaType_SetGUID(rgb, &MF_MT_SUBTYPE, &MFVideoFormat_RGB32));
  CHECK(IMFSourceReader_SetCurrentMediaType(c->reader, VIDEO, NULL, rgb));
  CHECK(IMFSourceReader_GetCurrentMediaType(c->reader, VIDEO, &current));
  CHECK(IMFMediaType_GetUINT64(current, &MF_MT_FRAME_SIZE, &size));
  c->w = (int)(size >> 32);
  c->h = (int)(UINT32)size;
  if (c->w < 1 || c->w > 4096 || c->h < 1 || c->h > 4096)
    goto done;
  UINT32 stride = 0;
  if (FAILED(IMFMediaType_GetUINT32(current, &MF_MT_DEFAULT_STRIDE, &stride)))
    stride = (UINT32)(-c->w * 4);
  c->stride = (int)stride;
  if (c->stride > 32768 || c->stride < -32768 || abs(c->stride) < c->w * 4)
    goto done;
  int crop = min(c->w, c->h * WIDTH / HEIGHT);
  for (int x = 0; x < WIDTH; x++)
    c->x_offset[x] = 4 * (x * crop / WIDTH);
  selected = 1;
done:
  RELEASE(best);
  RELEASE(rgb);
  RELEASE(current);
  RELEASE(attr);
  for (UINT32 i = 0; i < count; i++)
    RELEASE(devices[i]);
  CoTaskMemFree(devices);
  if (!selected) {
    close_camera(c);
    return NULL;
  }
  return c;
}
int capture(Camera *c, Frame *dst) {
  IMFSample *sample = NULL;
  IMFMediaBuffer *buf = NULL;
  DWORD flags = 0, len = 0;
  BYTE *data = NULL;
  int result = -1;
  LONGLONG timestamp = 0;
  CHECK(IMFSourceReader_ReadSample(c->reader, VIDEO, 0, NULL, &flags, &timestamp, &sample));
  if (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM |
               MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED))
    goto done;
  if (!sample) {
    result = 0;
    goto done;
  }
  /* Use source timestamps in 100 ns units. Preserve fractional deadlines so
     a late sample or a 29.97 Hz camera doesn't cost another whole frame. */
  const LONGLONG period = 10000000 / 30;
  if (!timestamp)
    timestamp = (LONGLONG)GetTickCount64() * 10000;
  if (timestamp + period < c->next || timestamp > c->next + period)
    c->next = timestamp;
  if (timestamp + 30000 < c->next) {
    result = 0;
    goto done;
  }
  c->next += period;
  CHECK(IMFSample_ConvertToContiguousBuffer(sample, &buf));
  CHECK(IMFMediaBuffer_Lock(buf, &data, NULL, &len));
  int pitch = abs(c->stride);
  if (len >= (DWORD)(pitch * c->h)) {
    int w = min(c->w, c->h * WIDTH / HEIGHT), h = min(c->h, c->w * HEIGHT / WIDTH);
    for (int y = 0; y < HEIGHT; y++) {
      int row = (c->h - h) / 2 + y * h / HEIGHT;
      if (c->stride < 0)
        row = c->h - 1 - row;
      BYTE *line = data + pitch * row + 4 * ((c->w - w) / 2);
      for (int x = 0; x < WIDTH; x++)
        memcpy(&dst->bgr[y][x * 3], line + c->x_offset[x], 3);
    }
    result = 1;
  }
  IMFMediaBuffer_Unlock(buf);
done:
  RELEASE(buf);
  RELEASE(sample);
  return result;
}

/* A small fixed set of wave buffers per device. The Windows mixer combines
   remote speakers. Stale packets are dropped instead of extending latency. */
enum { BLOCKS = 6 };
struct Audio {
  HWAVEIN in;
  HWAVEOUT out;
  WAVEHDR hdr[BLOCKS];
  BYTE data[BLOCKS][PCM_BYTES];
  int pos;
};
void close_audio(Audio *a) {
  if (!a)
    return;
  if (a->in)
    waveInReset(a->in);
  if (a->out)
    waveOutReset(a->out);
  for (int i = 0; i < BLOCKS; i++) {
    if (a->in)
      waveInUnprepareHeader(a->in, &a->hdr[i], sizeof(WAVEHDR));
    if (a->out)
      waveOutUnprepareHeader(a->out, &a->hdr[i], sizeof(WAVEHDR));
  }
  if (a->in)
    waveInClose(a->in);
  if (a->out)
    waveOutClose(a->out);
  free(a);
}
Audio *open_audio(int input) {
  Audio *a = calloc(1, sizeof *a);
  if (!a)
    return NULL;
  WAVEFORMATEX fmt = {WAVE_FORMAT_PCM, 1, 16000, 32000, 2, 16, 0};
  if (input ? waveInOpen(&a->in, WAVE_MAPPER, &fmt, 0, 0, CALLBACK_NULL)
            : waveOutOpen(&a->out, WAVE_MAPPER, &fmt, 0, 0, CALLBACK_NULL))
    goto fail;
  for (int i = 0; i < BLOCKS; i++) {
    WAVEHDR *h = &a->hdr[i];
    h->lpData = (char *)a->data[i];
    h->dwBufferLength = PCM_BYTES;
    if (input) {
      if (waveInPrepareHeader(a->in, h, sizeof *h) || waveInAddBuffer(a->in, h, sizeof *h))
        goto fail;
    } else if (waveOutPrepareHeader(a->out, h, sizeof *h))
      goto fail;
  }
  if (input && waveInStart(a->in))
    goto fail;
  return a;
fail:
  close_audio(a);
  return NULL;
}
int record_audio(Audio *a, BYTE *pcm) {
  int available = 0;
  for (int i = 0; i < BLOCKS; i++) {
    WAVEHDR *h = &a->hdr[a->pos];
    if (!(h->dwFlags & WHDR_DONE))
      break;
    if (h->dwBytesRecorded == PCM_BYTES) {
      memcpy(pcm, h->lpData, PCM_BYTES);
      available = 1;
    }
    h->dwBytesRecorded = 0;
    waveInAddBuffer(a->in, h, sizeof *h);
    a->pos = (a->pos + 1) % BLOCKS;
  }
  return available;
}
void play_audio(Audio *a, const BYTE *pcm) {
  if (!a)
    return;
  WAVEHDR *h = &a->hdr[a->pos];
  if (h->dwFlags & WHDR_INQUEUE)
    return;
  memcpy(h->lpData, pcm, PCM_BYTES);
  waveOutWrite(a->out, h, sizeof *h);
  a->pos = (a->pos + 1) % BLOCKS;
}
