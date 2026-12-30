# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Adapts a RasPutWin checkout so its graphics driver runs on rpi5-uefi's Windows setup.

Usage: adapt.py <rasputwin checkout>. Every edit must match exactly once, so a changed
upstream fails here instead of producing a driver that misbehaves."""
import pathlib, re, shutil, sys

root = pathlib.Path(sys.argv[1])
here = pathlib.Path(__file__).resolve().parent

def edit(path, *pairs):
    f = root / path
    text = f.read_text(encoding="utf-8").replace("\r\n", "\n")
    for old, new in pairs:
        if text.count(old) != 1:
            sys.exit(f"{path}: expected one match, found {text.count(old)}: {old[:70]!r}")
        text = text.replace(old, new)
    f.write_text(text, encoding="utf-8", newline="\r\n")

# Firmware requests go to rpi5-uefi's mailbox driver, which already owns the mailbox.
edit("drivers/include/rasputwin_hw.h",
     ('L"\\\\DosDevices\\\\Bcm2712Mbox"', 'L"\\\\Device\\\\Pi5Mailbox"'))

# Nothing here turns on the video decoder's clock, so its registers must not be touched.
edit("drivers/vc7km/dxgk_entry_m1.c",
     ("    va = MmMapIoSpaceEx(phys, VC7_LEN_HEVC_INTC, PAGE_READWRITE | PAGE_NOCACHE);\n",
      "    va = NULL; /* rpi5-uefi: the decoder's clock is off */\n"),
     ("    Vc7MmioWrite32(ext, Vc7MmioHevcIntc, 0x00UL, 0);\n", ""),
     # The GPU is a separate device here; see pi5_gpu.c.
     ("                if (memIdx < Vc7MmioCount) {\n                    ext->Mmio[memIdx].Phys   = desc->u.Memory.Start;\n"
      "                    ext->Mmio[memIdx].Length = desc->u.Memory.Length;\n",
      "                ULONG slot = Pi5MmioSlot((ULONGLONG)desc->u.Memory.Start.QuadPart);\n"
      "                if (slot < Vc7MmioCount) {\n                    ext->Mmio[slot].Phys   = desc->u.Memory.Start;\n"
      "                    ext->Mmio[slot].Length = desc->u.Memory.Length;\n"),
     ("                        &ext->Mmio[memIdx].Virt\n", "                        &ext->Mmio[slot].Virt\n"),
     ("    ext->MmioMappedCount = memIdx;\n",
      "    status = Pi5GpuAttach(ext);\n    if (!NT_SUCCESS(status)) {\n        Vc7UnmapAllMmio(ext);\n        return status;\n    }\n"
      "    memIdx = Vc7MmioCount;\n    ext->MmioMappedCount = memIdx;\n"),
     ("            if (Ext->DxgkInterface.DxgkCbUnmapMemory != NULL) {\n",
      "            if (i < Vc7MmioV3dHub && Ext->DxgkInterface.DxgkCbUnmapMemory != NULL) {\n"),
     # Every failed start unmaps, so the interrupts are disconnected there too.
     ("Vc7UnmapAllMmio(\n    _Inout_ PVC7_DEVICE_EXTENSION Ext\n)\n{\n",
      "Vc7UnmapAllMmio(\n    _Inout_ PVC7_DEVICE_EXTENSION Ext\n)\n{\n    Pi5GpuDetach();\n"),
     ("        ext->Started = FALSE;\n", "        Pi5GpuDetach();\n        ext->Started = FALSE;\n"),
     ("    ext->Started                  = FALSE;\n", "    Pi5GpuDetach();\n    ext->Started                  = FALSE;\n"),
     ("#include \"vc7km.h\"\n", "#include \"vc7km.h\"\n\nULONG Pi5MmioSlot(ULONGLONG Address);\n"
      "NTSTATUS Pi5GpuAttach(PVC7_DEVICE_EXTENSION Ext);\nVOID Pi5GpuDetach(VOID);\n"))

edit("drivers/vc7km/vc7_node0.c",
     *((f"_Use_decl_annotations_\nBOOLEAN\nVc7Node0Handle{part}Interrupt(\n",
        f"BOOLEAN Vc7Node0Handle{part}InterruptLocked(PVC7_DEVICE_EXTENSION Ext, PBOOLEAN OutQueueDpc);\n"
        f"BOOLEAN\nVc7Node0Handle{part}InterruptLocked(\n") for part in ("Core", "Hub")))
# Reading a GPU register without its clock stops the machine.
edit("drivers/vc7km/hw_v3d_tfu.c",
     ("    (VOID)Vc7MboxSetClockState(RPI_CLK_ID_V3D, TRUE);\n    Vc7GpuClkInitialize(Ext);\n",
      "    if (!NT_SUCCESS(Vc7MboxSetClockState(RPI_CLK_ID_V3D, TRUE))) {\n        return STATUS_SUCCESS;\n    }\n"
      "    Vc7GpuClkInitialize(Ext);\n"))
for name in ("pi5_gpu.c", "pi5vc7gpu.h"):
    shutil.copy(here / name, root / "drivers/vc7km" / name)

edit("drivers/vc7km/vc7km.inf",
     ("DriverVer   = 12/28/2026,0.3.8.5", "DriverVer   = 12/30/2026,0.3.8.14"),
     ("%Vc7Km.DeviceDesc% = Vc7Km_Install, ACPI\\VEN_BRCM&DEV_2720\n", ""),
     ("Vc7Km_Install, ACPI\\BRCM2720", "Vc7Km_Install, ACPI\\RPI1001"),
     ("%ManufacturerName% = Standard,NTARM64.10.0...16299", "%ManufacturerName% = Standard,NTARM64.10.0...25319"),
     ("[Standard.NTARM64.10.0...16299]", "[Standard.NTARM64.10.0...25319]"),
     ("vc7umd11.dll = 1,,\n", "vc7umd11.dll = 1,,\npi5vc7guard.sys = 1,,\n"),
     ("[Vc7Km_CopyFiles]\nvc7km.sys\nvc7umd11.dll\n", "[Vc7Km_CopyFiles]\nvc7km.sys\nvc7umd11.dll\npi5vc7guard.sys\n"),
     ("AddService = vc7km, 0x00000002, Vc7Km_Service_Inst\n",
      "AddService = vc7km, 0x00000002, Vc7Km_Service_Inst\n"
      "AddService = pi5vc7guard,, Pi5Guard_Service_Inst\n\n"
      "[Pi5Guard_Service_Inst]\n"
      "DisplayName   = %Pi5Guard.ServiceDesc%\n"
      "ServiceType   = 1\nStartType     = 3\nErrorControl  = 1\n"
      "ServiceBinary = %13%\\pi5vc7guard.sys\n\n"
      "[Vc7Km_Install.NTARM64.Filters]\n"
      "AddFilter = pi5vc7guard,, Pi5Guard_Filter\n\n"
      "[Pi5Guard_Filter]\nFilterPosition = Lower\n\n"
      "[Vc7Km_Install.NTARM64.Wdf]\nKmdfService = pi5vc7guard, Pi5Guard_Wdf\n\n"
      "[Pi5Guard_Wdf]\nKmdfLibraryVersion = 1.33\n"),
     ('ManufacturerName = "RasPutWin Project"', 'ManufacturerName = "RasPutWin Project, adapted for rpi5-uefi"'),
     ('Vc7Km.ServiceDesc = ', 'Pi5Guard.ServiceDesc = "Pi 5 graphics start guard"\nVc7Km.ServiceDesc = '))

edit("tools/windows/build_vc7_gpu.ps1",
     ('$signFiles = @("$OutDir\\$DriverName.sys")\n',
      '$signFiles = @("$OutDir\\$DriverName.sys", "$OutDir\\pi5vc7guard.sys")\n'),
     ('Write-Host "=== [3/4] Running InfVerif & Inf2Cat ===" -ForegroundColor Cyan\n',
      'Copy-Item $env:PI5_GUARD_SYS (Join-Path $OutDir "pi5vc7guard.sys") -Force\n'
      'Write-Host "=== [3/4] Running InfVerif & Inf2Cat ===" -ForegroundColor Cyan\n'))

# Video decode interface and NV12/P010 surfaces (see vc7umd_video.cpp; off unless PI5_VIDEO_DECODE is set).
for name in ("vc7umd_video.cpp", "vc7umd_video.h"):
    shutil.copy(here / name, root / "umd/vc7umd11" / name)

edit("umd/vc7umd11/vc7umd_resource.cpp",
     ("#include <string.h>\n",
      "#include <string.h>\n\nextern \"C\" BOOL Vc7UmdIsPlanarVideoFormat(DXGI_FORMAT f);\nextern \"C\" BOOL Vc7VideoEnabled(void);\n"),
     # planar surfaces get an ordinary linear allocation: luma rows, then half as many chroma rows
     ("    UINT32 bpp = isBc ? 0u : Vc7UmdDxgiFormatBpp(Res->DxgiFormat);\n",
      "    BOOL planar = Vc7UmdIsPlanarVideoFormat(Res->DxgiFormat);\n"
      "    UINT32 bpp = planar ? (Res->DxgiFormat == DXGI_FORMAT_P010 ? 2u : 1u)\n"
      "                        : (isBc ? 0u : Vc7UmdDxgiFormatBpp(Res->DxgiFormat));\n"),
     ("            rows = mh;\n        }\n\n        UINT32 slicePitch = rowPitch * rows;",
      "            rows = planar ? mh + (mh + 1u) / 2u : mh;\n        }\n\n        UINT32 slicePitch = rowPitch * rows;"),
     ("    res->InternalFormat = Vc7UmdDxgiToPixelFormat(Format, BindFlags, &res->BcFormat);\n",
      "    res->InternalFormat = Vc7UmdDxgiToPixelFormat(Format, BindFlags, &res->BcFormat);\n"
      "    BOOL planarVideo = (!isBuffer && Vc7UmdIsPlanarVideoFormat(Format)) ? TRUE : FALSE;\n"
      "    if (planarVideo) {\n        res->InternalFormat = VC7_FMT_R8_UINT;\n    }\n"),
     ("    } else if (Usage == D3D10_DDI_USAGE_STAGING || Usage == D3D10_DDI_USAGE_DYNAMIC) {\n"
      "        /* Rule 1: CPU-mapped Staging or Dynamic texture -> Linear */\n        res->IsLinear = TRUE;\n",
      "    } else if (planarVideo || Usage == D3D10_DDI_USAGE_STAGING || Usage == D3D10_DDI_USAGE_DYNAMIC) {\n"
      "        /* Rule 1: CPU-mapped Staging or Dynamic texture -> Linear */\n        res->IsLinear = TRUE;\n"
      "        if (planarVideo) {\n"
      "            /* video surfaces are written and read by the CPU decoder path */\n"
      "            allocFlags |= VC7_ALLOC_FLAG_STAGING | VC7_ALLOC_FLAG_CPU_READBACK;\n"
      "            tier = Vc7TierCachedReadback;\n        }\n"),
     ("    switch (Format) {\n    /* Full 2D + Cube + Mip + RenderTarget + Blendable + 4x MSAA + VB/Buffer */\n",
      "    switch (Format) {\n    case DXGI_FORMAT_NV12:\n    case DXGI_FORMAT_P010:\n"
      "        caps = Vc7VideoEnabled() ? (D3D11_1DDI_FORMAT_SUPPORT_DECODER_OUTPUT |\n"
      "                                    D3D11_1DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_INPUT) : 0u;\n"
      "        break;\n\n"
      "    /* Full 2D + Cube + Mip + RenderTarget + Blendable + 4x MSAA + VB/Buffer */\n"),
     # decoder buffers are plain CPU-visible memory so the decoder reads exactly what the runtime wrote
     ("        pCreateResource->ResourceDimension,\n        pCreateResource->Usage,\n        pCreateResource->BindFlags,\n"
      "        pCreateResource->MapFlags,\n        pCreateResource->MiscFlags,\n        pCreateResource->Format,\n"
      "        pCreateResource->MipLevels,\n        pCreateResource->ArraySize,\n        pCreateResource->SampleDesc.Count,\n"
      "        pCreateResource->pPrimaryDesc,\n        pCreateResource->ByteStride,\n",
      "        pCreateResource->ResourceDimension,\n"
      "        pCreateResource->DecoderBufferType ? D3D10_DDI_USAGE_STAGING : pCreateResource->Usage,\n"
      "        pCreateResource->BindFlags,\n"
      "        pCreateResource->DecoderBufferType ? (UINT)(D3D10_DDI_CPU_ACCESS_READ | D3D10_DDI_CPU_ACCESS_WRITE) : pCreateResource->MapFlags,\n"
      "        pCreateResource->MiscFlags,\n        pCreateResource->Format,\n"
      "        pCreateResource->MipLevels,\n        pCreateResource->ArraySize,\n        pCreateResource->SampleDesc.Count,\n"
      "        pCreateResource->pPrimaryDesc,\n        pCreateResource->ByteStride,\n"))

edit("umd/vc7umd11/vc7umd_draw.cpp",
     ("extern \"C\" VOID APIENTRY Vc7ResourceCopy(\n",
      "extern \"C\" BOOL Vc7VideoCopyPlanar(VC7_UMD_DEVICE *dev, VC7_UMD_RESOURCE *dst, UINT dstSub, VC7_UMD_RESOURCE *src, UINT srcSub);\n\n"
      "extern \"C\" VOID APIENTRY Vc7ResourceCopy(\n"),
     ("    UINT32 layers = (src->ArraySize < dst->ArraySize) ? src->ArraySize : dst->ArraySize;\n"
      "    UINT32 mips   = (src->MipLevels < dst->MipLevels) ? src->MipLevels : dst->MipLevels;\n",
      "    if (Vc7VideoCopyPlanar(dev, dst, 0u, src, 0u)) {\n"
      "        UINT32 n = (src->ArraySize < dst->ArraySize) ? src->ArraySize : dst->ArraySize;\n"
      "        for (UINT32 i = 1u; i < n; ++i) (void)Vc7VideoCopyPlanar(dev, dst, i, src, i);\n"
      "        return;\n    }\n"
      "    UINT32 layers = (src->ArraySize < dst->ArraySize) ? src->ArraySize : dst->ArraySize;\n"
      "    UINT32 mips   = (src->MipLevels < dst->MipLevels) ? src->MipLevels : dst->MipLevels;\n"))

edit("umd/vc7umd11/vc7umd_draw.cpp",
     ("extern \"C\" VOID APIENTRY Vc7ResourceCopyRegion11_1(\n",
      "extern \"C\" BOOL Vc7VideoCopyPlanarRegion(VC7_UMD_DEVICE *dev, VC7_UMD_RESOURCE *dst, UINT dstSub, UINT dx, UINT dy,\n"
      "                                         VC7_UMD_RESOURCE *src, UINT srcSub, CONST D3D10_DDI_BOX *box);\n\n"
      "extern \"C\" VOID APIENTRY Vc7ResourceCopyRegion11_1(\n"),
     ("    UINT32 srcMips = (src->MipLevels > 0u) ? src->MipLevels : 1u;\n",
      "    if (Vc7VideoCopyPlanarRegion(dev, dst, DstSubresource, DstX, DstY, src, SrcSubresource, pSrcBox)) return;\n"
      "    UINT32 srcMips = (src->MipLevels > 0u) ? src->MipLevels : 1u;\n"))

edit("umd/vc7umd11/vc7umd_adapter.cpp",
     ("extern \"C\" HRESULT APIENTRY Vc7GetSupportedVersions(\n",
      "extern \"C\" BOOL Vc7VideoReportsLevel11(void);\n\n"
      "extern \"C\" HRESULT APIENTRY Vc7GetSupportedVersions(\n"),
     ("            D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11DDI_3DPIPELINELEVEL_10_1);\n        return S_OK;\n",
      "            D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11DDI_3DPIPELINELEVEL_10_1);\n"
      "        if (Vc7VideoReportsLevel11()) caps->Caps |= D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11DDI_3DPIPELINELEVEL_11_0);\n"
      "        return S_OK;\n"))

# Sampling decoded video surfaces (one tiled copy per plane view; see vc7umd_videosrv.inc).
shutil.copy(here / "vc7umd_videosrv.inc", root / "umd/vc7umd11" / "vc7umd_videosrv.inc")
edit("umd/vc7umd11/vc7umd11.h",
     ("    BOOL                   IsLinear;          /* TRUE = Vc7LayoutLinear, FALSE = Vc7LayoutUif */\n",
      "    BOOL                   IsLinear;          /* TRUE = Vc7LayoutLinear, FALSE = Vc7LayoutUif */\n"
      "    UINT64                 VideoSerial;       /* counts writes to a video surface */\n"),
     ("    BOOL                   IsStencilView;     /* TRUE for DXGI_FORMAT_X32_TYPELESS_G8X24_UINT */\n",
      "    BOOL                   IsStencilView;     /* TRUE for DXGI_FORMAT_X32_TYPELESS_G8X24_UINT */\n"
      "    VC7_UMD_BO             VidBo;             /* tiled copy of one plane of a video surface */\n"
      "    VC7_IMAGE_LAYOUT       VidLayout;\n"
      "    UINT64                 VidSerial;\n"
      "    BOOL                   VidValid;\n"
      "    BOOL                   VidUsed;\n"))
edit("umd/vc7umd11/vc7umd_draw.cpp",
     ("static BOOL RefreshSrvTextureState(VC7_UMD_DEVICE *Dev, VC7_UMD_SRV *Srv)\n{\n",
      "#include \"vc7umd_videosrv.inc\"\n\nstatic BOOL RefreshSrvTextureState(VC7_UMD_DEVICE *Dev, VC7_UMD_SRV *Srv)\n{\n"
      "    if (Srv && Srv->Resource && Srv->Dimension == D3D10DDIRESOURCE_TEXTURE2D &&\n"
      "        Vc7UmdIsPlanarVideoFormat(Srv->Resource->DxgiFormat)) {\n"
      "        return RefreshVideoSrv(Dev, Srv);\n    }\n"))
edit("umd/vc7umd11/vc7umd_resource.cpp",
     ("extern \"C\" VOID APIENTRY Vc7DestroyShaderResourceView(\n    D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADERRESOURCEVIEW hView)\n{\n"
      "    VC7_UMD_DEVICE *dev = (VC7_UMD_DEVICE *)hDevice.pDrvPrivate;\n    VC7_UMD_SRV *srv = (VC7_UMD_SRV *)hView.pDrvPrivate;\n",
      "extern \"C\" VOID APIENTRY Vc7DestroyShaderResourceView(\n    D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADERRESOURCEVIEW hView)\n{\n"
      "    VC7_UMD_DEVICE *dev = (VC7_UMD_DEVICE *)hDevice.pDrvPrivate;\n    VC7_UMD_SRV *srv = (VC7_UMD_SRV *)hView.pDrvPrivate;\n"
      "    if (srv && srv->VidValid && dev && dev->Magic == VC7_UMD_DEVICE_MAGIC) {\n"
      "        if (srv->VidUsed) (void)Vc7UmdFlushCommandStream(dev, TRUE);\n"
      "        Vc7UmdBoDestroy(dev, &srv->VidBo);\n        srv->VidValid = FALSE;\n    }\n"))

edit("umd/vc7umd11/vc7umd_device.cpp",
     ("extern \"C\" HRESULT APIENTRY Vc7CreateDevice(\n    D3D10DDI_HADAPTER hAdapter,\n",
      "extern \"C\" VOID Vc7VideoHookDevice(D3D10DDIARG_CREATEDEVICE *pCreateData);\n\n"
      "extern \"C\" HRESULT APIENTRY Vc7CreateDevice(\n    D3D10DDI_HADAPTER hAdapter,\n"),
     ("    dev->KTCallbacks  = *pCreateData->pKTCallbacks;\n",
      "    dev->KTCallbacks  = *pCreateData->pKTCallbacks;\n    Vc7VideoHookDevice(pCreateData);\n"))

# These are not RasPutWin's builds, so they must not carry its certificate name.
theirs = "CN=RasPutWin Kernel Driver Signing CA, O=RasPutWin Project"
for name in ("New-DriverSigningCert", "build_vc7umd11", "build_vc7_gpu"):
    f = root / f"tools/windows/{name}.ps1"
    text = f.read_text(encoding="utf-8")
    if theirs not in text: sys.exit(f"{name}: certificate name not found")
    f.write_text(text.replace(theirs, "CN=Pi 5 graphics test build"), encoding="utf-8")
print("adapted", root)
