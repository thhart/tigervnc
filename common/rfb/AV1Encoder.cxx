/* Copyright 2026 ITTH GmbH & Co. KG
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This software is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this software; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307,
 * USA.
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#ifdef HAVE_AV1

#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <core/LogWriter.h>
#include <rdr/OutStream.h>
#include <rfb/AV1Encoder.h>
#include <rfb/SConnection.h>
#include <rfb/SMsgWriter.h>
#include <rfb/PixelBuffer.h>
#include <rfb/encodings.h>
#include <rfb/ServerCore.h>

using namespace rfb;

static core::LogWriter vlog("AV1Encoder");

// AV1 rect flags (matches H264 pattern)
enum AV1Flags {
  av1ResetContext     = 0x01,
  av1ResetAllContexts = 0x02,
  av1KeyFrame         = 0x04,
};

AV1Encoder::AV1Encoder(SConnection* conn_)
  : conn(conn_), svtHandle(nullptr), inputBuffer(nullptr),
    yuvBuffer(nullptr), encoderWidth(0), encoderHeight(0),
    initialized(false), frameCount(0), lastSentPTS(0), needKeyFrame(true),
    targetBitrate(20000000)
{
  memset(&encConfig, 0, sizeof(encConfig));
  memset(&lastFrameTime, 0, sizeof(lastFrameTime));
}

AV1Encoder::~AV1Encoder()
{
  teardownEncoder();
}

bool AV1Encoder::isSupported()
{
  return conn->client.supportsEncoding(encodingAV1);
}

void AV1Encoder::setBitrate(int bps)
{
  targetBitrate = bps;
}

void AV1Encoder::initEncoder(int width, int height)
{
  teardownEncoder();

  // YUV420 requires even dimensions
  encoderWidth = width & ~1;
  encoderHeight = height & ~1;
  width = encoderWidth;
  height = encoderHeight;

  // Allocate YUV420 buffer: Y = w*h, U = w*h/4, V = w*h/4
  size_t ySize = (size_t)width * height;
  size_t uvSize = ySize / 4;
  yuvBuffer = (uint8_t*)malloc(ySize + uvSize * 2);
  // Initialize: Y=16 (black), U=128/V=128 (neutral gray) to avoid green artifacts
  memset(yuvBuffer, 16, ySize);
  memset(yuvBuffer + ySize, 128, uvSize * 2);

  // Create SVT-AV1 encoder handle
  EbErrorType res = svt_av1_enc_init_handle(&svtHandle, this, &encConfig);
  if (res != EB_ErrorNone) {
    vlog.error("svt_av1_enc_init_handle failed: %d", res);
    return;
  }

  // Configure for low-latency screen content
  encConfig.enc_mode = 13;               // Maximum speed preset
  encConfig.source_width = width;
  encConfig.source_height = height;
  encConfig.encoder_color_format = EB_YUV420;  // SVT-AV1 2.x only supports 420
  encConfig.encoder_bit_depth = 8;
  encConfig.rate_control_mode = 0;       // CQP — constant quality per frame
  encConfig.qp = 20;                    // QP 20: good quality
  encConfig.screen_content_mode = 2;     // Auto-detect screen content
  encConfig.intra_period_length = 60;    // Keyframe every 60 frames
  encConfig.pred_structure = 1;          // Low-delay P
  encConfig.hierarchical_levels = 0;    // Mini-GOP=1
  encConfig.tier = 0;                    // Main tier
  encConfig.level = 0;                   // Auto-detect level
  encConfig.logical_processors = 0;      // Use all available cores
  encConfig.enable_adaptive_quantization = 0; // Disable AQ for CQP mode

  res = svt_av1_enc_set_parameter(svtHandle, &encConfig);
  if (res != EB_ErrorNone) {
    vlog.error("svt_av1_enc_set_parameter failed: %d", res);
    teardownEncoder();
    return;
  }

  res = svt_av1_enc_init(svtHandle);
  if (res != EB_ErrorNone) {
    vlog.error("svt_av1_enc_init failed: %d", res);
    teardownEncoder();
    return;
  }

  // Allocate input buffer header
  inputBuffer = (EbBufferHeaderType*)calloc(1, sizeof(EbBufferHeaderType));
  inputBuffer->size = sizeof(EbBufferHeaderType);

  EbSvtIOFormat* inputPic = (EbSvtIOFormat*)calloc(1, sizeof(EbSvtIOFormat));
  inputBuffer->p_buffer = (uint8_t*)inputPic;

  initialized = true;
  needKeyFrame = true;
  frameCount = 0;

  vlog.info("AV1 encoder initialized: %dx%d, preset 12, %d bps",
            width, height, targetBitrate);
}

void AV1Encoder::teardownEncoder()
{
  if (svtHandle) {
    // Send EOS
    EbBufferHeaderType eosBuffer;
    memset(&eosBuffer, 0, sizeof(eosBuffer));
    eosBuffer.flags = EB_BUFFERFLAG_EOS;
    svt_av1_enc_send_picture(svtHandle, &eosBuffer);

    // Drain remaining packets
    EbBufferHeaderType* outputPacket = nullptr;
    while (svt_av1_enc_get_packet(svtHandle, &outputPacket, 0) == EB_ErrorNone) {
      if (outputPacket)
        svt_av1_enc_release_out_buffer(&outputPacket);
      if (outputPacket && (outputPacket->flags & EB_BUFFERFLAG_EOS))
        break;
    }

    svt_av1_enc_deinit(svtHandle);
    svt_av1_enc_deinit_handle(svtHandle);
    svtHandle = nullptr;
  }

  if (inputBuffer) {
    free(inputBuffer->p_buffer);
    free(inputBuffer);
    inputBuffer = nullptr;
  }

  free(yuvBuffer);
  yuvBuffer = nullptr;

  initialized = false;
  encoderWidth = 0;
  encoderHeight = 0;
}

void AV1Encoder::reset()
{
  teardownEncoder();
  needKeyFrame = true;
}

// BT.601 BGRA → YUV420 conversion
void AV1Encoder::convertBGRAtoYUV420(const uint8_t* bgra, int stride,
                                      int width, int height)
{
  uint8_t* yPlane = yuvBuffer;
  uint8_t* uPlane = yuvBuffer + (size_t)width * height;
  uint8_t* vPlane = uPlane + (size_t)width * height / 4;

  int halfW = width / 2;

  for (int y = 0; y < height; y++) {
    const uint8_t* row = bgra + y * stride;
    uint8_t* yRow = yPlane + y * width;

    for (int x = 0; x < width; x++) {
      int b = row[x * 4 + 0];
      int g = row[x * 4 + 1];
      int r = row[x * 4 + 2];

      // BT.601 Y
      int yVal = ((66 * r + 129 * g + 25 * b + 128) >> 8) + 16;
      yRow[x] = (uint8_t)(yVal < 0 ? 0 : (yVal > 255 ? 255 : yVal));
    }

    // Subsample U and V on even rows
    if ((y & 1) == 0) {
      int uvRow = y / 2;
      uint8_t* uRow = uPlane + uvRow * halfW;
      uint8_t* vRow = vPlane + uvRow * halfW;
      const uint8_t* row2 = (y + 1 < height) ? bgra + (y + 1) * stride : row;

      for (int x = 0; x < halfW; x++) {
        int x2 = x * 2;
        // Average 2x2 block
        int b = (row[x2*4+0] + row[(x2+1)*4+0] + row2[x2*4+0] + row2[(x2+1)*4+0]) >> 2;
        int g = (row[x2*4+1] + row[(x2+1)*4+1] + row2[x2*4+1] + row2[(x2+1)*4+1]) >> 2;
        int r = (row[x2*4+2] + row[(x2+1)*4+2] + row2[x2*4+2] + row2[(x2+1)*4+2]) >> 2;

        int uVal = ((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128;
        int vVal = ((112 * r - 94 * g - 18 * b + 128) >> 8) + 128;

        uRow[x] = (uint8_t)(uVal < 0 ? 0 : (uVal > 255 ? 255 : uVal));
        vRow[x] = (uint8_t)(vVal < 0 ? 0 : (vVal > 255 ? 255 : vVal));
      }
    }
  }
}

bool AV1Encoder::writeRect(const PixelBuffer* pb, int rx, int ry, int rw, int rh,
                           bool forceKeyFrame)
{
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);

  int fbWidth = pb->width() & ~1;
  int fbHeight = pb->height() & ~1;

  // Init encoder at full framebuffer resolution (only once or on resize)
  bool freshEncoder = false;
  if (!initialized || fbWidth != encoderWidth || fbHeight != encoderHeight) {
    initEncoder(fbWidth, fbHeight);
    forceKeyFrame = true;
    freshEncoder = true;
  }

  if (!initialized)
    return false;

  // On fresh encoder: convert the FULL framebuffer first to avoid
  // uninitialized areas showing as green artifacts
  int stride;
  core::Rect region;
  if (freshEncoder) {
    region = core::Rect(0, 0, fbWidth, fbHeight);
    rx = 0; ry = 0; rw = fbWidth; rh = fbHeight;
  } else {
    region = core::Rect(rx, ry, rx + rw, ry + rh);
  }
  const uint8_t* fbData = pb->getBuffer(region, &stride);
  int bytesPerPixel = 4;
  int srcStride = stride * bytesPerPixel;

  uint8_t* yPlane = yuvBuffer;
  uint8_t* uPlane = yuvBuffer + (size_t)fbWidth * fbHeight;
  uint8_t* vPlane = uPlane + (size_t)fbWidth * fbHeight / 4;
  int halfW = fbWidth / 2;

  // Clamp rect to even boundaries
  int x0 = rx & ~1;
  int y0 = ry & ~1;
  int x1 = (rx + rw + 1) & ~1;
  int y1 = (ry + rh + 1) & ~1;
  if (x1 > fbWidth) x1 = fbWidth;
  if (y1 > fbHeight) y1 = fbHeight;

  // Convert dirty rect from BGRA to YUV420 in-place
  for (int y = y0; y < y1; y++) {
    const uint8_t* row = fbData + (y - ry) * srcStride;
    uint8_t* yRow = yPlane + y * fbWidth;

    for (int x = x0; x < x1; x++) {
      int px = x - rx;
      if (px < 0 || px >= rw) continue;
      int b = row[px * 4 + 0];
      int g = row[px * 4 + 1];
      int r = row[px * 4 + 2];
      int yVal = ((66 * r + 129 * g + 25 * b + 128) >> 8) + 16;
      yRow[x] = (uint8_t)(yVal < 0 ? 0 : (yVal > 255 ? 255 : yVal));
    }

    if ((y & 1) == 0) {
      int uvRow = y / 2;
      uint8_t* uRow = uPlane + uvRow * halfW;
      uint8_t* vRow = vPlane + uvRow * halfW;
      const uint8_t* row2 = (y + 1 < y1) ? fbData + (y + 1 - ry) * srcStride : row;

      for (int x = x0 / 2; x < x1 / 2; x++) {
        int x2 = x * 2 - rx;
        if (x2 < 0 || x2 + 1 >= rw) continue;
        int b = (row[x2*4+0] + row[(x2+1)*4+0] + row2[x2*4+0] + row2[(x2+1)*4+0]) >> 2;
        int g = (row[x2*4+1] + row[(x2+1)*4+1] + row2[x2*4+1] + row2[(x2+1)*4+1]) >> 2;
        int r = (row[x2*4+2] + row[(x2+1)*4+2] + row2[x2*4+2] + row2[(x2+1)*4+2]) >> 2;
        int uVal = ((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128;
        int vVal = ((112 * r - 94 * g - 18 * b + 128) >> 8) + 128;
        uRow[x] = (uint8_t)(uVal < 0 ? 0 : (uVal > 255 ? 255 : uVal));
        vRow[x] = (uint8_t)(vVal < 0 ? 0 : (vVal > 255 ? 255 : vVal));
      }
    }
  }

  // Fill input picture — full frame, with dirty rect updated in-place
  size_t lumaSize = (size_t)fbWidth * fbHeight;
  size_t chromaSize = lumaSize / 4;

  EbSvtIOFormat* inputPic = (EbSvtIOFormat*)inputBuffer->p_buffer;
  inputPic->y_stride = fbWidth;
  inputPic->cb_stride = halfW;
  inputPic->cr_stride = halfW;
  inputPic->width = fbWidth;
  inputPic->height = fbHeight;
  inputPic->color_fmt = EB_YUV420;
  inputPic->luma = yuvBuffer;
  inputPic->cb = yuvBuffer + lumaSize;
  inputPic->cr = yuvBuffer + lumaSize + chromaSize;

  inputBuffer->n_filled_len = lumaSize + chromaSize * 2;
  inputBuffer->pts = frameCount;
  inputBuffer->flags = 0;

  if (forceKeyFrame || needKeyFrame) {
    inputBuffer->pic_type = EB_AV1_KEY_PICTURE;
    needKeyFrame = false;
  } else {
    inputBuffer->pic_type = EB_AV1_INVALID_PICTURE;
  }

  struct timespec t0, t1, t2, t3;
  clock_gettime(CLOCK_MONOTONIC, &t0);

  EbErrorType res = svt_av1_enc_send_picture(svtHandle, inputBuffer);
  if (res != EB_ErrorNone) {
    vlog.error("svt_av1_enc_send_picture failed: %d", res);
    return false;
  }

  clock_gettime(CLOCK_MONOTONIC, &t1);

  frameCount++;

  // All-intra mode: each frame is independent, no pipeline delay.
  // Blocking get_packet returns immediately with the frame we just sent.
  EbBufferHeaderType* outputPacket = nullptr;
  res = svt_av1_enc_get_packet(svtHandle, &outputPacket, 1);
  if (res != EB_ErrorNone || !outputPacket)
    return false;

  uint32_t obuLen = outputPacket->n_filled_len;
  uint32_t flags = 0;
  if (outputPacket->pic_type == EB_AV1_KEY_PICTURE ||
      outputPacket->pic_type == EB_AV1_INTRA_ONLY_PICTURE) {
    flags |= av1KeyFrame;
  }

  clock_gettime(CLOCK_MONOTONIC, &t2);

  auto ms = [](struct timespec& a, struct timespec& b) -> double {
    return (b.tv_sec - a.tv_sec) * 1000.0 + (b.tv_nsec - a.tv_nsec) / 1000000.0;
  };
  vlog.info("Timing: send=%.1fms encode=%.1fms obu=%u bytes pts=%llu",
            ms(t0, t1), ms(t1, t2), obuLen, (unsigned long long)outputPacket->pts);

  // Write complete FramebufferUpdate atomically: start + rect + end
  conn->writer()->writeFramebufferUpdateStart(0xFFFF);

  rdr::OutStream* os = conn->getOutStream();
  conn->writer()->startRect(core::Rect(0, 0, fbWidth, fbHeight), encodingAV1);

  os->writeU32(obuLen);
  os->writeU32(flags);
  os->writeBytes(outputPacket->p_buffer, obuLen);

  conn->writer()->endRect();
  conn->writer()->writeFramebufferUpdateEnd();

  svt_av1_enc_release_out_buffer(&outputPacket);

  lastFrameTime = now;
  return true;
}

#else // !HAVE_AV1

// Stub implementations when AV1 is not compiled in
using namespace rfb;

AV1Encoder::AV1Encoder(SConnection* conn_)
  : conn(conn_), yuvBuffer(nullptr), encoderWidth(0), encoderHeight(0),
    initialized(false), frameCount(0), lastSentPTS(0), needKeyFrame(true), targetBitrate(0)
{
}

AV1Encoder::~AV1Encoder() {}
bool AV1Encoder::isSupported() { return false; }
bool AV1Encoder::writeFullFrame(const PixelBuffer*, bool) { return false; }
void AV1Encoder::reset() {}
void AV1Encoder::setBitrate(int) {}
void AV1Encoder::initEncoder(int, int) {}
void AV1Encoder::teardownEncoder() {}
void AV1Encoder::convertBGRAtoYUV420(const uint8_t*, int, int, int) {}

#endif // HAVE_AV1
