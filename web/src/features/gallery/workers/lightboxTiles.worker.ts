/// <reference lib="webworker" />

interface StartTileStreamMessage {
  type: 'start'
  id: number
  url: string
  maxTileEdge: number
  initialCredits: number
}

interface AckTileMessage {
  type: 'ack'
  id: number
}

interface CancelTileStreamMessage {
  type: 'cancel'
  id: number
}

type LightboxTileWorkerMessage = StartTileStreamMessage | AckTileMessage | CancelTileStreamMessage

type LightboxTileWorkerResponse =
  | {
      type: 'meta'
      id: number
      width: number
      height: number
    }
  | {
      type: 'tile'
      id: number
      x: number
      y: number
      width: number
      height: number
      bitmap: ImageBitmap
    }
  | {
      type: 'complete'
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

// 判断消息是否仍属于当前流，旧流的异步结果一律丢弃。
function isActive(id: number): boolean {
  return id === activeId
}

// 消费一个在途配额；配额用尽时暂停切片，直到主线程上传完一块并回传 ack。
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

// 按最大单边长度计算均匀网格，避免出现极窄边角块，同时将 8K 图稳定均分为 6 块。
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

// 下载原图并在 Worker 内完成带 EXIF 方向的 bitmap 解码。
async function loadSourceBitmap(url: string, signal: AbortSignal): Promise<ImageBitmap> {
  const response = await fetch(url, { signal })
  if (!response.ok) {
    throw new Error(`Failed to fetch image: ${response.status}`)
  }

  const blob = await response.blob()
  return createImageBitmap(blob, { imageOrientation: 'from-image' })
}

// 按均匀网格流式切出 ImageBitmap，并用有界配额控制队列深度与内存峰值。
async function streamTiles(message: StartTileStreamMessage) {
  const controller = new AbortController()
  activeController = controller
  activeId = message.id
  availableCredits = Math.max(1, message.initialCredits)
  pendingCreditWaiter = null

  try {
    if (!isActive(message.id)) return
    const sourceBitmap = await loadSourceBitmap(message.url, controller.signal)
    try {
      // 解码后的尺寸是切片坐标的唯一来源，避免元数据与 EXIF 方向不一致。
      const width = sourceBitmap.width
      const height = sourceBitmap.height
      // 先回报真实尺寸，让主线程决定是否接受 tiled 路径。
      self.postMessage({
        type: 'meta',
        id: message.id,
        width,
        height,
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

        self.postMessage(
          {
            type: 'tile',
            id: message.id,
            x: rect.x,
            y: rect.y,
            width: rect.width,
            height: rect.height,
            bitmap: tileBitmap,
          } satisfies LightboxTileWorkerResponse,
          [tileBitmap]
        )
      }

      if (isActive(message.id)) {
        self.postMessage({ type: 'complete', id: message.id } satisfies LightboxTileWorkerResponse)
      }
    } finally {
      // 整图 bitmap 只服务当前上传流；流结束后立即释放 Worker 内存。
      sourceBitmap.close()
    }
  } catch (error) {
    if (isActive(message.id)) {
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
  }
}

// 中止当前 fetch 和配额等待，让正在运行的流尽快退出。
function cancel(id: number) {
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
    // 取消请求只影响对应的活动流。
    cancel(message.id)
    return
  }

  if (message.type === 'ack') {
    // 主线程消耗完一块 tile 后返还一个配额，驱动 Worker 提前切下一块。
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

  // 新的 start 会替换旧流，避免两个原图同时占用 Worker。
  cancel(activeId)
  void streamTiles(message)
})
