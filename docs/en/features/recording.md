# Video Recording

Record gameplay with sound at the same resolution as your game window.

Press `F8` or click **Record** in the floating window to start. Press `F8` or click **Record** again to stop. SpinningMomo saves the video as an MP4 in the same folder as your screenshots.

## Recording Settings

The default settings (60 FPS, quality 80, H.264) work well for most recordings.

- **Frame rate**: If your game runs at a high frame rate, recording at a higher FPS can make motion look smoother, but it puts more strain on your GPU.
- **Quality**: Higher quality preserves more detail but creates larger files.
- **Codec**: H.264 works with more devices and apps. H.265 usually produces smaller files at similar quality.
- **Audio**: SpinningMomo records system audio by default. You can also record just the game audio or turn audio off.

You can also choose whether to include the mouse cursor and window borders in your recording.

## Resizing the Game Window

If you change the window’s aspect ratio or resolution while recording, SpinningMomo saves the current clip and continues recording at the new size. You can turn off automatic splitting in settings.

## High-Resolution and HDR Recording

For 6K or 8K recording, select **H.265**. Your GPU needs to encode video at that resolution and your drive needs to write it fast enough to keep up.

HDR recording requires a GPU that supports H.265 hardware encoding. See [HDR Support](./hdr.md).

::: tip Seeing a warning about dropped frames?
Try lowering the recording frame rate or the game window resolution. For high-resolution recordings, lower the frame rate first.
:::

## Cloud PCs & Internet Cafes

::: details Hardware encoding unavailable?
If hardware encoding is unavailable on a cloud PC or diskless system, press `Win + X`, select **Terminal (Admin)**, run the command below, and restart SpinningMomo:

```powershell
Set-ItemProperty -Path 'HKLM:\SYSTEM\CurrentControlSet\Control' -Name 'PortableOperatingSystem' -Value 0 -Type DWord
```

This clears the portable OS flag so Windows does not block GPU hardware encoders.
:::
