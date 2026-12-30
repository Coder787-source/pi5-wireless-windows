/* Shared types of the video decode interface (see vc7umd_video.cpp). SPDX-License-Identifier: MIT */
#ifndef VC7UMD_VIDEO_H
#define VC7UMD_VIDEO_H

struct VC7_VID_BUFFER {
    BYTE *Data;
    UINT  Size;
    UINT  Capacity;
};

struct VC7_VID_OUTPUT_VIEW {
    VC7_UMD_RESOURCE *Res;
    UINT              Slice;
};

struct VC7_VID_DECODER {
    VC7_UMD_DEVICE      *Dev;
    BOOL                 Main10;
    BOOL                 InFrame;
    UINT                 Width, Height;
    UINT                 Frames;
    VC7_VID_OUTPUT_VIEW *Out;
    void                *Bridge;   /* pi5hevcbridge.dll decoder */
    VC7_VID_BUFFER       Buf[4];   /* picture parameters, quantisation matrix, slice control, bitstream */
};

extern "C" BOOL Vc7VideoEnabled(void);
extern "C" BOOL Vc7UmdIsPlanarVideoFormat(DXGI_FORMAT f);

#endif
