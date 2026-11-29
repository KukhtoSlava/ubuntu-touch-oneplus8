#ifndef DESKSTREAM_CONVERT_H
#define DESKSTREAM_CONVERT_H

#include <stdint.h>

void rgbx_to_nv12(const uint8_t *src, int src_stride, int width, int height,
                  uint8_t *y, uint8_t *uv, int dst_stride);

#endif
