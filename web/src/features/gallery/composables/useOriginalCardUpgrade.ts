import { onBeforeUnmount, watch, type Ref } from 'vue'
import { getAssetUrl } from '../api/urls'
import { MIN_ORIGINAL_CARD_SHORT_EDGE_PX } from '../constants'
import { useGalleryStore } from '../store'
import { useGalleryData } from './useGalleryData'
import { useOriginalPreviewWorker } from './useOriginalPreviewWorker'
import type { PooledVirtualCell } from './useGalleryVirtualViewport'

const ORIGINAL_UPGRADE_IDLE_MS = 120
const MAX_CONCURRENT_UPGRADES = 2

interface SlotOriginalRecord {
  assetId: number
  blobUrl: string
  renderedShortEdge: number
}

interface ActiveUpgradeTask {
  assetId: number
  abortController: AbortController
}

export interface UseOriginalCardUpgradeOptions {
  containerRef: Ref<HTMLElement | null>
  visibleCells: Ref<PooledVirtualCell[]>
  scrollMargin: Ref<number>
  enabled: Ref<boolean>
}

/**
 * 静止后大卡片原图高清增强控制器（替代旧 useCardImageScheduler）：
 * - 只管原图升级，完全不干预缩略图加载；
 * - 滚动停止后按距视口中心升序，对短边物理像素 >= 360px 的可见照片调用 Worker 生成高清预览；
 * - 直接写入槽位内常驻 <img data-original-img>，全程零 Vue 重渲染，槽位复用或滚动时即时清理。
 */
export function useOriginalCardUpgrade(options: UseOriginalCardUpgradeOptions) {
  const { containerRef, visibleCells, scrollMargin, enabled } = options

  const store = useGalleryStore()
  const galleryData = useGalleryData()
  const { generateOriginalPreview } = useOriginalPreviewWorker()

  const slotElBySlot = new Map<number, HTMLElement>()
  const slotRecordByEl = new WeakMap<HTMLElement, SlotOriginalRecord>()
  const failedAssetIds = new Set<number>()
  const activeTasks = new Map<number, ActiveUpgradeTask>()

  let idleTimer: number | null = null
  let isScrollIdle = true
  let isDisposed = false
  let runGeneration = 0

  function getOriginalImg(stageEl: HTMLElement): HTMLImageElement | null {
    return stageEl.querySelector<HTMLImageElement>('img[data-original-img]')
  }

  function clearSlotElementOriginal(stageEl: HTMLElement) {
    const existing = slotRecordByEl.get(stageEl)
    if (existing) {
      URL.revokeObjectURL(existing.blobUrl)
      slotRecordByEl.delete(stageEl)
    }
    delete stageEl.dataset.original
    const img = getOriginalImg(stageEl)
    if (img && img.hasAttribute('src')) {
      img.removeAttribute('src')
    }
  }

  /** 注册/更新槽位 DOM 元素；若槽位绑定的 assetId 变化，立即清除旧原图层防止串图。 */
  function syncSlotElement(slot: number, assetId: number, stageEl: HTMLElement | null) {
    if (!stageEl) {
      const prevEl = slotElBySlot.get(slot)
      if (prevEl) {
        clearSlotElementOriginal(prevEl)
        slotElBySlot.delete(slot)
      }
      return
    }

    slotElBySlot.set(slot, stageEl)
    const record = slotRecordByEl.get(stageEl)
    if (record && record.assetId !== assetId) {
      clearSlotElementOriginal(stageEl)
    }
  }

  function abortAllActiveTasks() {
    runGeneration += 1
    activeTasks.forEach((task) => task.abortController.abort())
    activeTasks.clear()
  }

  function clearAllDisplayedOriginals() {
    abortAllActiveTasks()
    slotElBySlot.forEach((stageEl) => {
      clearSlotElementOriginal(stageEl)
    })
    failedAssetIds.clear()
  }

  function cancelIdleTimer() {
    if (idleTimer !== null) {
      window.clearTimeout(idleTimer)
      idleTimer = null
    }
  }

  function markScrolling() {
    isScrollIdle = false
    abortAllActiveTasks()
    cancelIdleTimer()

    if (!enabled.value || isDisposed) {
      return
    }

    idleTimer = window.setTimeout(() => {
      idleTimer = null
      if (isDisposed) {
        return
      }
      isScrollIdle = true
      void runUpgradePass()
    }, ORIGINAL_UPGRADE_IDLE_MS)
  }

  function scheduleIfIdle() {
    if (isDisposed || !enabled.value || !isScrollIdle) {
      return
    }

    cancelIdleTimer()
    idleTimer = window.setTimeout(() => {
      idleTimer = null
      if (!isDisposed && enabled.value && isScrollIdle) {
        void runUpgradePass()
      }
    }, ORIGINAL_UPGRADE_IDLE_MS)
  }

  function collectUpgradeCandidates(): Array<{
    cell: PooledVirtualCell
    assetId: number
    targetShortEdge: number
    distanceToCenter: number
  }> {
    const container = containerRef.value
    if (!container || container.clientHeight <= 0) {
      return []
    }

    const dpr = window.devicePixelRatio || 1
    const viewTop = container.scrollTop
    const viewBottom = viewTop + container.clientHeight
    const viewCenter = viewTop + container.clientHeight / 2

    const candidates: Array<{
      cell: PooledVirtualCell
      assetId: number
      targetShortEdge: number
      distanceToCenter: number
    }> = []

    for (const cell of visibleCells.value) {
      if (!cell.active) {
        continue
      }
      const meta = store.getLayoutMetaAt(cell.index)
      if (!meta || meta.type !== 'photo' || failedAssetIds.has(meta.id)) {
        continue
      }

      const shortEdgeCss = Math.min(cell.w, cell.h)
      const targetShortEdge = Math.ceil(shortEdgeCss * dpr)
      if (targetShortEdge < MIN_ORIGINAL_CARD_SHORT_EDGE_PX) {
        continue
      }

      // 优先只对当前视口附近卡片执行原图升级。
      const stageEl = slotElBySlot.get(cell.slot)
      if (!stageEl) {
        continue
      }

      const existing = slotRecordByEl.get(stageEl)
      if (
        existing &&
        existing.assetId === meta.id &&
        existing.renderedShortEdge >= targetShortEdge
      ) {
        continue
      }

      const cardTop = scrollMargin.value + cell.y
      const cardBottom = cardTop + cell.h
      if (cardBottom <= viewTop || cardTop >= viewBottom) {
        continue
      }

      candidates.push({
        cell,
        assetId: meta.id,
        targetShortEdge,
        distanceToCenter: Math.abs((cardTop + cardBottom) / 2 - viewCenter),
      })
    }

    candidates.sort((a, b) => a.distanceToCenter - b.distanceToCenter)
    return candidates
  }

  async function runUpgradePass() {
    if (isDisposed || !enabled.value || !isScrollIdle) {
      return
    }

    const generation = ++runGeneration
    const candidates = collectUpgradeCandidates()
    if (candidates.length === 0) {
      return
    }

    // 原图 URL 依赖完整资产的 rootId + relativePath，按需确保可见页已加载。
    const missingIndexes = candidates
      .map((item) => item.cell.index)
      .filter((index) => store.getAssetAt(index) === null)

    if (missingIndexes.length > 0) {
      try {
        await galleryData.ensureIndexesLoaded(missingIndexes)
      } catch {
        return
      }
    }

    if (isDisposed || !enabled.value || !isScrollIdle || generation !== runGeneration) {
      return
    }

    let cursor = 0
    const pump = async () => {
      while (
        !isDisposed &&
        enabled.value &&
        isScrollIdle &&
        generation === runGeneration &&
        cursor < candidates.length
      ) {
        const candidate = candidates[cursor++]!
        if (activeTasks.has(candidate.assetId) || failedAssetIds.has(candidate.assetId)) {
          continue
        }

        const asset = store.getAssetAt(candidate.cell.index)
        if (!asset || asset.id !== candidate.assetId) {
          continue
        }

        const originalUrl = getAssetUrl(asset)
        if (!originalUrl) {
          continue
        }

        const abortController = new AbortController()
        activeTasks.set(candidate.assetId, {
          assetId: candidate.assetId,
          abortController,
        })

        try {
          const blob = await generateOriginalPreview({
            url: originalUrl,
            targetShortEdge: candidate.targetShortEdge,
            sourceWidth: asset.width,
            sourceHeight: asset.height,
            signal: abortController.signal,
          })

          if (
            isDisposed ||
            !enabled.value ||
            !isScrollIdle ||
            generation !== runGeneration ||
            abortController.signal.aborted
          ) {
            continue
          }

          const stageEl = slotElBySlot.get(candidate.cell.slot)
          if (!stageEl || stageEl.dataset.assetId !== String(candidate.assetId)) {
            continue
          }

          const img = getOriginalImg(stageEl)
          if (!img) {
            continue
          }

          const blobUrl = URL.createObjectURL(blob)
          await new Promise<void>((resolve, reject) => {
            const probe = new Image()
            const onAbort = () => {
              probe.onload = null
              probe.onerror = null
              probe.src = ''
              reject(new DOMException('Aborted', 'AbortError'))
            }
            if (abortController.signal.aborted) {
              onAbort()
              return
            }
            abortController.signal.addEventListener('abort', onAbort, { once: true })

            probe.decoding = 'async'
            probe.onload = () => {
              abortController.signal.removeEventListener('abort', onAbort)
              resolve()
            }
            probe.onerror = () => {
              abortController.signal.removeEventListener('abort', onAbort)
              reject(new Error('Failed to load original preview blob'))
            }
            probe.src = blobUrl
          })
            .then(() => {
              if (
                isDisposed ||
                !enabled.value ||
                !isScrollIdle ||
                generation !== runGeneration ||
                stageEl.dataset.assetId !== String(candidate.assetId)
              ) {
                URL.revokeObjectURL(blobUrl)
                return
              }

              clearSlotElementOriginal(stageEl)
              slotRecordByEl.set(stageEl, {
                assetId: candidate.assetId,
                blobUrl,
                renderedShortEdge: candidate.targetShortEdge,
              })
              img.src = blobUrl
              stageEl.dataset.original = '1'
            })
            .catch((error) => {
              URL.revokeObjectURL(blobUrl)
              throw error
            })
        } catch (error) {
          if (!(error instanceof DOMException && error.name === 'AbortError')) {
            failedAssetIds.add(candidate.assetId)
          }
        } finally {
          const currentTask = activeTasks.get(candidate.assetId)
          if (currentTask?.abortController === abortController) {
            activeTasks.delete(candidate.assetId)
          }
        }
      }
    }

    await Promise.all(
      Array.from({ length: Math.min(MAX_CONCURRENT_UPGRADES, candidates.length) }, () => pump())
    )
  }

  watch(enabled, (isEnabled) => {
    if (!isEnabled) {
      cancelIdleTimer()
      clearAllDisplayedOriginals()
      return
    }
    scheduleIfIdle()
  })

  watch(visibleCells, () => {
    scheduleIfIdle()
  })

  onBeforeUnmount(() => {
    isDisposed = true
    cancelIdleTimer()
    clearAllDisplayedOriginals()
    slotElBySlot.clear()
  })

  return {
    syncSlotElement,
    markScrolling,
    clearAllDisplayedOriginals,
  }
}
