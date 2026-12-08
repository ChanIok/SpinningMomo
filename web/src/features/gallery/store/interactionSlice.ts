import { reactive, computed, ref, type Ref } from 'vue'
import type {
  Asset,
  AssetLayoutMetaItem,
  SelectionState,
  LightboxState,
  LightboxCompareSide,
  LightboxComparePaneState,
  LightboxCompareState,
  DetailsPanelFocus,
  BatchSelectionSummary,
} from '../types'
import { isGalleryTouchInput, type GalleryInputType } from '../input'
import { LIGHTBOX_MAX_ZOOM, LIGHTBOX_MIN_ZOOM } from '../constants'
import { createDefaultGallerySettings, type GallerySettings } from './persistence'

interface InteractionSliceArgs {
  // 由 Store 传入 gallerySettings 根对象，仅用于持久化暗房偏好。
  settings: Ref<GallerySettings>
  // interaction 依赖 query 结果集做局部 patch 与 lightbox 边界裁剪。
  totalCount: Ref<number>
  paginatedAssets: Ref<Map<number, Asset[]>>
  layoutMetaItems: Ref<AssetLayoutMetaItem[]>
  // 由 index 注入，确保 interaction 修改缓存后能触发观察者更新。
  bumpPaginatedAssetsVersion: () => void
  bumpLayoutVisualVersion: () => void
}

/**
 * Interaction Slice
 *
 * 关注点:
 * - 用户交互态：selection / lightbox / details focus
 * - 与交互强耦合的“本地即时 patch”（评分、描述）
 */
export function createInteractionSlice(args: InteractionSliceArgs) {
  const {
    settings,
    totalCount,
    paginatedAssets,
    layoutMetaItems,
    bumpPaginatedAssetsVersion,
    bumpLayoutVisualVersion,
  } = args

  // selection 的语义分层：
  // - selectedIds: 当前选择集合（browse 通常为单项，multi-select 可多项）
  // - anchorIndex: 范围选择锚点
  // - activeIndex: 当前结果集位置（可能随查询变化失效）
  // - activeAssetId: 当前聚焦资产身份（跨查询变化保持语义）
  const selection = reactive<SelectionState>({
    mode: 'browse',
    selectedIds: new Set<number>(),
    anchorIndex: undefined,
    // activeIndex 是当前结果集里的位置缓存；筛选/排序变化后可能失效，需要重定位。
    activeIndex: undefined,
    // activeAssetId 才是“当前聚焦资产”的身份真相源，用来跨结果集变化保留语义。
    activeAssetId: undefined,
  })

  function createDefaultComparePaneState(): LightboxComparePaneState {
    return {
      assetId: undefined,
      index: undefined,
      zoom: 1.0,
      fitMode: 'contain',
      rotationDegrees: 0,
    }
  }

  // 以下两项是跨会话保留的暗房用户偏好，挂载进 reactive 后由 Vue 自动解包，保持 gallerySettings 为单一真相源。
  const showFilmstripSetting = computed({
    get: () => settings.value.lightbox.showFilmstrip,
    set: (show: boolean) => {
      settings.value.lightbox.showFilmstrip = show
    },
  })

  const compareSyncViewportSetting = computed({
    get: () => settings.value.lightbox.compareSyncViewport,
    set: (sync: boolean) => {
      settings.value.lightbox.compareSyncViewport = sync
    },
  })

  function createLightboxCompareState(
    overrides: Partial<Omit<LightboxCompareState, 'syncViewport'>> = {}
  ): LightboxCompareState {
    return {
      activeSide: overrides.activeSide ?? 'right',
      syncViewport: compareSyncViewportSetting as unknown as boolean,
      left: overrides.left ?? createDefaultComparePaneState(),
      right: overrides.right ?? createDefaultComparePaneState(),
    }
  }

  // lightbox 只保存“展示控制态”，真实资产数据仍来自 query 缓存。
  const lightbox = reactive<LightboxState>({
    isOpen: false,
    isClosing: false,
    inputType: 'mouse',
    mode: 'single',
    isImmersive: false,
    chromeVisible: true,
    showFilmstrip: showFilmstripSetting as unknown as boolean,
    zoom: 1.0,
    fitMode: 'contain',
    rotationDegrees: 0,
    compare: createLightboxCompareState(),
  })

  // 最近一次输入用于图库级触摸交互提示；灯箱的 inputType 只记录打开入口，不作为全局模式。
  const recentInputType = ref<GalleryInputType>('mouse')
  const isTouchMode = computed(() => isGalleryTouchInput(recentInputType.value))

  // detailsPanel 只保存右侧详情的焦点身份，不复制资产/树节点数据。
  const detailsPanel = ref<DetailsPanelFocus>({ type: 'none' })

  const selectedCount = computed(() => selection.selectedIds.size)
  const hasSelection = computed(() => selectedCount.value > 0)
  const batchSummary = ref<BatchSelectionSummary | null>(null)
  const batchSummaryLoading = ref(false)
  const batchSummaryRequestVersion = ref(0)

  function setRecentInputType(inputType: GalleryInputType) {
    recentInputType.value = inputType
  }

  function patchAssetsReviewState(
    assetIds: number[],
    updates: Partial<Pick<Asset, 'rating' | 'reviewFlag'>>
  ) {
    if (assetIds.length === 0) {
      return
    }

    const assetIdSet = new Set(assetIds)

    // 审片操作是高频交互，这里只 patch 当前已加载页面，避免每次按键都整页重载。
    // 注意：这里只保证“已加载页”即时一致，其余页由后续查询刷新补齐。
    const nextPages = new Map(paginatedAssets.value)
    let hasCacheChange = false

    paginatedAssets.value.forEach((pageAssets, pageNum) => {
      let hasPageChange = false
      const nextPageAssets = pageAssets.map((asset) => {
        if (!assetIdSet.has(asset.id)) {
          return asset
        }

        hasPageChange = true
        return {
          ...asset,
          ...(updates.rating !== undefined ? { rating: updates.rating } : {}),
          ...(updates.reviewFlag !== undefined ? { reviewFlag: updates.reviewFlag } : {}),
        }
      })

      if (hasPageChange) {
        nextPages.set(pageNum, nextPageAssets)
        hasCacheChange = true
      }
    })

    if (hasCacheChange) {
      paginatedAssets.value = nextPages
      bumpPaginatedAssetsVersion()
    }

    // 同步原地更新轻量布局元数据中的评分/审片标记，只递增视觉版本号，不触发几何重排。
    let hasMetaChange = false
    for (const item of layoutMetaItems.value) {
      if (!assetIdSet.has(item.id)) {
        continue
      }
      if (updates.rating !== undefined && item.rating !== updates.rating) {
        item.rating = updates.rating
        hasMetaChange = true
      }
      if (updates.reviewFlag !== undefined && item.reviewFlag !== updates.reviewFlag) {
        item.reviewFlag = updates.reviewFlag
        hasMetaChange = true
      }
    }

    if (hasMetaChange) {
      bumpLayoutVisualVersion()
    }
  }

  function patchAssetDescription(assetId: number, description?: string) {
    const nextPages = new Map(paginatedAssets.value)
    let hasCacheChange = false

    paginatedAssets.value.forEach((pageAssets, pageNum) => {
      let hasPageChange = false
      const nextPageAssets = pageAssets.map((asset) => {
        if (asset.id !== assetId) {
          return asset
        }

        hasPageChange = true
        return {
          ...asset,
          description,
        }
      })

      if (hasPageChange) {
        nextPages.set(pageNum, nextPageAssets)
        hasCacheChange = true
      }
    })

    if (hasCacheChange) {
      paginatedAssets.value = nextPages
      bumpPaginatedAssetsVersion()
    }
  }

  function patchAssetsDescription(assetIds: number[], description?: string) {
    if (assetIds.length === 0) {
      return
    }

    const assetIdSet = new Set(assetIds)
    const nextPages = new Map(paginatedAssets.value)
    let hasCacheChange = false

    paginatedAssets.value.forEach((pageAssets, pageNum) => {
      let hasPageChange = false
      const nextPageAssets = pageAssets.map((asset) => {
        if (!assetIdSet.has(asset.id)) {
          return asset
        }

        hasPageChange = true
        return {
          ...asset,
          description,
        }
      })

      if (hasPageChange) {
        nextPages.set(pageNum, nextPageAssets)
        hasCacheChange = true
      }
    })

    if (hasCacheChange) {
      paginatedAssets.value = nextPages
      bumpPaginatedAssetsVersion()
    }
  }

  function beginBatchSummaryRefresh(): number {
    // 批量摘要跟随选择集变化很频繁；每次开始新请求都先清空旧摘要，
    // 避免用户在快速切换选择时看到过期的“公共评分/公共标签”。
    batchSummaryRequestVersion.value += 1
    batchSummaryLoading.value = true
    batchSummary.value = null
    return batchSummaryRequestVersion.value
  }

  function finishBatchSummaryRefresh(version: number) {
    if (batchSummaryRequestVersion.value === version) {
      batchSummaryLoading.value = false
    }
  }

  function isBatchSummaryRequestCurrent(version: number): boolean {
    return batchSummaryRequestVersion.value === version
  }

  function setBatchSummary(summary: BatchSelectionSummary | null) {
    batchSummary.value = summary
  }

  function resetBatchSummary() {
    batchSummaryRequestVersion.value += 1
    batchSummaryLoading.value = false
    batchSummary.value = null
  }

  function patchBatchSummaryReviewState(updates: Partial<Pick<Asset, 'rating' | 'reviewFlag'>>) {
    if (detailsPanel.value.type !== 'batch' || batchSummary.value === null) {
      return
    }

    // 批量评分/弃置成功后先同步摘要层，避免等异步重查期间右侧面板短暂回弹到旧状态。
    batchSummary.value = {
      ...batchSummary.value,
      ...(updates.rating !== undefined ? { rating: updates.rating } : {}),
      ...(updates.reviewFlag !== undefined
        ? { rejectedState: updates.reviewFlag === 'rejected' }
        : {}),
    }
  }

  function patchBatchSummaryDescription(description?: string) {
    if (detailsPanel.value.type !== 'batch' || batchSummary.value === null) {
      return
    }

    batchSummary.value = {
      ...batchSummary.value,
      description: description ?? '',
    }
  }

  function selectAsset(id: number, selected: boolean, multi = false) {
    // 单选默认清空旧选中；多选由调用方显式传 multi=true。
    if (!multi) {
      selection.selectedIds.clear()
    }

    if (selected) {
      selection.selectedIds.add(id)
    } else {
      selection.selectedIds.delete(id)
    }
  }

  function enterMultiSelectMode() {
    selection.mode = 'multi-select'
  }

  function exitMultiSelectMode() {
    selection.mode = 'browse'
    selection.selectedIds.clear()
    selection.anchorIndex = undefined
    clearActiveAsset()
    clearDetailsFocus()
  }

  function clearSelection() {
    selection.selectedIds.clear()
    selection.anchorIndex = undefined
  }

  function replaceSelection(ids: number[]) {
    selection.selectedIds.clear()
    ids.forEach((id) => selection.selectedIds.add(id))
  }

  function setSelectionAnchor(index?: number) {
    selection.anchorIndex = index
  }

  function setSelectionActive(index?: number) {
    selection.activeIndex = index
  }

  function setActiveAsset(assetId: number, index?: number) {
    // 始终同时更新 identity 与 position，降低调用方维护一致性的负担。
    selection.activeAssetId = assetId
    selection.activeIndex = index
  }

  function setActiveAssetId(assetId?: number) {
    selection.activeAssetId = assetId
  }

  function clearActiveAsset() {
    selection.activeAssetId = undefined
    selection.activeIndex = undefined
  }

  function resetComparePaneState(pane: LightboxComparePaneState) {
    pane.assetId = undefined
    pane.index = undefined
    pane.zoom = 1.0
    pane.fitMode = 'contain'
    pane.rotationDegrees = 0
  }

  function resetLightboxCompareState() {
    lightbox.mode = 'single'
    lightbox.compare.activeSide = 'right'
    resetComparePaneState(lightbox.compare.left)
    resetComparePaneState(lightbox.compare.right)
  }

  function resetLightboxView() {
    // 只重置展示控制态，不改变 open/close 状态。
    lightbox.zoom = 1.0
    lightbox.fitMode = 'contain'
    lightbox.rotationDegrees = 0
  }

  function openLightbox(inputType: GalleryInputType = 'mouse') {
    resetLightboxView()
    resetLightboxCompareState()
    lightbox.inputType = inputType
    lightbox.isClosing = false
    lightbox.chromeVisible = true
    lightbox.isOpen = true
  }

  function setLightboxClosing(closing: boolean) {
    lightbox.isClosing = closing
  }

  function closeLightbox() {
    lightbox.isOpen = false
    lightbox.isClosing = false
    lightbox.isImmersive = false
    lightbox.chromeVisible = true
    lightbox.inputType = 'mouse'
    resetLightboxView()
    resetLightboxCompareState()
  }

  function enterLightboxCompare(options: {
    leftAssetId: number
    leftIndex: number
    rightAssetId: number
    rightIndex: number
    activeSide?: LightboxCompareSide
  }) {
    lightbox.mode = 'compare'
    lightbox.compare.activeSide = options.activeSide ?? 'right'
    lightbox.compare.left.assetId = options.leftAssetId
    lightbox.compare.left.index = options.leftIndex
    lightbox.compare.left.zoom = 1.0
    lightbox.compare.left.fitMode = 'contain'
    lightbox.compare.left.rotationDegrees = 0
    lightbox.compare.right.assetId = options.rightAssetId
    lightbox.compare.right.index = options.rightIndex
    lightbox.compare.right.zoom = 1.0
    lightbox.compare.right.fitMode = 'contain'
    lightbox.compare.right.rotationDegrees = 0
  }

  function exitLightboxCompare() {
    resetLightboxCompareState()
    resetLightboxView()
  }

  function setLightboxCompareActiveSide(side: LightboxCompareSide) {
    lightbox.compare.activeSide = side
  }

  function setLightboxComparePaneAsset(
    side: LightboxCompareSide,
    assetId: number,
    index: number,
    options: { resetView?: boolean } = {}
  ) {
    const pane = lightbox.compare[side]
    pane.assetId = assetId
    pane.index = index
    if (options.resetView !== false) {
      pane.zoom = 1.0
      pane.fitMode = 'contain'
      pane.rotationDegrees = 0
    } else {
      pane.rotationDegrees = 0
    }
  }

  function setLightboxComparePaneIndex(side: LightboxCompareSide, index?: number) {
    lightbox.compare[side].index = index
  }

  function swapLightboxComparePanes() {
    // 一次性替换 compare 引用，避免两次 Object.assign 中间产生 B/B 瞬态触发会话误释放 L2 纹理。
    lightbox.compare = createLightboxCompareState({
      activeSide: lightbox.compare.activeSide,
      left: { ...lightbox.compare.right },
      right: { ...lightbox.compare.left },
    })
  }

  function setLightboxCompareSyncViewport(sync: boolean) {
    lightbox.compare.syncViewport = sync
  }

  function setLightboxComparePaneFitMode(
    side: LightboxCompareSide,
    mode: LightboxComparePaneState['fitMode']
  ) {
    lightbox.compare[side].fitMode = mode
  }

  function setLightboxComparePaneZoom(side: LightboxCompareSide, zoom: number) {
    lightbox.compare[side].zoom = Math.max(LIGHTBOX_MIN_ZOOM, Math.min(LIGHTBOX_MAX_ZOOM, zoom))
  }

  function rotateLightboxComparePane(side: LightboxCompareSide, deltaDegrees: number) {
    const pane = lightbox.compare[side]
    pane.rotationDegrees = normalizeLightboxRotation(pane.rotationDegrees + deltaDegrees)
  }

  function goToLightboxIndex(index: number) {
    if (lightbox.isOpen) {
      // 统一做边界裁剪，防止调用方传入越界索引。
      const validIndex = Math.max(0, Math.min(index, totalCount.value - 1))
      selection.activeIndex = validIndex
    }
  }

  function goToPreviousLightbox() {
    const currentIndex = selection.activeIndex ?? 0
    if (lightbox.isOpen && currentIndex > 0) {
      selection.activeIndex = currentIndex - 1
    }
  }

  function goToNextLightbox() {
    const currentIndex = selection.activeIndex ?? 0
    if (lightbox.isOpen && currentIndex < totalCount.value - 1) {
      selection.activeIndex = currentIndex + 1
    }
  }

  function setLightboxImmersive(immersive: boolean) {
    lightbox.isImmersive = immersive
  }

  function setLightboxChromeVisible(visible: boolean) {
    lightbox.chromeVisible = visible
  }

  function toggleLightboxImmersive() {
    const immersive = !lightbox.isImmersive
    setLightboxImmersive(immersive)
    // Store 层的切换入口也保持沉浸模式与 chrome 的状态语义一致。
    setLightboxChromeVisible(!immersive)
  }

  function toggleLightboxFilmstrip() {
    lightbox.showFilmstrip = !lightbox.showFilmstrip
  }

  function setLightboxZoom(zoom: number) {
    lightbox.zoom = Math.max(LIGHTBOX_MIN_ZOOM, Math.min(LIGHTBOX_MAX_ZOOM, zoom))
  }

  function setLightboxFitMode(mode: LightboxState['fitMode']) {
    lightbox.fitMode = mode
  }

  function normalizeLightboxRotation(degrees: number) {
    return ((degrees % 360) + 360) % 360
  }

  function rotateLightboxView(deltaDegrees: number) {
    lightbox.rotationDegrees = normalizeLightboxRotation(lightbox.rotationDegrees + deltaDegrees)
  }

  function setDetailsFocus(focus: DetailsPanelFocus) {
    detailsPanel.value = focus
  }

  function clearDetailsFocus() {
    detailsPanel.value = { type: 'none' }
  }

  function resetInteractionState() {
    const defaults = createDefaultGallerySettings()

    // 只重置交互域。query/navigation 的 reset 由主入口统一调度。
    selection.mode = 'browse'
    selection.selectedIds.clear()
    selection.anchorIndex = undefined
    selection.activeIndex = undefined
    selection.activeAssetId = undefined

    recentInputType.value = 'mouse'

    lightbox.isOpen = false
    lightbox.isClosing = false
    lightbox.isImmersive = false
    lightbox.chromeVisible = true
    lightbox.inputType = 'mouse'
    settings.value.lightbox = { ...defaults.lightbox }
    resetLightboxView()
    resetLightboxCompareState()

    resetBatchSummary()
    clearDetailsFocus()
  }

  return {
    selection,
    lightbox,
    recentInputType,
    isTouchMode,
    detailsPanel,
    selectedCount,
    hasSelection,
    setRecentInputType,
    batchSummary,
    batchSummaryLoading,
    batchSummaryRequestVersion,
    patchAssetsReviewState,
    patchAssetDescription,
    patchAssetsDescription,
    patchBatchSummaryReviewState,
    patchBatchSummaryDescription,
    beginBatchSummaryRefresh,
    finishBatchSummaryRefresh,
    isBatchSummaryRequestCurrent,
    setBatchSummary,
    resetBatchSummary,
    selectAsset,
    enterMultiSelectMode,
    exitMultiSelectMode,
    clearSelection,
    replaceSelection,
    setSelectionAnchor,
    setSelectionActive,
    setActiveAsset,
    setActiveAssetId,
    clearActiveAsset,
    resetLightboxView,
    resetLightboxCompareState,
    openLightbox,
    setLightboxClosing,
    closeLightbox,
    enterLightboxCompare,
    exitLightboxCompare,
    setLightboxCompareActiveSide,
    setLightboxComparePaneAsset,
    setLightboxComparePaneIndex,
    swapLightboxComparePanes,
    setLightboxCompareSyncViewport,
    setLightboxComparePaneFitMode,
    setLightboxComparePaneZoom,
    rotateLightboxComparePane,
    goToLightboxIndex,
    goToPreviousLightbox,
    goToNextLightbox,
    setLightboxImmersive,
    setLightboxChromeVisible,
    toggleLightboxImmersive,
    toggleLightboxFilmstrip,
    setLightboxZoom,
    setLightboxFitMode,
    rotateLightboxView,
    setDetailsFocus,
    clearDetailsFocus,
    resetInteractionState,
  }
}
