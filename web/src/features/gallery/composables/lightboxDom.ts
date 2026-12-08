// 等待一个 <img> 真正完成加载和解码，避免只凭离屏状态切换画面。
export async function waitForLightboxImageReady(image: HTMLImageElement | null): Promise<boolean> {
  if (!image) return false

  const source = image.currentSrc || image.src
  if (!image.complete) {
    await new Promise<void>((resolve) => {
      let settled = false
      const settle = () => {
        if (settled) return
        settled = true
        image.removeEventListener('load', settle)
        image.removeEventListener('error', settle)
        resolve()
      }

      image.addEventListener('load', settle)
      image.addEventListener('error', settle)
      if (image.complete) settle()
    })
  }

  if (image.naturalWidth <= 0 || (image.currentSrc || image.src) !== source) return false

  try {
    await image.decode()
  } catch {
    // load 已经成功且有像素时，decode 的拒绝不应阻止当前图片显示。
  }

  return image.naturalWidth > 0 && (image.currentSrc || image.src) === source
}

// 等待两帧，让新图层完成一次可见绘制后再移除过渡遮罩。
export function waitForLightboxPaint(): Promise<void> {
  return new Promise((resolve) => {
    requestAnimationFrame(() => requestAnimationFrame(() => resolve()))
  })
}
