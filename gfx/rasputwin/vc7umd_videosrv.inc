/* SPDX-License-Identifier: MIT
 * Video surfaces (NV12/P010) can't be sampled as they are: the texture unit wants tiled pictures, and a
 * surface holds a luma plane and a chroma plane one after the other. A player that shows a decoded frame
 * straight from the decoder's surface reads one plane per view, so each such view keeps its own tiled copy
 * of its plane, refreshed whenever the surface has been written since. Included into vc7umd_draw.cpp. */

extern "C" BOOL Vc7UmdIsPlanarVideoFormat(DXGI_FORMAT f);

static BOOL RefreshVideoSrv(VC7_UMD_DEVICE *Dev, VC7_UMD_SRV *Srv)
{
    VC7_UMD_RESOURCE *res = Srv->Resource;
    BOOL chroma = (Srv->InternalFormat == VC7_FMT_R8G8_UNORM || Srv->InternalFormat == VC7_FMT_R16G16_UNORM) ? TRUE : FALSE;
    UINT32 w = chroma ? (res->Width + 1u) / 2u : res->Width;
    UINT32 h = chroma ? (res->Height + 1u) / 2u : res->Height;
    if (w == 0u || h == 0u) return FALSE;

    if (!Srv->VidValid) {
        if (!Vc7V3dComputeImageLayout3DMsaa(w, h, 1u, 1u, 1u, false, false, 1u, Srv->InternalFormat, true, &Srv->VidLayout)) {
            return FALSE;
        }
        if (FAILED(Vc7UmdBoCreate(Dev, AlignUp64((UINT64)Srv->VidLayout.TotalBytes, 4096ull),
                                  Vc7TierWriteCombined, 0, TRUE, FALSE, &Srv->VidBo))) {
            return FALSE;
        }
        Srv->VidValid  = TRUE;
        Srv->VidSerial = ~0ull;
    }

    if (Srv->VidSerial != res->VideoSerial) {
        UINT64 rows   = (UINT64)res->Height + ((UINT64)res->Height + 1ull) / 2ull;
        UINT64 layer  = ((UINT64)res->RowPitch * rows + 63ull) & ~63ull;
        UINT64 offset = layer * (UINT64)Srv->FirstArraySlice + (chroma ? (UINT64)res->RowPitch * res->Height : 0ull);
        if (offset >= res->SizeBytes) return FALSE;

        /* The picture being replaced may still be on its way to the screen. */
        if (Srv->VidUsed) {
            (void)Vc7UmdEndPass(Dev);
            (void)Vc7UmdFlushCommandStream(Dev, TRUE);
        }
        BOOL boWasLocked = res->Bo.Locked;
        if (FAILED(LockBoLocal(Dev, &res->Bo))) return FALSE;
        if (FAILED(LockBoLocal(Dev, &Srv->VidBo))) {
            if (!boWasLocked && !res->KeepBoLocked && res->MapRefCount == 0u) UnlockBoLocal(Dev, &res->Bo);
            return FALSE;
        }
        Vc7V3dUploadTiledLayer(Srv->VidBo.CpuPtr, &Srv->VidLayout, 0u, 0u,
                               (const UINT8 *)res->Bo.CpuPtr + offset, res->RowPitch);
        DrawWcBarrier();
        UnlockBoLocal(Dev, &Srv->VidBo);
        if (!boWasLocked && !res->KeepBoLocked && res->MapRefCount == 0u) UnlockBoLocal(Dev, &res->Bo);
        Srv->VidSerial = res->VideoSerial;
    }

    UINT32 gpuVa = (UINT32)Srv->VidBo.GpuVa;
    if (!Srv->TexStateValid || Srv->PackedGpuVa != gpuVa) {
        VC7_IMAGE_LAYOUT viewLayout = Srv->VidLayout;
        viewLayout.Format      = Srv->InternalFormat;
        viewLayout.ArraySize   = 1u;
        viewLayout.SampleCount = 1u;
        if (!Vc7V3dPackTextureState71(&viewLayout, gpuVa, 0u, 1u, Srv->TexStateBytes)) return FALSE;
        Srv->PackedGpuVa      = gpuVa;
        Srv->CachedArenaVa    = 0u;
        Srv->CachedArenaEpoch = 0ull;
        Srv->TexStateValid    = TRUE;
    }
    Srv->VidUsed = TRUE;
    return TRUE;
}

