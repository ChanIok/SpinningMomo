/// <reference lib="webworker" />

import { parseUltraHdrJpeg, type GainMapMetadata } from './ultraHdrParser'

interface DecodeFitMessage {
  type: 'fit'
  id: number
  url: string
  targetWidth: number
  targetHeight: number
  maxEdge: number
  decodeHdr: boolean
}

interface StreamFullTilesMessage {
  type: 'full_tiles'
  id: number
  url: string
  maxTileEdge: number
  initialCredits: number
  decodeHdr: boolean
}

interface AckTileMessage {
  type: 'ack'
  id: number
}

interface CancelMessage {
  type: 'cancel'
  id: number
}

type LightboxTileWorkerMessage =
  DecodeFitMessage | StreamFullTilesMessage | AckTileMessage | CancelMessage

type LightboxTileWorkerResponse =
  | {
      type: 'fit_done'
      id: number
      width: number
      height: number
      bitmap: ImageBitmap
      gainmapBitmap?: ImageBitmap
      gainMapMeta?: GainMapMetadata
    }
  | {
      type: 'meta'
      id: number
      width: number
      height: number
      gainMapMeta?: GainMapMetadata
    }
  | {
      type: 'tile'
      id: number
      x: number
      y: number
      width: number
      height: number
      bitmap: ImageBitmap
      gainmapBitmap?: ImageBitmap
    }
  | {
      type: 'complete'
      id: number
    }
  | {
      type: 'cancelled'
      id: number
    }
  | {
      type: 'error'
      id: number
      error: string
    }

interface TileRect {
  x: number
  y: number
  width: number
  height: number
}

let activeId = 0
let activeController: AbortController | null = null
let availableCredits = 0
let pendingCreditWaiter: (() => void) | null = null

function isActive(id: number): boolean {
  return id === activeId
}

function acquireTileCredit(id: number): Promise<boolean> {
  if (!isActive(id)) return Promise.resolve(false)
  if (availableCredits > 0) {
    availableCredits -= 1
    return Promise.resolve(true)
  }

  return new Promise((resolve) => {
    pendingCreditWaiter = () => {
      if (!isActive(id) || availableCredits <= 0) {
        resolve(false)
        return
      }
      availableCredits -= 1
      resolve(true)
    }
  })
}

// 按最大单边长度计算均匀网格，避免极窄边角块；8K 会稳定均分为 3×2（6 块）。
function computeUniformTileRects(width: number, height: number, maxTileEdge: number): TileRect[] {
  const safeMaxEdge = Math.max(1, maxTileEdge)
  const cols = Math.max(1, Math.ceil(width / safeMaxEdge))
  const rows = Math.max(1, Math.ceil(height / safeMaxEdge))
  const stepX = Math.ceil(width / cols)
  const stepY = Math.ceil(height / rows)
  const rects: TileRect[] = []

  for (let row = 0; row < rows; row += 1) {
    const y = row * stepY
    const tileHeight = Math.min(stepY, height - y)
    if (tileHeight <= 0) continue

    for (let col = 0; col < cols; col += 1) {
      const x = col * stepX
      const tileWidth = Math.min(stepX, width - x)
      if (tileWidth <= 0) continue

      rects.push({ x, y, width: tileWidth, height: tileHeight })
    }
  }

  return rects
}

async function fetchImageBuffer(url: string, signal: AbortSignal): Promise<ArrayBuffer> {
  const response = await fetch(url, { signal })
  if (!response.ok) {
    throw new Error(`Failed to fetch image: ${response.status}`)
  }
  return response.arrayBuffer()
}

function mapProportionalRect(
  rect: TileRect,
  sourceWidth: number,
  sourceHeight: number,
  targetWidth: number,
  targetHeight: number
): TileRect {
  if (sourceWidth === targetWidth && sourceHeight === targetHeight) {
    return rect
  }
  const scaleX = targetWidth / Math.max(sourceWidth, 1)
  const scaleY = targetHeight / Math.max(sourceHeight, 1)
  const x = Math.min(Math.max(0, Math.floor(rect.x * scaleX)), Math.max(targetWidth - 1, 0))
  const y = Math.min(Math.max(0, Math.floor(rect.y * scaleY)), Math.max(targetHeight - 1, 0))
  const right = Math.min(targetWidth, Math.max(x + 1, Math.ceil((rect.x + rect.width) * scaleX)))
  const bottom = Math.min(targetHeight, Math.max(y + 1, Math.ceil((rect.y + rect.height) * scaleY)))
  return {
    x,
    y,
    width: Math.max(1, right - x),
    height: Math.max(1, bottom - y),
  }
}

// 若部分移动浏览器忽略了 createImageBitmap 的 resizeWidth，兜底用 OffscreenCanvas 压回目标尺寸。
function downscaleIfOversized(bitmap: ImageBitmap, maxEdge: number): ImageBitmap {
  const longEdge = Math.max(bitmap.width, bitmap.height)
  if (maxEdge <= 0 || longEdge <= maxEdge * 1.05 || typeof OffscreenCanvas === 'undefined') {
    return bitmap
  }

  const scale = maxEdge / longEdge
  const outWidth = Math.max(1, Math.round(bitmap.width * scale))
  const outHeight = Math.max(1, Math.round(bitmap.height * scale))
  const canvas = new OffscreenCanvas(outWidth, outHeight)
  const ctx = canvas.getContext('2d')
  if (!ctx) return bitmap

  ctx.imageSmoothingEnabled = true
  ctx.imageSmoothingQuality = 'high'
  ctx.drawImage(bitmap, 0, 0, outWidth, outHeight)
  bitmap.close()
  return canvas.transferToImageBitmap()
}

// L1 原子任务：将原图解码并按高质量缩至视口目标尺寸，Ultra HDR 同步拆出增益图与元数据。
async function runFitTask(message: DecodeFitMessage) {
  const controller = new AbortController()
  activeController = controller
  activeId = message.id
  let finishedNormally = false

  try {
    if (!isActive(message.id)) return
    const buffer = await fetchImageBuffer(message.url, controller.signal)
    if (!isActive(message.id)) return

    const ultraHdr = message.decodeHdr ? parseUltraHdrJpeg(buffer) : null
    const primaryBlob = ultraHdr
      ? new Blob([ultraHdr.primaryBytes], { type: 'image/jpeg' })
      : new Blob([buffer])

    const hasExplicitTarget = message.targetWidth > 0 && message.targetHeight > 0
    const rawBitmap = hasExplicitTarget
      ? await createImageBitmap(primaryBlob, {
          imageOrientation: 'from-image',
          resizeWidth: message.targetWidth,
          resizeHeight: message.targetHeight,
          resizeQuality: 'high',
        })
      : await createImageBitmap(primaryBlob, { imageOrientation: 'from-image' })

    if (!isActive(message.id)) {
      rawBitmap.close()
      return
    }

    const finalBitmap = downscaleIfOversized(rawBitmap, message.maxEdge)
    if (!isActive(message.id)) {
      finalBitmap.close()
      return
    }

    let finalGainmapBitmap: ImageBitmap | undefined
    if (ultraHdr) {
      const gainmapBlob = new Blob([ultraHdr.gainmapBytes], { type: 'image/jpeg' })
      try {
        const rawGainmap = await createImageBitmap(gainmapBlob, {
          imageOrientation: 'from-image',
          resizeWidth: finalBitmap.width,
          resizeHeight: finalBitmap.height,
          resizeQuality: 'high',
        })
        if (!isActive(message.id)) {
          rawGainmap.close()
          finalBitmap.close()
          return
        }
        finalGainmapBitmap = downscaleIfOversized(rawGainmap, message.maxEdge)
        if (!isActive(message.id)) {
          finalGainmapBitmap.close()
          finalBitmap.close()
          return
        }
      } catch {
        // 增益图损坏时仍保留 SDR 底图显示，不令整张照片失败。
        finalGainmapBitmap = undefined
      }
    }

    const transferables: Transferable[] = [finalBitmap]
    if (finalGainmapBitmap) transferables.push(finalGainmapBitmap)

    finishedNormally = true
    self.postMessage(
      {
        type: 'fit_done',
        id: message.id,
        width: finalBitmap.width,
        height: finalBitmap.height,
        bitmap: finalBitmap,
        gainmapBitmap: finalGainmapBitmap,
        gainMapMeta: finalGainmapBitmap ? ultraHdr?.metadata : undefined,
      } satisfies LightboxTileWorkerResponse,
      transferables
    )
  } catch (error) {
    if (isActive(message.id)) {
      finishedNormally = true
      self.postMessage({
        type: 'error',
        id: message.id,
        error: error instanceof Error ? error.message : String(error),
      } satisfies LightboxTileWorkerResponse)
    }
  } finally {
    if (activeController === controller) activeController = null
    if (isActive(message.id)) activeId = 0
    // 只有真正退出解码/释放临时内存后才回报 cancelled，让调用方安全归还真实解码槽。
    if (!finishedNormally) {
      self.postMessage({ type: 'cancelled', id: message.id } satisfies LightboxTileWorkerResponse)
    }
  }
}

// L2 原子任务：整图解码后按均匀网格与 credit 配额流式切出全分辨率瓦片（Ultra HDR 同步切增益图）。
async function runFullTilesTask(message: StreamFullTilesMessage) {
  const controller = new AbortController()
  activeController = controller
  activeId = message.id
  availableCredits = Math.max(1, message.initialCredits)
  pendingCreditWaiter = null
  let finishedNormally = false

  try {
    if (!isActive(message.id)) return
    const buffer = await fetchImageBuffer(message.url, controller.signal)
    if (!isActive(message.id)) return

    const ultraHdr = message.decodeHdr ? parseUltraHdrJpeg(buffer) : null
    const primaryBlob = ultraHdr
      ? new Blob([ultraHdr.primaryBytes], { type: 'image/jpeg' })
      : new Blob([buffer])

    const sourceBitmap = await createImageBitmap(primaryBlob, { imageOrientation: 'from-image' })
    let gainmapSourceBitmap: ImageBitmap | null = null
    try {
      if (!isActive(message.id)) return

      if (ultraHdr) {
        try {
          const gainmapBlob = new Blob([ultraHdr.gainmapBytes], { type: 'image/jpeg' })
          gainmapSourceBitmap = await createImageBitmap(gainmapBlob, {
            imageOrientation: 'from-image',
          })
          if (!isActive(message.id)) return
        } catch {
          gainmapSourceBitmap = null
        }
      }

      const width = sourceBitmap.width
      const height = sourceBitmap.height
      self.postMessage({
        type: 'meta',
        id: message.id,
        width,
        height,
        gainMapMeta: gainmapSourceBitmap ? ultraHdr?.metadata : undefined,
      } satisfies LightboxTileWorkerResponse)

      const rects = computeUniformTileRects(width, height, message.maxTileEdge)
      for (const rect of rects) {
        if (!(await acquireTileCredit(message.id))) return

        const tileBitmap = await createImageBitmap(
          sourceBitmap,
          rect.x,
          rect.y,
          rect.width,
          rect.height
        )

        if (!isActive(message.id)) {
          tileBitmap.close()
          return
        }

        let gainmapTileBitmap: ImageBitmap | undefined
        if (gainmapSourceBitmap) {
          const gainRect = mapProportionalRect(
            rect,
            width,
            height,
            gainmapSourceBitmap.width,
            gainmapSourceBitmap.height
          )
          try {
            gainmapTileBitmap = await createImageBitmap(
              gainmapSourceBitmap,
              gainRect.x,
              gainRect.y,
              gainRect.width,
              gainRect.height
            )
          } catch (error) {
            tileBitmap.close()
            throw error
          }
          if (!isActive(message.id)) {
            tileBitmap.close()
            gainmapTileBitmap.close()
            return
          }
        }

        const transferables: Transferable[] = [tileBitmap]
        if (gainmapTileBitmap) transferables.push(gainmapTileBitmap)

        self.postMessage(
          {
            type: 'tile',
            id: message.id,
            x: rect.x,
            y: rect.y,
            width: rect.width,
            height: rect.height,
            bitmap: tileBitmap,
            gainmapBitmap: gainmapTileBitmap,
          } satisfies LightboxTileWorkerResponse,
          transferables
        )
      }

      if (isActive(message.id)) {
        finishedNormally = true
        self.postMessage({ type: 'complete', id: message.id } satisfies LightboxTileWorkerResponse)
      }
    } finally {
      sourceBitmap.close()
      gainmapSourceBitmap?.close()
    }
  } catch (error) {
    if (isActive(message.id)) {
      finishedNormally = true
      self.postMessage({
        type: 'error',
        id: message.id,
        error: error instanceof Error ? error.message : String(error),
      } satisfies LightboxTileWorkerResponse)
    }
  } finally {
    if (activeController === controller) activeController = null
    if (isActive(message.id)) {
      activeId = 0
      availableCredits = 0
      pendingCreditWaiter = null
    }
    if (!finishedNormally) {
      self.postMessage({ type: 'cancelled', id: message.id } satisfies LightboxTileWorkerResponse)
    }
  }
}

function cancelActive(id: number) {
  if (!isActive(id)) return
  activeId = 0
  availableCredits = 0
  activeController?.abort()
  activeController = null
  const wake = pendingCreditWaiter
  pendingCreditWaiter = null
  wake?.()
}

self.addEventListener('message', (event: MessageEvent<LightboxTileWorkerMessage>) => {
  const message = event.data

  if (message.type === 'cancel') {
    cancelActive(message.id)
    return
  }

  if (message.type === 'ack') {
    if (isActive(message.id)) {
      availableCredits += 1
      if (pendingCreditWaiter) {
        const wake = pendingCreditWaiter
        pendingCreditWaiter = null
        wake()
      }
    }
    return
  }

  // 同一 Worker 实例一次只服务一个解码任务，由外层池按真实槽位调度。
  if (message.type === 'fit') {
    void runFitTask(message)
    return
  }

  void runFullTilesTask(message)
})
