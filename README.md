# WinHardDecode — Windows MediaFoundation 硬解码 Demo

一个用 C++ / Windows MediaFoundation / D3D11 / WASAPI 实现的 H.264 硬解码与播放 demo。

## 功能

- 通过 Win32 GUI 选择 H.264 文件（也兼容 MP4 / MKV / TS 等容器）
- 使用 MediaFoundation `IMFSourceReader` 完成解码：
  - 默认走 D3D11 硬件解码（GPU 解码 + GPU 纹理输出，零拷贝）
  - 硬解失败自动回退到软解（CPU NV12 输出）
- 用 D3D11 自绘 NV12 → RGB 着色器，DXGI Flip-Discard 交换链直接呈现
- WASAPI 共享模式音频播放（自动重映射通道与格式到设备 mix format）
- 顶部叠加显示当前解码模式 + 视频显示帧率
- 状态栏实时显示「解码模式 / 显示帧率 / UI 线程帧率」

## 目录结构

```
src/
  Common.h              公共宏与 ComPtr
  MFDecoder.{h,cpp}     IMFSourceReader 包装：硬解 + 软解兜底
  D3D11Renderer.{h,cpp} D3D11 渲染 NV12 + D2D/DWrite 文字叠加
  AudioPlayer.{h,cpp}   WASAPI 共享模式 PCM 播放
  UI.{h,cpp}            Win32 主窗口 / 按钮 / 状态栏
  main.cpp              入口、PlaybackEngine 三线程驱动
CMakeLists.txt
```

## 构建

环境：Windows 10/11 + Visual Studio 2022 (VC++ Desktop) + CMake ≥ 3.20。

在仓库根目录：

```bat
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

可执行文件输出在 `build\Release\WinHardDecode.exe`（或 `build\Debug\`）。

## 运行说明

1. 启动 `WinHardDecode.exe`
2. 点 **打开 H.264...**，选择视频文件
3. 点 **播放**，开始解码 + 渲染 + 播音
4. **停止** 可中断当前播放；窗口可任意缩放
5. 状态栏左侧表明当前是「硬解 (D3D11/MFT)」还是「软解 (CPU)」

## 实现要点

- **硬解路径**：在 D3D11 设备上启用 `D3D11_CREATE_DEVICE_VIDEO_SUPPORT`，
  通过 `MFCreateDXGIDeviceManager` 把设备交给 SourceReader，并设置
  `MF_SOURCE_READER_D3D_MANAGER` + `MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS`。
  解码出的 `IMFSample` 经由 `IMFDXGIBuffer` 拿到 `ID3D11Texture2D`，
  渲染线程用 `CopySubresourceRegion` 从解码纹理复制到一张
  `D3D11_BIND_SHADER_RESOURCE` 的 NV12 纹理，再用像素着色器做 BT.601 YUV→RGB。
- **软解兜底**：硬解 `Configure` 失败时，把 SourceReader 重建为不带 D3D
  manager，输出 NV12 CPU buffer，渲染时通过动态纹理 Map/UnMap 上传。
- **音频**：以 PCM int16 输出请求，再在 `AudioPlayer::Submit` 内根据 mixformat
  做 int16↔float、声道上下混。
- **不做严格音视频同步**：渲染线程基于视频自身 PTS 与首帧基准时间排程；
  音频独立提交到 WASAPI。短片段下听感与画面接近，长片段会逐渐错开。

## 已知限制

- 速度控制只做了「以视频 PTS 为时钟」，没有做 master clock 同步。
- WASAPI 仅支持 16-bit 整型 / float32 mix format；其它格式会跳过。
- UI 用原生 Win32 控件，没有皮肤；按钮大小以默认 GUI 字体为准。
