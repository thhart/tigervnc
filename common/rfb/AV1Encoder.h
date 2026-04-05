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

#ifndef __RFB_AV1ENCODER_H__
#define __RFB_AV1ENCODER_H__

#include <stdint.h>
#include <time.h>

#ifdef HAVE_AV1
#include <svt-av1/EbSvtAv1.h>
#include <svt-av1/EbSvtAv1Enc.h>
#endif

namespace rfb {

  class SConnection;
  class PixelBuffer;

  /// Full-frame AV1 encoder using SVT-AV1.
  /// Unlike traditional VNC encoders (per-rect), this encodes the entire
  /// framebuffer as a single AV1 video frame with inter-frame compression.
  class AV1Encoder {
  public:
    AV1Encoder(SConnection* conn);
    ~AV1Encoder();

    /// Whether AV1 encoding is supported (client advertised it)
    bool isSupported();

    /// Encode a region of the framebuffer as one AV1 frame and write to the wire.
    /// The rect specifies the region to encode (can be full frame or partial).
    /// Returns true if data was written.
    bool writeRect(const PixelBuffer* pb, int rx, int ry, int rw, int rh,
                   bool forceKeyFrame);

    /// Reset encoder state (e.g., on resolution change)
    void reset();

    /// Set target bitrate in bits per second
    void setBitrate(int bps);

  private:
    void initEncoder(int width, int height);
    void teardownEncoder();
    void convertBGRAtoYUV420(const uint8_t* bgra, int stride,
                              int width, int height);

    SConnection* conn;

#ifdef HAVE_AV1
    EbComponentType* svtHandle;
    EbSvtAv1EncConfiguration encConfig;
    EbBufferHeaderType* inputBuffer;
#endif

    // YUV420 planes (contiguous allocation)
    uint8_t* yuvBuffer;
    int encoderWidth;
    int encoderHeight;

    bool initialized;
    uint64_t frameCount;
    uint64_t lastSentPTS;
    struct timespec lastFrameTime;  // Rate limiting
    bool needKeyFrame;
    int targetBitrate;
  };

}

#endif
