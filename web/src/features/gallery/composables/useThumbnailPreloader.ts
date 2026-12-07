import { onBeforeUnmount, type Ref } from 'vue'
import { getThumbnailUrl } from '../api/urls'
import type { AssetLayoutMetaItem } from '../types'
import { queryLayoutIndices, type GalleryLayoutResult } from './galleryLayout'

const IDLE_PRELOAD_DELAY_MS = 80
const FORWARD_PRELOAD_VIEWPORTS = 1.0
const BACKWARD_PRELOAD_VIEWPORTS = 0.5
const MAX_PRELOAD_ITEMS = 160
const PRELOAD_BATCH_SIZE = 24
const PRELOAD_BATCH_INTERVAL_MS = 16
const MAX_WARM_LRU_SIZE = 240

export interface UseThumbnailPreloaderOptions {
  layout: Ref<GalleryLayoutResult>
  items: Ref<readonly AssetLayoutMetaItem[]>
}

/**
 * 空闲方向感知缩略图预热器：
 * - 滚动停稳后，按滚动方向预热前方 1 屏 + 后方 0.5 屏（张数封顶 160）；
 * - 仅喂入 Blink MemoryCache（不挂 DOM、不调 img.decode()），并维护小容量 LRU 保活引用；
 * - 一旦重新滚动立即中断，绝不与当前可见区抢占 IO / 解码。
 */
export function useThumbnailPreloader(options: UseThumbnailPreloaderOptions) {
  const { layout, items } = options

  const warmLru = new Map<string, HTMLImageElement>()
  let idleTimer: number | null = null
  let batchTimer: number | null = null
  let pendingUrls: string[] = []
  let pendingCursor = 0
  let lastViewTop = 0
  let lastViewBottom = 0
  let lastScrollDir: 1 | -1 = 1
  let lastRenderIndices: number[] = []
  let isDisposed = false

  function cancelPending() {
    if (idleTimer !== null) {
      window.clearTimeout(idleTimer)
      idleTimer = null
    }
    if (batchTimer !== null) {
      window.clearTimeout(batchTimer)
      batchTimer = null
    }
    pendingUrls = []
    pendingCursor = 0
  }

  function touchWarmUrl(url: string) {
    const existing = warmLru.get(url)
    if (existing) {
      warmLru.delete(url)
      warmLru.set(url, existing)
      return
    }

    const img = new Image()
    img.decoding = 'async'
    img.src = url
    warmLru.set(url, img)

    if (warmLru.size > MAX_WARM_LRU_SIZE) {
      const oldestKey = warmLru.keys().next().value
      if (oldestKey !== undefined) {
        warmLru.delete(oldestKey)
      }
    }
  }

  function pumpBatch() {
    if (isDisposed || pendingCursor >= pendingUrls.length) {
      pendingUrls = []
      pendingCursor = 0
      return
    }

    const end = Math.min(pendingUrls.length, pendingCursor + PRELOAD_BATCH_SIZE)
    for (let i = pendingCursor; i < end; i += 1) {
      touchWarmUrl(pendingUrls[i]!)
    }
    pendingCursor = end

    if (pendingCursor < pendingUrls.length) {
      batchTimer = window.setTimeout(() => {
        batchTimer = null
        pumpBatch()
      }, PRELOAD_BATCH_INTERVAL_MS)
    } else {
      pendingUrls = []
      pendingCursor = 0
    }
  }

  function collectPreloadUrls(): string[] {
    const currentLayout = layout.value
    const metaItems = items.value
    const viewportHeight = Math.max(0, lastViewBottom - lastViewTop)
    if (currentLayout.count === 0 || metaItems.length === 0 || viewportHeight <= 0) {
      return []
    }

    const forwardPx = Math.round(viewportHeight * FORWARD_PRELOAD_VIEWPORTS)
    const backwardPx = Math.round(viewportHeight * BACKWARD_PRELOAD_VIEWPORTS)

    const renderedSet = new Set<number>(lastRenderIndices)
    const collectedUrls: string[] = []
    const seenUrls = new Set<string>()

    const collectRange = (fromY: number, toY: number, reverse: boolean) => {
      if (toY <= fromY || collectedUrls.length >= MAX_PRELOAD_ITEMS) {
        return
      }
      const indices = queryLayoutIndices(currentLayout, fromY, toY)
      if (reverse) {
        for (
          let i = indices.length - 1;
          i >= 0 && collectedUrls.length < MAX_PRELOAD_ITEMS;
          i -= 1
        ) {
          const index = indices[i]!
          if (renderedSet.has(index)) {
            continue
          }
          const url = getThumbnailUrl(metaItems[index]?.hash)
          if (!url || seenUrls.has(url) || warmLru.has(url)) {
            continue
          }
          seenUrls.add(url)
          collectedUrls.push(url)
        }
      } else {
        for (let i = 0; i < indices.length && collectedUrls.length < MAX_PRELOAD_ITEMS; i += 1) {
          const index = indices[i]!
          if (renderedSet.has(index)) {
            continue
          }
          const url = getThumbnailUrl(metaItems[index]?.hash)
          if (!url || seenUrls.has(url) || warmLru.has(url)) {
            continue
          }
          seenUrls.add(url)
          collectedUrls.push(url)
        }
      }
    }

    // 优先沿滚动前进方向预热，再补反方向半屏。
    if (lastScrollDir >= 0) {
      collectRange(
        lastViewBottom,
        Math.min(currentLayout.totalHeight, lastViewBottom + forwardPx),
        false
      )
      collectRange(Math.max(0, lastViewTop - backwardPx), lastViewTop, true)
    } else {
      collectRange(Math.max(0, lastViewTop - forwardPx), lastViewTop, true)
      collectRange(
        lastViewBottom,
        Math.min(currentLayout.totalHeight, lastViewBottom + backwardPx),
        false
      )
    }

    return collectedUrls
  }

  function scheduleFromViewport(payload: {
    renderIndices: number[]
    viewTop: number
    viewBottom: number
    scrollDir: 1 | -1
  }) {
    if (isDisposed) {
      return
    }

    lastRenderIndices = payload.renderIndices
    lastViewTop = payload.viewTop
    lastViewBottom = payload.viewBottom
    lastScrollDir = payload.scrollDir

    cancelPending()
    idleTimer = window.setTimeout(() => {
      idleTimer = null
      if (isDisposed) {
        return
      }
      pendingUrls = collectPreloadUrls()
      pendingCursor = 0
      pumpBatch()
    }, IDLE_PRELOAD_DELAY_MS)
  }

  function markScrolling() {
    cancelPending()
  }

  function clear() {
    cancelPending()
    warmLru.clear()
  }

  onBeforeUnmount(() => {
    isDisposed = true
    clear()
  })

  return {
    scheduleFromViewport,
    markScrolling,
    clear,
  }
}
