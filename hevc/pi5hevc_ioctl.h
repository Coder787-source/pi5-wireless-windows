/* SPDX-License-Identifier: GPL-2.0 */
/* The interface between the decoder driver and user mode. All sizes in bytes. */
#ifndef PI5HEVC_IOCTL_H
#define PI5HEVC_IOCTL_H

#define PI5HEVC_USER_PATH "\\\\.\\Pi5Hevc"
#define PI5HEVC_SLOTS 17
#define PI5HEVC_SESSIONS 4 /* open handles with buffers, system wide */
#define PI5HEVC_MAX_WIDTH 4096
#define PI5HEVC_MAX_HEIGHT 4096
#define PI5HEVC_MAX_COMMANDS 0x40000
#define PI5HEVC_MAX_BITSTREAM (8 * 1024 * 1024)

#define IOCTL_PI5HEVC_SESSION CTL_CODE(0x8272UL, 0x800, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_PI5HEVC_DECODE  CTL_CODE(0x8272UL, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)
/* Input: a slot number. Output: the luma then chroma column buffers. */
#define IOCTL_PI5HEVC_READ    CTL_CODE(0x8272UL, 0x802, METHOD_OUT_DIRECT, FILE_ANY_ACCESS)

/* Input: PI5HEVC_NV12_IN. Output: Height rows of luma then Height/2 of chroma, Stride bytes apart:
 * NV12 for Depth 8, P010 for Depth 10 (only from a 10-bit session). */
#define IOCTL_PI5HEVC_READ_NV12 CTL_CODE(0x8272UL, 0x803, METHOD_OUT_DIRECT, FILE_ANY_ACCESS)

typedef struct PI5HEVC_NV12_IN {
    unsigned int Slot, Stride, Left, Top, Width, Height; /* all but Slot and Stride even */
    unsigned int Depth; /* of the output: 8 or 10 */
} PI5HEVC_NV12_IN;

/* Height a multiple of 8. Pictures are kept in columns 128 bytes wide, each holding 128 pixels
 * of 8 bits, or 96 of 10 bits (three to a 32-bit word); Width is in pixels and a multiple of
 * that. Luma is columns*128*height bytes; chroma (interleaved Cb, Cr) is half that, in columns
 * of height/2 rows. */
typedef struct PI5HEVC_SESSION_IN {
    unsigned int Width, Height;
    unsigned int Slots; /* how many pictures to make room for, 1..PI5HEVC_SLOTS */
    unsigned int BitDepth; /* 8 or 10 */
} PI5HEVC_SESSION_IN;

/* Followed by CommandCount 64-bit commands (register | value << 32), then the bitstream. */
typedef struct PI5HEVC_DECODE_IN {
    unsigned int DstSlot;
    unsigned int RefSlot[16];
    unsigned int ColSlot; /* 0xFFFFFFFF: no collocated picture */
    unsigned int WriteMv;
    unsigned int Config2, FrameSize, CurrPoc, HeightInCtbs;
    unsigned int CommandCount, BitstreamBytes;
    unsigned int Reserved; /* keeps the commands 8-byte aligned */
} PI5HEVC_DECODE_IN;

typedef struct PI5HEVC_DECODE_OUT {
    unsigned int Ok;
    unsigned int Stage;     /* 1 or 2: the hardware phase that failed */
    unsigned int TimedOut;
    unsigned int Status, CfStatus, CfNum;
    unsigned int Phase1Us, Phase2Us;
} PI5HEVC_DECODE_OUT;

/* A test file is a header, then per frame: PI5HEVC_JOB, then a PI5HEVC_DECODE_IN
 * with its commands and bitstream (InputBytes in all). */
#define PI5HEVC_FILE_MAGIC 0x314A5648 /* "HVJ1" */
typedef struct PI5HEVC_FILE {
    unsigned int Magic, Frames, Width, Height, PictureWidth, PictureHeight;
} PI5HEVC_FILE;
typedef struct PI5HEVC_JOB {
    unsigned int InputBytes;
    int Poc;
    unsigned char Md5[16]; /* of the software-decoded I420 picture */
} PI5HEVC_JOB;

#endif
