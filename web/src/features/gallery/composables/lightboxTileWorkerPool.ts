import type { GainMapMetadata } from '../workers/ultraHdrParser'

export type { GainMapMetadata }

export interface DecodedFitResult {
  width: number
  height: number
  bitmap: ImageBitmap
  gainmapBitmap?: ImageBitmap
  gainMapMeta?: GainMapMetadata
}

export interface DecodedTile {
  x: number
  y: number
  width: number
  height: number
  bitmap: ImageBitmap
  gainmapBitmap?: ImageBitmap
}

export interface FitDecodeRequest {
  url: string
  targetWidth: number
  targetHeight: number
  maxEdge: number
  decodeHdr?: boolean
}

export interface FullTilesDecodeRequest {
  url: string
  maxTileEdge: number
  initialCredits: number
  decodeHdr?: boolean
  onMeta: (size: { width: number; height: number; gainMapMeta?: GainMapMetadata }) => void
  onTile: (tile: DecodedTile) => Promise<void>
}

export interface DecodeHandle<T> {
  promise: Promise<T | null>
  cancel: () => void
}

type WorkerResponse =
  | {
      type: 'fit_done'
      id: number
      width: number
      height: number
      bitmap: ImageBitmap
      gainmapBitmap?: ImageBitmap
      gainMapMeta?: GainMapMetadata
    }
  | { type: 'meta'; id: number; width: number; height: number; gainMapMeta?: GainMapMetadata }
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
  | { type: 'complete'; id: number }
  | { type: 'cancelled'; id: number }
  | { type: 'error'; id: number; error: string }

interface SlotActiveTask {
  id: number
  kind: 'fit' | 'full_tiles'
  cancelled: boolean
  workerDone: boolean
  inFlightTiles: number
  resolve: (value: unknown) => void
  reject: (error: unknown) => void
  onMeta?: (size: { width: number; height: number; gainMapMeta?: GainMapMetadata }) => void
  onTile?: (tile: DecodedTile) => Promise<void>
}

interface WorkerSlot {
  worker: Worker | null
  task: SlotActiveTask | null
}

export interface LightboxTileWorkerPool {
  readonly maxWorkers: number
  readonly busyCount: number
  readonly idleCount: number
  readonly available: boolean
  setOnSlotFree: (callback: () => void) => void
  setOnFatalError: (callback: (error: unknown) => void) => void
  startFit: (request: FitDecodeRequest) => DecodeHandle<DecodedFitResult> | null
  startFullTiles: (request: FullTilesDecodeRequest) => DecodeHandle<boolean> | null
  cancelAll: () => void
  dispose: () => void
}

/**
 * 固定上限的解码 Worker 池（桌面 2 槽、移动 1 槽）。
 *
 * 关键不变量：取消只能中断 fetch / 停止切片，无法打断正在执行的 createImageBitmap。
 * 因此槽位只在 Worker 真正退出（fit_done / complete / cancelled / error）后才归还，
 * 避免连刷 20 张 8K 时在单个 Worker 上堆积多个未释放的大图解码。
 */
export function createLightboxTileWorkerPool(maxWorkers: number): LightboxTileWorkerPool {
  const safeMaxWorkers = Math.max(1, Math.floor(maxWorkers))
  const slots: WorkerSlot[] = Array.from({ length: safeMaxWorkers }, () => ({
    worker: null,
    task: null,
  }))
  let nextTaskId = 1
  let disposed = false
  let available = true
  let slotFreeScheduled = false
  let onSlotFree: (() => void) | null = null
  let onFatalError: ((error: unknown) => void) | null = null

  // 槽位归还统一异步微任务通知调度器，彻底避免启动同步抛错时的重入递归。
  function notifySlotFreeAsync() {
    if (disposed || !available || slotFreeScheduled) return
    slotFreeScheduled = true
    queueMicrotask(() => {
      slotFreeScheduled = false
      if (!disposed && available) onSlotFree?.()
    })
  }

  function releaseSlot(slot: WorkerSlot) {
    slot.task = null
    notifySlotFreeAsync()
  }

  function markFatalWorkerError(error: unknown) {
    if (!available) return
    available = false
    for (const slot of slots) {
      const task = slot.task
      slot.task = null
      slot.worker?.terminate()
      slot.worker = null
      if (task) {
        if (task.cancelled) task.resolve(null)
        else task.reject(error)
      }
    }
    if (!disposed) onFatalError?.(error)
  }

  function tryFinishFullTiles(slot: WorkerSlot, task: SlotActiveTask) {
    if (slot.task !== task) return
    if (!task.workerDone || task.inFlightTiles > 0) return

    const wasCancelled = task.cancelled
    releaseSlot(slot)
    task.resolve(wasCancelled ? null : true)
  }

  function handleSlotFailure(slot: WorkerSlot, event: Event | ErrorEvent) {
    const error =
      event instanceof ErrorEvent && event.error
        ? event.error
        : new Error(event instanceof ErrorEvent ? event.message : 'Lightbox tile worker failed')

    slot.worker?.terminate()
    slot.worker = null
    const task = slot.task
    releaseSlot(slot)
    if (task && !task.cancelled) {
      task.reject(error)
    } else if (task) {
      task.resolve(null)
    }
  }

  function handleSlotMessage(slot: WorkerSlot, event: MessageEvent<WorkerResponse>) {
    const response = event.data
    const task = slot.task
    if (!task || response.id !== task.id) {
      if (response.type === 'fit_done' || response.type === 'tile') {
        response.bitmap.close()
        response.gainmapBitmap?.close()
      }
      return
    }

    if (response.type === 'cancelled') {
      task.workerDone = true
      if (task.kind === 'fit' || task.inFlightTiles === 0) {
        releaseSlot(slot)
        task.resolve(null)
      }
      return
    }

    if (response.type === 'error') {
      task.workerDone = true
      const wasCancelled = task.cancelled
      releaseSlot(slot)
      if (wasCancelled) task.resolve(null)
      else task.reject(new Error(response.error))
      return
    }

    if (response.type === 'fit_done') {
      task.workerDone = true
      const wasCancelled = task.cancelled
      releaseSlot(slot)
      if (wasCancelled) {
        response.bitmap.close()
        response.gainmapBitmap?.close()
        task.resolve(null)
        return
      }
      task.resolve({
        width: response.width,
        height: response.height,
        bitmap: response.bitmap,
        gainmapBitmap: response.gainmapBitmap,
        gainMapMeta: response.gainMapMeta,
      } satisfies DecodedFitResult)
      return
    }

    if (response.type === 'meta') {
      if (task.cancelled) return
      try {
        task.onMeta?.({
          width: response.width,
          height: response.height,
          gainMapMeta: response.gainMapMeta,
        })
      } catch (error) {
        task.cancelled = true
        slot.worker?.postMessage({ type: 'cancel', id: task.id })
        task.reject(error)
      }
      return
    }

    if (response.type === 'complete') {
      task.workerDone = true
      tryFinishFullTiles(slot, task)
      return
    }

    // tile 消息
    if (task.cancelled || !task.onTile) {
      response.bitmap.close()
      response.gainmapBitmap?.close()
      return
    }

    task.inFlightTiles += 1
    void task
      .onTile({
        x: response.x,
        y: response.y,
        width: response.width,
        height: response.height,
        bitmap: response.bitmap,
        gainmapBitmap: response.gainmapBitmap,
      })
      .then(() => {
        task.inFlightTiles = Math.max(0, task.inFlightTiles - 1)
        if (slot.task !== task) return
        if (!task.cancelled && !task.workerDone) {
          slot.worker?.postMessage({ type: 'ack', id: task.id })
        }
        tryFinishFullTiles(slot, task)
      })
      .catch((error: unknown) => {
        task.inFlightTiles = Math.max(0, task.inFlightTiles - 1)
        if (slot.task !== task) return
        if (!task.cancelled) {
          task.cancelled = true
          slot.worker?.postMessage({ type: 'cancel', id: task.id })
          task.reject(error)
        }
        if (task.workerDone && task.inFlightTiles === 0) {
          releaseSlot(slot)
        }
      })
  }

  function ensureSlotWorker(slot: WorkerSlot): Worker {
    if (slot.worker) return slot.worker

    const worker = new Worker(new URL('../workers/lightboxTiles.worker.ts', import.meta.url), {
      type: 'module',
    })
    worker.addEventListener('message', (event: MessageEvent<WorkerResponse>) => {
      handleSlotMessage(slot, event)
    })
    worker.addEventListener('error', (event) => handleSlotFailure(slot, event))
    worker.addEventListener('messageerror', (event) => handleSlotFailure(slot, event))
    slot.worker = worker
    return worker
  }

  function findIdleSlot(): WorkerSlot | null {
    if (disposed || !available) return null
    return slots.find((slot) => slot.task === null) ?? null
  }

  function cancelSlotTask(slot: WorkerSlot, task: SlotActiveTask) {
    if (slot.task !== task || task.cancelled) return
    task.cancelled = true
    slot.worker?.postMessage({ type: 'cancel', id: task.id })
  }

  function startFit(request: FitDecodeRequest): DecodeHandle<DecodedFitResult> | null {
    const slot = findIdleSlot()
    if (!slot) return null

    const id = nextTaskId++
    let task!: SlotActiveTask
    const promise = new Promise<DecodedFitResult | null>((resolve, reject) => {
      task = {
        id,
        kind: 'fit',
        cancelled: false,
        workerDone: false,
        inFlightTiles: 0,
        resolve: resolve as (value: unknown) => void,
        reject,
      }
    })
    slot.task = task

    try {
      ensureSlotWorker(slot).postMessage({
        type: 'fit',
        id,
        url: request.url,
        targetWidth: request.targetWidth,
        targetHeight: request.targetHeight,
        maxEdge: request.maxEdge,
        decodeHdr: request.decodeHdr ?? true,
      })
    } catch (error) {
      // Worker 无法创建或通信时直接进入不可用态，由外层切换单图 <img> 兜底，不重入调度。
      slot.task = null
      markFatalWorkerError(error)
      return null
    }

    return {
      promise,
      cancel: () => cancelSlotTask(slot, task),
    }
  }

  function startFullTiles(request: FullTilesDecodeRequest): DecodeHandle<boolean> | null {
    const slot = findIdleSlot()
    if (!slot) return null

    const id = nextTaskId++
    let task!: SlotActiveTask
    const promise = new Promise<boolean | null>((resolve, reject) => {
      task = {
        id,
        kind: 'full_tiles',
        cancelled: false,
        workerDone: false,
        inFlightTiles: 0,
        resolve: resolve as (value: unknown) => void,
        reject,
        onMeta: request.onMeta,
        onTile: request.onTile,
      }
    })
    slot.task = task

    try {
      ensureSlotWorker(slot).postMessage({
        type: 'full_tiles',
        id,
        url: request.url,
        maxTileEdge: request.maxTileEdge,
        initialCredits: request.initialCredits,
        decodeHdr: request.decodeHdr ?? true,
      })
    } catch (error) {
      slot.task = null
      markFatalWorkerError(error)
      return null
    }

    return {
      promise,
      cancel: () => cancelSlotTask(slot, task),
    }
  }

  function cancelAll() {
    for (const slot of slots) {
      if (slot.task) cancelSlotTask(slot, slot.task)
    }
  }

  function dispose() {
    disposed = true
    onSlotFree = null
    onFatalError = null
    for (const slot of slots) {
      const task = slot.task
      slot.task = null
      slot.worker?.terminate()
      slot.worker = null
      task?.resolve(null)
    }
  }

  return {
    get maxWorkers() {
      return safeMaxWorkers
    },
    get busyCount() {
      return slots.reduce((count, slot) => count + (slot.task ? 1 : 0), 0)
    },
    get idleCount() {
      return available ? slots.reduce((count, slot) => count + (slot.task ? 0 : 1), 0) : 0
    },
    get available() {
      return available
    },
    setOnSlotFree(callback: () => void) {
      onSlotFree = callback
    },
    setOnFatalError(callback: (error: unknown) => void) {
      onFatalError = callback
    },
    startFit,
    startFullTiles,
    cancelAll,
    dispose,
  }
}
