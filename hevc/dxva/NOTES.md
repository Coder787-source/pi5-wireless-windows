# Hardware H.265 for Store apps: plan and findings (28 December 2026)

Store apps (Media Player, Movies & TV, Photos) cannot load our decoder package: Windows
refuses the in-process media capability for non-Microsoft packages. They do use
Microsoft's own HEVC extension, which decodes through the graphics driver's
Direct3D 11 video-decode interface. RasPutWin's `vc7umd11.dll` has none of it
(its FAQ lists D3D11VA as planned).

How the interface is reached (from `d3d10umddi.h`, WDK 10.0.26100):

- `D3D10DDIARG_CREATEDEVICE::ppfnRetrieveSubObject` is a function the driver sets at
  device creation. The runtime calls it with a sub-object id to get the video table:
  2 `D3D11_1DDI_VIDEO_FUNCTIONS`, 3 WDDM 2.0, 5 WDDM 2.1, 6/7 WDDM 2.4. The input
  is a `*_VIDEO_INPUT` holding a pointer to the table to fill.
- `D3D11_1DDI_VIDEODEVICEFUNCS` starts with: GetVideoDecoderProfileCount, GetVideoDecoderProfile,
  CheckVideoDecoderFormat, GetVideoDecoderConfigCount, GetVideoDecoderConfig,
  GetVideoDecoderBufferTypeCount, GetVideoDecoderBufferInfo, CalcPrivateVideoDecoderSize,
  CreateVideoDecoder, DestroyVideoDecoder, VideoDecoderExtension, VideoDecoderBeginFrame,
  VideoDecoderEndFrame, VideoDecoderSubmitBuffers; then processor and output-view functions
  (CalcPrivateVideoDecoderOutputViewSize, CreateVideoDecoderOutputView, DestroyVideoDecoderOutputView).
- Buffers per frame: picture parameters, slice control, bitstream (types 1, 6, 7).

Plan: stage 1 reports HEVC Main / Main 10 (and checks with a small D3D11 video test);
stage 2 reuses our existing decoder core (`hevc/`: NAL reader, slice headers, hardware
submit) inside the driver's decode calls and copies the decoded picture into the output
texture; stage 3 reinstalls Microsoft's HEVC extension and tests Media Player.
Not started in code yet.
