import {
  computed,
  inject,
  onScopeDispose,
  provide,
  shallowRef,
  watch,
  type InjectionKey,
  type ShallowRef,
} from 'vue'
import { isLocalAccess } from '@/core/access'
import { galleryApi } from '../api'
import { LIGHTBOX_TILE_PREFETCH_CREDITS } from '../constants'
import { isGalleryTouchInput } from '../input'
import { useGalleryStore } from '../store'
import type { Asset, LightboxCompareSide } from '../types'
import {
  computeDirectionAwareOffsets,
  computeEffectiveTileMaxEdge,
  computeL1Dimensions,
  estimateTextureBytes,
  needsL2ForDisplayScale,
  resolveLightboxPhotoPolicy,
  selectL1EdgeBucket,
  DESKTOP_LIGHTBOX_PHOTO_POLICY,
  type LightboxNavDirection,
  type LightboxPhotoPolicy,
} from './lightboxPhotoPolicy'
import {
  createLightboxTileWorkerPool,
  type DecodeHandle,
  type DecodedFitResult,
  type LightboxTileWorkerPool,
} from './lightboxTileWorkerPool'
import {
  createLightboxWebglSurface,
  type GpuImageEntry,
  type GpuTileTexture,
  type LightboxWebglSurface,
} from './lightboxWebglSurface'
import { useGalleryData } from './useGalleryData'

export type LightboxPhotoTier = 'none' | 'l0' | 'l1' | 'l2'

export interface PhotoSelection {
  readonly visitEpoch: number
  readonly index: number
  readonly asset: Asset
  readonly url: string
  readonly thumbnailUrl: string
}

export interface CurrentPhotoFrame {
  readonly visitEpoch: number
  readonly assetId: number | null
  readonly tier: LightboxPhotoTier
  readonly useFallbackImg: boolean
  readonly fallbackReady: boolean
  /** 当前原图最终失败（用于触发根映射恢复，不受缩略图是否成功影响）。 */
  readonly originalFailed: boolean
  /** 没有任何可展示画面（缩略图与原图均失败）时展示错误占位。 */
  readonly error: boolean
}

interface L1CacheRecord {
  url: string
  bucketEdge: number
  isFullResolution: boolean
  texWidth: number
  texHeight: number
  entry: GpuImageEntry
}

interface L2CacheRecord {
  url: string
  entry: GpuImageEntry
}

interface InFlightFitJob {
  url: string
  bucketEdge: number
  estimatedBytes: number
  priority: 'foreground' | 'prefetch'
  cancelled: boolean
  handle: DecodeHandle<DecodedFitResult>
}

interface InFlightL2Job {
  visitEpoch: number | null
  url: string
  tiles: GpuTileTexture[]
  contextGeneration: number
  cancelled: boolean
  handle: DecodeHandle<boolean>
}

interface CompareZoomState {
  url: string
  isZoomed: boolean
  displayScale: number
}

interface DesiredNeighborTarget {
  index: number
  asset: Asset
  url: string
  rank: number
}

export interface LightboxPhotoSession {
  readonly currentSelection: Readonly<ShallowRef<PhotoSelection | null>>
  readonly currentFrame: Readonly<ShallowRef<CurrentPhotoFrame>>
  /** 共享 WebGL 画布最近一次确实提交了有效绘制的当前照片 visitEpoch（0 表示当前画布尚未画出当前照片）。 */
  readonly paintedVisitEpoch: Readonly<ShallowRef<number>>
  /** 共享 WebGL 画布最近一次确实提交了有效绘制的所有槽位 ID 集合（含邻页 page:<assetId>）。 */
  readonly paintedSlotIds: Readonly<ShallowRef<ReadonlySet<string>>>
  /** 共享 WebGL 画布是否全局可用（区别于单张照片的 useFallbackImg 降级）。 */
  readonly webglAvailable: Readonly<ShallowRef<boolean>>
  /** L1/L2 缓存变化版本号，供 Pager 响应用来决定相邻滑页是否隐藏托底缩略图并重绘。 */
  readonly cacheVersion: Readonly<ShallowRef<number>>
  readonly surface: LightboxWebglSurface
  getRenderEntryForAsset: (asset: Asset | null | undefined) => GpuImageEntry | null
  hasReadyEntryForAsset: (asset: Asset | null | undefined) => boolean
  hasAssetDecodeFailed: (asset: Asset | null | undefined) => boolean
  setViewportMetrics: (width: number, height: number, dpr: number) => void
  setZoomState: (visitEpoch: number, isZoomed: boolean, displayScale: number) => void
  setCompareZoomState: (
    side: LightboxCompareSide,
    asset: Asset | null,
    isZoomed: boolean,
    displayScale: number
  ) => void
  notifyThumbnailReady: (visitEpoch: number) => void
  notifyThumbnailError: (visitEpoch: number) => void
  notifyFallbackImgReady: (visitEpoch: number) => void
  notifyFallbackImgError: (visitEpoch: number) => void
  requestRender: () => void
}

const photoSessionKey: InjectionKey<LightboxPhotoSession> = Symbol('lightboxPhotoSession')

const EMPTY_FRAME: CurrentPhotoFrame = {
  visitEpoch: 0,
  assetId: null,
  tier: 'none',
  useFallbackImg: false,
  fallbackReady: false,
  originalFailed: false,
  error: false,
}

// 统一暗房静态照片调度大脑：单一所有者管 Selection、L1 预算 LRU、当前 L2 槽和真实解码槽。
export function provideLightboxPhotoSession(): LightboxPhotoSession {
  const store = useGalleryStore()
  const galleryData = useGalleryData()

  const currentSelection = shallowRef<PhotoSelection | null>(null)
  const currentFrame = shallowRef<CurrentPhotoFrame>(EMPTY_FRAME)
  const paintedVisitEpoch = shallowRef(0)
  const paintedSlotIds = shallowRef<ReadonlySet<string>>(new Set())
  const webglAvailable = shallowRef(true)
  const cacheVersion = shallowRef(0)

  let policy: LightboxPhotoPolicy = DESKTOP_LIGHTBOX_PHOTO_POLICY
  let workerPool: LightboxTileWorkerPool | null = null
  let sessionOpen = false
  let disposed = false

  let visitEpoch = 0
  let navDirection: LightboxNavDirection = 1
  let lastActiveIndex: number | null = null
  let viewportWidth = typeof window !== 'undefined' ? window.innerWidth : 1920
  let viewportHeight = typeof window !== 'undefined' ? window.innerHeight : 1080
  let viewportDpr = typeof window !== 'undefined' ? Math.max(window.devicePixelRatio || 1, 1) : 1
  let l1BucketEdge = 2560

  let webglFallbackMode = false
  let workerFatalUnavailable = false
  let thumbnailReadyForEpoch = false
  let thumbnailErrorForEpoch = false
  let fallbackImgReadyForEpoch = false
  let fallbackImgFailedForEpoch = false
  let zoomActiveForEpoch = false
  let zoomDisplayScaleForEpoch = 1
  let l2DwellElapsedForEpoch = false
  let l2FailedForEpoch = false
  let l1FailedForEpoch = false
  let l2DwellTimer: number | null = null

  const l1Cache = new Map<string, L1CacheRecord>()
  const l2Cache = new Map<string, L2CacheRecord>()
  const inFlightFits = new Map<string, InFlightFitJob>()
  let inFlightL2: InFlightL2Job | null = null
  const failedPrefetchKeys = new Set<string>()
  const failedCompareL1Urls = new Set<string>()
  const failedCompareL2Urls = new Set<string>()
  const loadingNeighborPages = new Set<number>()
  let lastCompareActiveSide: LightboxCompareSide | null = null
  let lastCompareActiveIndex: number | null = null
  const compareZoomStates: Record<LightboxCompareSide, CompareZoomState> = {
    left: { url: '', isZoomed: false, displayScale: 1 },
    right: { url: '', isZoomed: false, displayScale: 1 },
  }

  const isCompareMode = computed(() => store.lightbox.mode === 'compare')

  const currentAsset = computed(() => {
    const index = store.selection.activeIndex
    return index === undefined ? null : store.getAssetAt(index)
  })

  function resolveCompareAsset(side: LightboxCompareSide): Asset | null {
    const pane = store.lightbox.compare[side]
    if (pane.assetId === undefined) return null
    if (pane.index !== undefined) {
      const byIndex = store.getAssetAt(pane.index)
      if (byIndex && byIndex.id === pane.assetId) return byIndex
    }
    for (const assets of store.paginatedAssets.values()) {
      const found = assets.find((item) => item.id === pane.assetId)
      if (found) return found
    }
    return null
  }

  const compareLeftAsset = computed(() =>
    isCompareMode.value ? resolveCompareAsset('left') : null
  )
  const compareRightAsset = computed(() =>
    isCompareMode.value ? resolveCompareAsset('right') : null
  )

  function getForegroundTargets(): Array<{ asset: Asset; url: string }> {
    const targets: Array<{ asset: Asset; url: string }> = []
    const seen = new Set<string>()

    const pushAsset = (asset: Asset | null) => {
      if (!asset || asset.type === 'video') return
      const url = galleryApi.getAssetUrl(asset)
      if (!url || seen.has(url)) return
      seen.add(url)
      targets.push({ asset, url })
    }

    if (isCompareMode.value) {
      // 激活侧优先于另一侧抢占首个解码槽。
      const activeSide = store.lightbox.compare.activeSide
      const otherSide: LightboxCompareSide = activeSide === 'left' ? 'right' : 'left'
      pushAsset(activeSide === 'left' ? compareLeftAsset.value : compareRightAsset.value)
      pushAsset(otherSide === 'left' ? compareLeftAsset.value : compareRightAsset.value)
      return targets
    }

    if (currentSelection.value) {
      targets.push({ asset: currentSelection.value.asset, url: currentSelection.value.url })
    }
    return targets
  }

  function getForegroundUrlSet(): Set<string> {
    const urls = new Set<string>()
    for (const target of getForegroundTargets()) {
      urls.add(target.url)
    }
    return urls
  }

  const surface = createLightboxWebglSurface({
    onCanvasAttached: handleSurfaceCanvasAttached,
    onFrameRendered: handleSurfaceFrameRendered,
    onContextLost: handleSurfaceContextLost,
    onContextRestored: handleSurfaceContextRestored,
  })

  function handleSurfaceFrameRendered(nextPaintedSlotIds: ReadonlySet<string>) {
    paintedSlotIds.value = nextPaintedSlotIds
    const sel = currentSelection.value
    if (!sel) {
      paintedVisitEpoch.value = 0
      return
    }
    const expectedSlotId = `current:${sel.visitEpoch}`
    if (nextPaintedSlotIds.has(expectedSlotId)) {
      paintedVisitEpoch.value = sel.visitEpoch
    } else if (paintedVisitEpoch.value === sel.visitEpoch) {
      paintedVisitEpoch.value = 0
    }
  }

  function isGlPipelineActive(): boolean {
    return !webglFallbackMode && !workerFatalUnavailable && surface.isAvailable()
  }

  function syncWebglAvailable() {
    webglAvailable.value = isGlPipelineActive()
  }

  function isSessionInteractive(): boolean {
    return !disposed && sessionOpen && store.lightbox.isOpen && !store.lightbox.isClosing
  }

  function isCurrentEpoch(epoch: number): boolean {
    return currentSelection.value?.visitEpoch === epoch
  }

  function bumpCacheVersion() {
    cacheVersion.value += 1
  }

  function clearL2DwellTimer() {
    if (l2DwellTimer !== null) {
      window.clearTimeout(l2DwellTimer)
      l2DwellTimer = null
    }
  }

  function cancelInFlightL2() {
    const job = inFlightL2
    if (!job) return
    inFlightL2 = null
    job.cancelled = true
    job.handle.cancel()
    surface.releaseTiles(job.tiles, job.contextGeneration)
  }

  function releaseAllL2() {
    cancelInFlightL2()
    if (l2Cache.size === 0) return
    for (const record of l2Cache.values()) {
      surface.releaseEntry(record.entry)
    }
    l2Cache.clear()
    bumpCacheVersion()
  }

  function releaseL2ForUrl(url: string) {
    if (inFlightL2 && inFlightL2.url === url) {
      cancelInFlightL2()
    }
    const existing = l2Cache.get(url)
    if (!existing) return
    surface.releaseEntry(existing.entry)
    l2Cache.delete(url)
    bumpCacheVersion()
  }

  function pruneUnusedL2(keepUrls: ReadonlySet<string>) {
    if (inFlightL2 && !keepUrls.has(inFlightL2.url)) {
      cancelInFlightL2()
    }
    let released = false
    for (const [url, record] of l2Cache) {
      if (keepUrls.has(url)) continue
      surface.releaseEntry(record.entry)
      l2Cache.delete(url)
      released = true
    }
    if (released) bumpCacheVersion()
  }

  function cancelAllInFlightFits() {
    for (const job of inFlightFits.values()) {
      job.cancelled = true
      job.handle.cancel()
    }
    inFlightFits.clear()
  }

  function releaseAllL1Cache() {
    for (const record of l1Cache.values()) {
      surface.releaseEntry(record.entry)
    }
    l1Cache.clear()
    bumpCacheVersion()
  }

  function getValidL1(url: string): L1CacheRecord | null {
    const record = l1Cache.get(url)
    if (!record) return null
    if (record.entry.contextGeneration !== surface.getContextGeneration()) {
      l1Cache.delete(url)
      return null
    }
    return record
  }

  function isL1FreshForBucket(record: L1CacheRecord): boolean {
    return record.isFullResolution || record.bucketEdge >= l1BucketEdge
  }

  function touchL1(url: string, record: L1CacheRecord) {
    l1Cache.delete(url)
    l1Cache.set(url, record)
  }

  function getValidL2(url: string): L2CacheRecord | null {
    const record = l2Cache.get(url)
    if (!record) return null
    if (record.entry.contextGeneration !== surface.getContextGeneration()) {
      l2Cache.delete(url)
      return null
    }
    return record
  }

  function getRenderEntryForAsset(asset: Asset | null | undefined): GpuImageEntry | null {
    if (!asset || asset.type === 'video' || !isGlPipelineActive()) {
      return null
    }
    const url = galleryApi.getAssetUrl(asset)
    if (!url) return null

    const l2 = getValidL2(url)
    if (l2) return l2.entry
    return getValidL1(url)?.entry ?? null
  }

  function hasReadyEntryForAsset(asset: Asset | null | undefined): boolean {
    return getRenderEntryForAsset(asset) !== null
  }

  function hasAssetDecodeFailed(asset: Asset | null | undefined): boolean {
    if (!asset || asset.type === 'video') return false
    const url = galleryApi.getAssetUrl(asset)
    if (!url) return false
    return failedCompareL1Urls.has(url)
  }

  function syncCurrentFrame() {
    const sel = currentSelection.value
    if (!sel) {
      currentFrame.value = EMPTY_FRAME
      return
    }

    const glActive = isGlPipelineActive()
    const l2 = glActive ? getValidL2(sel.url) : null
    const l1 = glActive ? getValidL1(sel.url) : null

    if (l2) {
      currentFrame.value = {
        visitEpoch: sel.visitEpoch,
        assetId: sel.asset.id,
        tier: 'l2',
        useFallbackImg: false,
        fallbackReady: false,
        originalFailed: false,
        error: false,
      }
      return
    }

    if (l1) {
      currentFrame.value = {
        visitEpoch: sel.visitEpoch,
        assetId: sel.asset.id,
        tier: 'l1',
        useFallbackImg: false,
        fallbackReady: false,
        originalFailed: false,
        error: false,
      }
      return
    }

    // WebGL/Worker 不可用，或当前图 L1 解码失败且没有进行中的 L2，统一回退单节点 <img>。
    const useFallbackImg =
      !glActive ||
      (l1FailedForEpoch && !inFlightL2 && (!shouldCurrentRequestL2() || l2FailedForEpoch))
    const fallbackReady = useFallbackImg && fallbackImgReadyForEpoch
    const originalFailed = useFallbackImg && fallbackImgFailedForEpoch
    const tier: LightboxPhotoTier = fallbackReady ? 'l2' : thumbnailReadyForEpoch ? 'l0' : 'none'
    // 只有原图和缩略图都失败时才显示错误页；降级 <img> 成功时绝不因缩略图失败报错。
    const error =
      !fallbackReady && !thumbnailReadyForEpoch && thumbnailErrorForEpoch && originalFailed

    currentFrame.value = {
      visitEpoch: sel.visitEpoch,
      assetId: sel.asset.id,
      tier,
      useFallbackImg,
      fallbackReady,
      originalFailed,
      error,
    }
  }

  function enterGlobalFallback() {
    clearL2DwellTimer()
    cancelAllInFlightFits()
    cancelInFlightL2()
    l1Cache.clear()
    l2Cache.clear()
    paintedVisitEpoch.value = 0
    paintedSlotIds.value = new Set()
    syncWebglAvailable()
    bumpCacheVersion()
    syncCurrentFrame()
  }

  function handleSurfaceCanvasAttached() {
    if (!surface.ensureReady()) {
      handleSurfaceContextLost()
      return
    }
    webglFallbackMode = false
    syncWebglAvailable()
    syncCurrentFrame()
    if (isSessionInteractive()) {
      armL2DwellTimerIfNeeded()
      surface.requestRender()
      schedule()
    }
  }

  function handleSurfaceContextLost() {
    webglFallbackMode = true
    enterGlobalFallback()
  }

  function handleSurfaceContextRestored() {
    webglFallbackMode = false
    l1FailedForEpoch = false
    l2FailedForEpoch = false
    failedCompareL1Urls.clear()
    failedCompareL2Urls.clear()
    syncWebglAvailable()
    syncCurrentFrame()
    if (isSessionInteractive()) {
      armL2DwellTimerIfNeeded()
      schedule()
    }
  }

  function computeNeighborIndexes(): number[] {
    const index = isCompareMode.value
      ? store.lightbox.compare[store.lightbox.compare.activeSide].index
      : store.selection.activeIndex
    if (index === undefined || !store.view.preloadOriginalImagesForLightbox) return []
    const offsets = computeDirectionAwareOffsets(
      navDirection,
      policy.neighborForwardCount,
      policy.neighborBackwardCount
    )
    return offsets
      .map((offset) => index + offset)
      .filter((neighbor) => neighbor >= 0 && neighbor < store.totalCount)
  }

  function computeDesiredNeighbors(): DesiredNeighborTarget[] {
    const indexes = computeNeighborIndexes()
    const seenUrls = getForegroundUrlSet()

    const targets: DesiredNeighborTarget[] = []
    for (let i = 0; i < indexes.length; i += 1) {
      const idx = indexes[i]
      const asset = store.getAssetAt(idx)
      if (!asset || asset.type === 'video') continue
      const url = galleryApi.getAssetUrl(asset)
      if (!url || seenUrls.has(url)) continue
      seenUrls.add(url)
      targets.push({ index: idx, asset, url, rank: i + 1 })
    }
    return targets
  }

  function buildPriorityRankMap(neighbors: DesiredNeighborTarget[]): Map<string, number> {
    const ranks = new Map<string, number>()
    for (const url of getForegroundUrlSet()) {
      ranks.set(url, 0)
    }
    for (const item of neighbors) {
      ranks.set(item.url, item.rank)
    }
    return ranks
  }

  // 上传替换期间新旧纹理短暂共存，因此所有在途 L1 任务（含升档替换）都计入预留字节。
  function getTotalReservedL1Bytes(): number {
    let total = 0
    for (const rec of l1Cache.values()) total += rec.entry.bytes
    for (const job of inFlightFits.values()) total += job.estimatedBytes
    return total
  }

  function getTotalReservedL1Count(): number {
    let count = l1Cache.size
    for (const url of inFlightFits.keys()) {
      if (!l1Cache.has(url)) count += 1
    }
    return count
  }

  // 派发预热前尝试腾挪：只淘汰优先级严格低于 candidateRank 的条目，防预算偏紧时循环驱逐。
  function evictL1ForCandidate(
    ranks: Map<string, number>,
    extraBytes: number,
    extraCount: number,
    candidateRank: number
  ): boolean {
    const foregroundUrls = getForegroundUrlSet()
    const budgetBytes = policy.l1BudgetBytes
    const maxEntries = policy.l1MaxEntries

    const isWithinLimit = () =>
      getTotalReservedL1Bytes() + extraBytes <= budgetBytes &&
      getTotalReservedL1Count() + extraCount <= maxEntries

    if (isWithinLimit()) return true

    const candidates = [...l1Cache.values()]
      .filter((rec) => !foregroundUrls.has(rec.url))
      .map((rec, order) => ({
        rec,
        rank: ranks.get(rec.url) ?? Number.POSITIVE_INFINITY,
        order,
      }))
      .filter((item) => item.rank > candidateRank)
      .sort((a, b) => (b.rank !== a.rank ? b.rank - a.rank : a.order - b.order))

    let evicted = false
    for (const item of candidates) {
      if (isWithinLimit()) break
      surface.releaseEntry(item.rec.entry)
      l1Cache.delete(item.rec.url)
      evicted = true
    }

    if (evicted) bumpCacheVersion()
    return isWithinLimit()
  }

  // 上传完成或窗口收敛后的硬约束回收：先清窗外（Infinity），仍超预算再清最远低优先邻居，仅保护当前前景图。
  function pruneL1ToBudget(ranks: Map<string, number>) {
    const foregroundUrls = getForegroundUrlSet()
    const budgetBytes = policy.l1BudgetBytes
    const maxEntries = policy.l1MaxEntries

    const isOverLimit = () =>
      getTotalReservedL1Bytes() > budgetBytes || getTotalReservedL1Count() > maxEntries

    if (!isOverLimit()) return

    const candidates = [...l1Cache.values()]
      .filter((rec) => !foregroundUrls.has(rec.url))
      .map((rec, order) => ({
        rec,
        rank: ranks.get(rec.url) ?? Number.POSITIVE_INFINITY,
        order,
      }))
      .sort((a, b) => (b.rank !== a.rank ? b.rank - a.rank : a.order - b.order))

    let evicted = false
    for (const item of candidates) {
      if (!isOverLimit()) break
      surface.releaseEntry(item.rec.entry)
      l1Cache.delete(item.rec.url)
      evicted = true
    }

    if (evicted) bumpCacheVersion()
  }

  function shouldCurrentRequestL2(): boolean {
    const sel = currentSelection.value
    if (!sel || l2FailedForEpoch || !isGlPipelineActive()) return false
    if (getValidL2(sel.url)) return false

    const maxTex = surface.getMaxTextureSize()
    const dims = computeL1Dimensions(
      sel.asset.width ?? 0,
      sel.asset.height ?? 0,
      l1BucketEdge,
      maxTex
    )
    if (dims.isFullResolution) return false

    const l1 = getValidL1(sel.url)
    if (l1?.isFullResolution) return false

    if (zoomActiveForEpoch) {
      if (!l1) return true
      return needsL2ForDisplayScale(
        sel.asset.width ?? 0,
        sel.asset.height ?? 0,
        l1.texWidth,
        l1.texHeight,
        zoomDisplayScaleForEpoch,
        viewportDpr
      )
    }

    return policy.l2DwellMs !== null && l2DwellElapsedForEpoch
  }

  function shouldCompareAssetRequestL2(asset: Asset, url: string): boolean {
    if (!isGlPipelineActive() || failedCompareL2Urls.has(url) || getValidL2(url)) return false

    const maxTex = surface.getMaxTextureSize()
    const dims = computeL1Dimensions(asset.width ?? 0, asset.height ?? 0, l1BucketEdge, maxTex)
    if (dims.isFullResolution) return false

    const l1 = getValidL1(url)
    if (l1?.isFullResolution) return false

    const zoomStates = [compareZoomStates.left, compareZoomStates.right].filter(
      (state) => state.url === url && state.isZoomed
    )
    if (zoomStates.length === 0) return false

    const maxScale = Math.max(...zoomStates.map((state) => state.displayScale))
    if (!l1) return true
    return needsL2ForDisplayScale(
      asset.width ?? 0,
      asset.height ?? 0,
      l1.texWidth,
      l1.texHeight,
      maxScale,
      viewportDpr
    )
  }

  function armL2DwellTimerIfNeeded() {
    clearL2DwellTimer()
    if (isCompareMode.value) return
    const sel = currentSelection.value
    if (
      !sel ||
      !isSessionInteractive() ||
      policy.l2DwellMs === null ||
      !isGlPipelineActive() ||
      l2DwellElapsedForEpoch ||
      l2FailedForEpoch ||
      getValidL2(sel.url)
    ) {
      return
    }

    const dims = computeL1Dimensions(
      sel.asset.width ?? 0,
      sel.asset.height ?? 0,
      l1BucketEdge,
      surface.getMaxTextureSize()
    )
    if (dims.isFullResolution) return

    const expectedEpoch = sel.visitEpoch
    l2DwellTimer = window.setTimeout(() => {
      l2DwellTimer = null
      if (!isSessionInteractive() || !isCurrentEpoch(expectedEpoch)) return
      l2DwellElapsedForEpoch = true
      schedule()
    }, policy.l2DwellMs)
  }

  function ensureWorkerPool(): LightboxTileWorkerPool {
    if (!workerPool) {
      workerPool = createLightboxTileWorkerPool(policy.workerCount)
      workerPool.setOnSlotFree(() => {
        if (isSessionInteractive()) schedule()
      })
      workerPool.setOnFatalError((error) => {
        console.warn(
          '[gallery:lightbox] Lightbox tile worker unavailable, falling back to <img>:',
          error
        )
        workerFatalUnavailable = true
        enterGlobalFallback()
      })
    }
    return workerPool
  }

  function getPrefetchFailureKey(url: string, bucketEdge: number): string {
    return `${url}@${bucketEdge}`
  }

  function startL1Job(
    asset: Asset,
    url: string,
    priority: 'foreground' | 'prefetch',
    targetBucket: number
  ): boolean {
    if (inFlightFits.has(url)) return false
    if (!surface.ensureReady()) {
      handleSurfaceContextLost()
      return false
    }

    const maxTex = surface.getMaxTextureSize()
    const srcW = asset.width ?? 0
    const srcH = asset.height ?? 0
    const target = computeL1Dimensions(srcW, srcH, targetBucket, maxTex)
    const estimatedBytes =
      target.width > 0 && target.height > 0
        ? estimateTextureBytes(target.width, target.height, true)
        : estimateTextureBytes(targetBucket, Math.round((targetBucket * 9) / 16), true)

    const pool = ensureWorkerPool()
    const handle = pool.startFit({
      url,
      targetWidth: target.width,
      targetHeight: target.height,
      maxEdge: Math.min(targetBucket, maxTex),
    })
    if (!handle) return false

    const job: InFlightFitJob = {
      url,
      bucketEdge: targetBucket,
      estimatedBytes,
      priority,
      cancelled: false,
      handle,
    }
    inFlightFits.set(url, job)

    void handle.promise
      .then(async (decoded) => {
        if (!decoded || job.cancelled || !isSessionInteractive()) {
          decoded?.bitmap.close()
          return
        }

        const sourceWidth = srcW > 0 ? srcW : decoded.width
        const sourceHeight = srcH > 0 ? srcH : decoded.height
        const uploadContextGen = surface.getContextGeneration()
        const tile = await surface.uploadTile({
          bitmap: decoded.bitmap,
          x: 0,
          y: 0,
          width: sourceWidth,
          height: sourceHeight,
          priority: job.priority,
          isCancelled: () => job.cancelled || !isSessionInteractive(),
        })
        if (!tile) return

        if (
          job.cancelled ||
          !isSessionInteractive() ||
          uploadContextGen !== surface.getContextGeneration()
        ) {
          surface.releaseTiles([tile], uploadContextGen)
          return
        }

        const entry: GpuImageEntry = {
          url,
          tier: 'l1',
          sourceWidth,
          sourceHeight,
          tiles: [tile],
          bytes: tile.bytes,
          contextGeneration: uploadContextGen,
        }

        const existing = l1Cache.get(url)
        if (existing) {
          surface.releaseEntry(existing.entry)
          l1Cache.delete(url)
        }

        const isFullRes = srcW > 0 && srcH > 0 && tile.texWidth >= srcW && tile.texHeight >= srcH
        l1Cache.set(url, {
          url,
          bucketEdge: targetBucket,
          isFullResolution: isFullRes,
          texWidth: tile.texWidth,
          texHeight: tile.texHeight,
          entry,
        })
        failedPrefetchKeys.delete(getPrefetchFailureKey(url, targetBucket))
        failedCompareL1Urls.delete(url)
        bumpCacheVersion()

        if (currentSelection.value?.url === url) {
          l1FailedForEpoch = false
          syncCurrentFrame()
          surface.renderNow()
        } else if (isCompareMode.value && getForegroundUrlSet().has(url)) {
          surface.renderNow()
        }
      })
      .catch((error: unknown) => {
        if (job.cancelled) return
        if (currentSelection.value?.url === url) {
          console.warn('[gallery:lightbox] Failed to decode lightbox L1 image:', error)
          l1FailedForEpoch = true
          syncCurrentFrame()
        } else if (isCompareMode.value && getForegroundUrlSet().has(url)) {
          console.warn('[gallery:lightbox] Failed to decode lightbox compare L1 image:', error)
          failedCompareL1Urls.add(url)
          bumpCacheVersion()
        } else {
          // 记住坏邻图，避免同一轮预热陷入无限重试循环；用户真正切到该图时仍允许前景重试一次。
          failedPrefetchKeys.add(getPrefetchFailureKey(url, targetBucket))
        }
      })
      .finally(() => {
        if (inFlightFits.get(url) === job) {
          inFlightFits.delete(url)
        }
        if (isSessionInteractive()) {
          const neighbors = computeDesiredNeighbors()
          pruneL1ToBudget(buildPriorityRankMap(neighbors))
          schedule()
        }
      })

    return true
  }

  function startL2Job(asset: Asset, url: string, expectedEpoch: number | null): boolean {
    if (inFlightL2 || !surface.ensureReady()) return false

    const pool = ensureWorkerPool()
    const maxTileEdge = computeEffectiveTileMaxEdge(surface.getMaxTextureSize())
    const contextGeneration = surface.getContextGeneration()
    const tiles: GpuTileTexture[] = []
    let actualWidth = asset.width ?? 0
    let actualHeight = asset.height ?? 0

    const isJobStillRelevant = () =>
      expectedEpoch !== null
        ? isCurrentEpoch(expectedEpoch)
        : isCompareMode.value && getForegroundUrlSet().has(url)

    let job!: InFlightL2Job
    const handle = pool.startFullTiles({
      url,
      maxTileEdge,
      initialCredits: LIGHTBOX_TILE_PREFETCH_CREDITS,
      onMeta: (size) => {
        if (
          asset.width &&
          asset.height &&
          (size.width !== asset.width || size.height !== asset.height)
        ) {
          throw new Error(
            `Lightbox L2 dimensions do not match metadata: ${size.width}x${size.height}`
          )
        }
        actualWidth = size.width
        actualHeight = size.height
      },
      onTile: async (decodedTile) => {
        const uploaded = await surface.uploadTile({
          bitmap: decodedTile.bitmap,
          x: decodedTile.x,
          y: decodedTile.y,
          width: decodedTile.width,
          height: decodedTile.height,
          priority: 'foreground',
          isCancelled: () => job.cancelled || !isJobStillRelevant(),
        })
        if (!uploaded) return
        if (job.cancelled || !isJobStillRelevant()) {
          surface.releaseTiles([uploaded], contextGeneration)
          return
        }
        tiles.push(uploaded)
      },
    })
    if (!handle) return false

    job = {
      visitEpoch: expectedEpoch,
      url,
      tiles,
      contextGeneration,
      cancelled: false,
      handle,
    }
    inFlightL2 = job

    void handle.promise
      .then((completed) => {
        if (
          !completed ||
          job.cancelled ||
          !isSessionInteractive() ||
          !isJobStillRelevant() ||
          contextGeneration !== surface.getContextGeneration() ||
          tiles.length === 0
        ) {
          job.cancelled = true
          surface.releaseTiles(tiles, contextGeneration)
          return
        }

        const totalBytes = tiles.reduce((sum, tile) => sum + tile.bytes, 0)
        const existing = l2Cache.get(url)
        if (existing) {
          surface.releaseEntry(existing.entry)
        }
        l2Cache.set(url, {
          url,
          entry: {
            url,
            tier: 'l2',
            sourceWidth: actualWidth,
            sourceHeight: actualHeight,
            tiles,
            bytes: totalBytes,
            contextGeneration,
          },
        })
        pruneUnusedL2(getForegroundUrlSet())
        if (expectedEpoch !== null) {
          l2FailedForEpoch = false
          syncCurrentFrame()
        } else {
          failedCompareL2Urls.delete(url)
        }
        bumpCacheVersion()
        surface.renderNow()
      })
      .catch((error: unknown) => {
        // 先标终止并通知 Worker 取消，确保队列里第二块在途瓦片不会再写回 tiles 泄漏显存。
        const wasAlreadyCancelled = job.cancelled
        job.cancelled = true
        job.handle.cancel()
        surface.releaseTiles(tiles, contextGeneration)
        if (wasAlreadyCancelled) return
        if (isJobStillRelevant()) {
          console.warn('[gallery:lightbox] Failed to load lightbox L2 tiles:', error)
          if (expectedEpoch !== null) {
            l2FailedForEpoch = true
            syncCurrentFrame()
          } else {
            failedCompareL2Urls.add(url)
            bumpCacheVersion()
          }
        }
      })
      .finally(() => {
        if (inFlightL2 === job) inFlightL2 = null
        if (isSessionInteractive()) schedule()
      })

    return true
  }

  // 只请求尚未加载的分页；已加载短页（如末尾删除后缺项）绝不再请求，由 paginatedAssetsVersion 驱动重调度。
  function requestUnloadedNeighborPages() {
    const perPage = Math.max(store.perPage, 1)
    const indexes = computeNeighborIndexes()
    const unloadedIndexes: number[] = []
    const requestedPages: number[] = []

    for (const idx of indexes) {
      if (store.getAssetAt(idx)) continue
      const page = Math.floor(idx / perPage) + 1
      if (store.isPageLoaded(page) || loadingNeighborPages.has(page)) continue
      loadingNeighborPages.add(page)
      requestedPages.push(page)
      unloadedIndexes.push(idx)
    }

    if (unloadedIndexes.length === 0) return

    void galleryData
      .ensureIndexesLoaded(unloadedIndexes)
      .catch((error: unknown) => {
        console.warn('[gallery:lightbox] Failed to load neighbor gallery page for lightbox:', error)
      })
      .finally(() => {
        for (const page of requestedPages) {
          loadingNeighborPages.delete(page)
        }
      })
  }

  // 拉取式调度器：每次根据最新期望窗口重算所有在途任务，绝不积压过期的连续导航指令。
  function schedule() {
    if (!isSessionInteractive() || !isGlPipelineActive() || !surface.hasCanvas()) {
      return
    }

    const foregroundTargets = getForegroundTargets()
    const foregroundUrls = getForegroundUrlSet()
    const neighbors = computeDesiredNeighbors()
    const ranks = buildPriorityRankMap(neighbors)
    const desiredUrls = new Set(ranks.keys())

    // 1. 按最新选择重算全部在途 L1 任务（包含已离开的前景图）：仍是邻居降级，出窗立即取消。
    for (const [url, job] of inFlightFits) {
      if (foregroundUrls.has(url)) {
        job.priority = 'foreground'
      } else if (desiredUrls.has(url)) {
        job.priority = 'prefetch'
      } else {
        job.cancelled = true
        job.handle.cancel()
        inFlightFits.delete(url)
      }
    }

    // 2. 前景图最高优先级（不重复并发解码同一 URL 的两张 8K）。
    let foregroundNeedsSlot = false
    let allForegroundHaveSharpFrame = true

    if (isCompareMode.value) {
      const maxTex = surface.getMaxTextureSize()
      for (const target of foregroundTargets) {
        const existingL1 = getValidL1(target.url)
        const hasFreshL1 = existingL1 !== null && isL1FreshForBucket(existingL1)
        const hasL2 = getValidL2(target.url) !== null
        const wantsL2 = shouldCompareAssetRequestL2(target.asset, target.url)
        const fitInFlight = inFlightFits.get(target.url)

        if (!existingL1 && !hasL2) {
          allForegroundHaveSharpFrame = false
        }

        if (wantsL2 && !hasL2 && !inFlightL2 && !fitInFlight) {
          foregroundNeedsSlot = true
          if (!startL2Job(target.asset, target.url, null)) {
            cancelLowestPriorityPrefetch(ranks)
            return
          }
        } else if (
          !hasFreshL1 &&
          !hasL2 &&
          !failedCompareL1Urls.has(target.url) &&
          !fitInFlight &&
          (!inFlightL2 || inFlightL2.url !== target.url)
        ) {
          foregroundNeedsSlot = true
          const estTarget = computeL1Dimensions(
            target.asset.width ?? 0,
            target.asset.height ?? 0,
            l1BucketEdge,
            maxTex
          )
          const estBytes =
            estTarget.width > 0 && estTarget.height > 0
              ? estimateTextureBytes(estTarget.width, estTarget.height, true)
              : 0
          evictL1ForCandidate(ranks, estBytes, existingL1 ? 0 : 1, 0)
          if (!startL1Job(target.asset, target.url, 'foreground', l1BucketEdge)) {
            cancelLowestPriorityPrefetch(ranks)
            return
          }
        }
      }
    } else {
      const sel = currentSelection.value
      if (sel) {
        const existingL1 = getValidL1(sel.url)
        const hasFreshL1 = existingL1 !== null && isL1FreshForBucket(existingL1)
        const hasL2 = getValidL2(sel.url) !== null
        const wantsL2 = shouldCurrentRequestL2()
        const currentFitInFlight = inFlightFits.get(sel.url)

        if (!existingL1 && !hasL2) {
          allForegroundHaveSharpFrame = false
        }

        if (wantsL2 && !hasL2 && !inFlightL2 && !currentFitInFlight) {
          foregroundNeedsSlot = true
          if (!startL2Job(sel.asset, sel.url, sel.visitEpoch)) {
            cancelLowestPriorityPrefetch(ranks)
            return
          }
        } else if (
          !hasFreshL1 &&
          !hasL2 &&
          !l1FailedForEpoch &&
          !currentFitInFlight &&
          !inFlightL2
        ) {
          foregroundNeedsSlot = true
          const estTarget = computeL1Dimensions(
            sel.asset.width ?? 0,
            sel.asset.height ?? 0,
            l1BucketEdge,
            surface.getMaxTextureSize()
          )
          const estBytes =
            estTarget.width > 0 && estTarget.height > 0
              ? estimateTextureBytes(estTarget.width, estTarget.height, true)
              : 0
          evictL1ForCandidate(ranks, estBytes, existingL1 ? 0 : 1, 0)
          if (!startL1Job(sel.asset, sel.url, 'foreground', l1BucketEdge)) {
            cancelLowestPriorityPrefetch(ranks)
            return
          }
        }
      }
    }

    // 3. 当前前景图尚无任何高清帧且还在解码时，暂缓邻图预热，把 CPU/IO 全力让给前景图。
    if (!allForegroundHaveSharpFrame || foregroundNeedsSlot) {
      return
    }

    // 4. 在空余解码槽上按方向优先级并行预热相邻 L1。
    if (!store.view.preloadOriginalImagesForLightbox) return
    requestUnloadedNeighborPages()

    const pool = ensureWorkerPool()
    if (!pool.available) return
    const maxTex = surface.getMaxTextureSize()
    for (const target of neighbors) {
      if (pool.idleCount <= 0) break
      if (inFlightFits.has(target.url)) continue
      if (failedPrefetchKeys.has(getPrefetchFailureKey(target.url, l1BucketEdge))) continue
      const cached = getValidL1(target.url)
      if (cached && isL1FreshForBucket(cached)) continue

      const dims = computeL1Dimensions(
        target.asset.width ?? 0,
        target.asset.height ?? 0,
        l1BucketEdge,
        maxTex
      )
      const estBytes =
        dims.width > 0 && dims.height > 0
          ? estimateTextureBytes(dims.width, dims.height, true)
          : estimateTextureBytes(l1BucketEdge, Math.round((l1BucketEdge * 9) / 16), true)

      const extraCount = cached ? 0 : 1
      if (!evictL1ForCandidate(ranks, estBytes, extraCount, target.rank)) {
        // 预算已满且缓存里都是比当前候选优先级更高的条目，停止继续预热更远的图。
        break
      }

      startL1Job(target.asset, target.url, 'prefetch', l1BucketEdge)
    }
  }

  function cancelLowestPriorityPrefetch(ranks: Map<string, number>) {
    let victim: InFlightFitJob | null = null
    let worstRank = -1
    for (const job of inFlightFits.values()) {
      if (job.priority !== 'prefetch') continue
      const rank = ranks.get(job.url) ?? Number.POSITIVE_INFINITY
      if (rank > worstRank) {
        worstRank = rank
        victim = job
      }
    }
    if (victim) {
      victim.cancelled = true
      victim.handle.cancel()
      inFlightFits.delete(victim.url)
    }
  }

  function resetSession() {
    sessionOpen = false
    clearL2DwellTimer()
    loadingNeighborPages.clear()
    failedPrefetchKeys.clear()
    failedCompareL1Urls.clear()
    failedCompareL2Urls.clear()
    cancelAllInFlightFits()
    releaseAllL2()
    releaseAllL1Cache()
    surface.drainUploads()
    surface.clearCanvas()
    workerPool?.dispose()
    workerPool = null
    currentSelection.value = null
    currentFrame.value = EMPTY_FRAME
    paintedVisitEpoch.value = 0
    paintedSlotIds.value = new Set()
    lastActiveIndex = null
    lastCompareActiveSide = null
    lastCompareActiveIndex = null
    compareZoomStates.left = { url: '', isZoomed: false, displayScale: 1 }
    compareZoomStates.right = { url: '', isZoomed: false, displayScale: 1 }
    navDirection = 1
    webglFallbackMode = false
    workerFatalUnavailable = false
    zoomActiveForEpoch = false
    zoomDisplayScaleForEpoch = 1
    l2DwellElapsedForEpoch = false
    l2FailedForEpoch = false
    l1FailedForEpoch = false
    thumbnailReadyForEpoch = false
    thumbnailErrorForEpoch = false
    fallbackImgReadyForEpoch = false
    fallbackImgFailedForEpoch = false
    syncWebglAvailable()
  }

  function handleSelectionChange() {
    if (!store.lightbox.isOpen) {
      if (sessionOpen) resetSession()
      return
    }

    if (!sessionOpen) {
      sessionOpen = true
      policy = resolveLightboxPhotoPolicy({
        isLocalAccess: isLocalAccess(),
        isCompactWindow: store.isCompactWindow,
        isTouchInput: isGalleryTouchInput(store.lightbox.inputType),
      })
      l1BucketEdge = selectL1EdgeBucket(
        viewportWidth,
        viewportHeight,
        viewportDpr,
        policy.l1EdgeBuckets
      )
      webglFallbackMode = !surface.isAvailable()
      syncWebglAvailable()
    }

    if (store.lightbox.isClosing) {
      clearL2DwellTimer()
      cancelAllInFlightFits()
      cancelInFlightL2()
      return
    }

    if (isCompareMode.value) {
      clearL2DwellTimer()
      currentSelection.value = null
      currentFrame.value = EMPTY_FRAME
      paintedVisitEpoch.value = 0

      const activeSide = store.lightbox.compare.activeSide
      const activeIndex = store.lightbox.compare[activeSide].index
      if (activeIndex !== undefined) {
        // 仅在同一激活侧连续切图时更新预取方向，切换左右焦点不改写方向。
        if (lastCompareActiveSide === activeSide && lastCompareActiveIndex !== null) {
          const delta = activeIndex - lastCompareActiveIndex
          if (delta > 0) navDirection = 1
          else if (delta < 0) navDirection = -1
        }
        lastCompareActiveSide = activeSide
        lastCompareActiveIndex = activeIndex
      }

      const foregroundUrls = getForegroundUrlSet()
      pruneUnusedL2(foregroundUrls)
      for (const url of foregroundUrls) {
        const cachedL1 = getValidL1(url)
        if (cachedL1) touchL1(url, cachedL1)
      }

      surface.requestRender()
      schedule()
      return
    }

    lastCompareActiveSide = null
    lastCompareActiveIndex = null
    const index = store.selection.activeIndex
    const asset = currentAsset.value
    if (index === undefined || !asset || asset.type === 'video') {
      clearL2DwellTimer()
      releaseAllL2()
      currentSelection.value = null
      currentFrame.value = EMPTY_FRAME
      paintedVisitEpoch.value = 0
      if (index !== undefined) lastActiveIndex = index
      surface.requestRender()
      schedule()
      return
    }

    const url = galleryApi.getAssetUrl(asset)
    if (
      currentSelection.value &&
      currentSelection.value.asset.id === asset.id &&
      currentSelection.value.url === url &&
      currentSelection.value.index === index
    ) {
      return
    }

    if (lastActiveIndex !== null) {
      const delta = index - lastActiveIndex
      if (delta === 1) navDirection = 1
      else if (delta === -1) navDirection = -1
    }
    lastActiveIndex = index

    clearL2DwellTimer()
    visitEpoch += 1
    paintedVisitEpoch.value = 0
    thumbnailReadyForEpoch = false
    thumbnailErrorForEpoch = false
    fallbackImgReadyForEpoch = false
    fallbackImgFailedForEpoch = false
    zoomActiveForEpoch = false
    zoomDisplayScaleForEpoch = 1
    l2DwellElapsedForEpoch = false
    l2FailedForEpoch = false
    l1FailedForEpoch = false

    pruneUnusedL2(new Set([url]))

    const cachedL1 = getValidL1(url)
    if (cachedL1) touchL1(url, cachedL1)

    currentSelection.value = {
      visitEpoch,
      index,
      asset,
      url,
      thumbnailUrl: galleryApi.getThumbnailUrl(asset.hash),
    }

    syncCurrentFrame()
    armL2DwellTimerIfNeeded()
    surface.requestRender()
    schedule()
  }

  function setViewportMetrics(width: number, height: number, dpr: number) {
    if (width <= 0 || height <= 0) return
    viewportWidth = width
    viewportHeight = height
    viewportDpr = Math.max(dpr || 1, 1)

    if (!sessionOpen) return
    const nextBucket = selectL1EdgeBucket(
      viewportWidth,
      viewportHeight,
      viewportDpr,
      policy.l1EdgeBuckets,
      l1BucketEdge
    )
    if (nextBucket !== l1BucketEdge) {
      l1BucketEdge = nextBucket
      if (isSessionInteractive()) {
        armL2DwellTimerIfNeeded()
        schedule()
      }
    }
  }

  function setZoomState(epoch: number, isZoomed: boolean, displayScale: number) {
    if (!isCurrentEpoch(epoch) || !isSessionInteractive()) return
    zoomActiveForEpoch = isZoomed
    zoomDisplayScaleForEpoch = displayScale

    if (isZoomed) {
      clearL2DwellTimer()
      schedule()
      return
    }

    if (policy.releaseL2OnFitReturn) {
      const sel = currentSelection.value
      if (sel) releaseL2ForUrl(sel.url)
      syncCurrentFrame()
      surface.requestRender()
    } else {
      armL2DwellTimerIfNeeded()
    }
  }

  function setCompareZoomState(
    side: LightboxCompareSide,
    asset: Asset | null,
    isZoomed: boolean,
    displayScale: number
  ) {
    const url = asset ? galleryApi.getAssetUrl(asset) : ''
    const prevUrl = compareZoomStates[side].url
    compareZoomStates[side] = { url, isZoomed, displayScale }

    if (!isSessionInteractive() || !isCompareMode.value) return

    if (isZoomed && url) {
      schedule()
      return
    }

    if (policy.releaseL2OnFitReturn) {
      const otherSide: LightboxCompareSide = side === 'left' ? 'right' : 'left'
      const candidateUrl = url || prevUrl
      if (
        candidateUrl &&
        !(
          compareZoomStates[otherSide].url === candidateUrl && compareZoomStates[otherSide].isZoomed
        )
      ) {
        releaseL2ForUrl(candidateUrl)
        surface.requestRender()
      }
    }
  }

  function notifyThumbnailReady(epoch: number) {
    if (!isCurrentEpoch(epoch)) return
    thumbnailReadyForEpoch = true
    thumbnailErrorForEpoch = false
    syncCurrentFrame()
  }

  function notifyThumbnailError(epoch: number) {
    if (!isCurrentEpoch(epoch)) return
    thumbnailErrorForEpoch = true
    syncCurrentFrame()
  }

  function notifyFallbackImgReady(epoch: number) {
    if (!isCurrentEpoch(epoch)) return
    fallbackImgReadyForEpoch = true
    fallbackImgFailedForEpoch = false
    syncCurrentFrame()
  }

  function notifyFallbackImgError(epoch: number) {
    if (!isCurrentEpoch(epoch)) return
    fallbackImgReadyForEpoch = false
    fallbackImgFailedForEpoch = true
    syncCurrentFrame()
  }

  watch(
    [
      () => store.lightbox.isOpen,
      () => store.lightbox.isClosing,
      () => store.lightbox.mode,
      () => store.lightbox.compare.activeSide,
      () => store.lightbox.compare.left.assetId,
      () => store.lightbox.compare.left.index,
      () => store.lightbox.compare.right.assetId,
      () => store.lightbox.compare.right.index,
      () => (compareLeftAsset.value ? galleryApi.getAssetUrl(compareLeftAsset.value) : ''),
      () => (compareRightAsset.value ? galleryApi.getAssetUrl(compareRightAsset.value) : ''),
      () => store.selection.activeIndex,
      () => currentAsset.value?.id,
      () => currentAsset.value?.hash,
      () => (currentAsset.value ? galleryApi.getAssetUrl(currentAsset.value) : ''),
    ],
    handleSelectionChange,
    { immediate: true, flush: 'sync' }
  )

  watch(
    () => [
      store.view.preloadOriginalImagesForLightbox,
      store.queryVersion,
      store.paginatedAssetsVersion,
      store.totalCount,
      store.perPage,
    ],
    () => {
      if (isSessionInteractive()) schedule()
    }
  )

  onScopeDispose(() => {
    disposed = true
    resetSession()
    surface.dispose()
  })

  const session: LightboxPhotoSession = {
    currentSelection,
    currentFrame,
    paintedVisitEpoch,
    paintedSlotIds,
    webglAvailable,
    cacheVersion,
    surface,
    getRenderEntryForAsset,
    hasReadyEntryForAsset,
    hasAssetDecodeFailed,
    setViewportMetrics,
    setZoomState,
    setCompareZoomState,
    notifyThumbnailReady,
    notifyThumbnailError,
    notifyFallbackImgReady,
    notifyFallbackImgError,
    requestRender: () => surface.requestRender(),
  }

  provide(photoSessionKey, session)
  return session
}

export function useLightboxPhotoSession(): LightboxPhotoSession {
  const session = inject(photoSessionKey)
  if (!session) throw new Error('Lightbox photo session must be provided by GalleryLightbox')
  return session
}
