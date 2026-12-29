#pragma once
// Escape interface between Mesa's V3D driver and the kernel driver.
#include <stdint.h>
#define PI5_MESA_MAGIC 0x414d3550u
#define PI5_MESA_VERSION 1u
#define PI5_MESA_BUFFERS 192u
#define PI5_MESA_BUFFER_MAX (64u*1024u*1024u)
enum Pi5MesaOp {Pi5MesaQuery=1,Pi5MesaAlloc=2,Pi5MesaFree=3,Pi5MesaSubmit=4};
typedef struct Pi5MesaEscape Pi5MesaEscape;
struct Pi5MesaEscape {
    uint32_t Magic,Version,Op,Status;
    uint32_t Handle,Bytes,GpuAddress,Reserved;
    uint64_t UserAddress;
    uint32_t BclStart,BclEnd,RclStart,RclEnd,TileAllocAddress,TileAllocBytes,TileStateAddress;
    uint32_t HubIdent[4],CoreIdent[3],Padding[4];
};
_Static_assert(sizeof(struct Pi5MesaEscape)==112,"Mesa escape ABI layout");
