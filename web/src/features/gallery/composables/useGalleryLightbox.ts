import { computed } from 'vue'
import { useGalleryData } from './useGalleryData'
import { useGallerySelection } from './useGallerySelection'
import { isGalleryLightboxOverlay, useGalleryOverlayHistory } from './useGalleryOverlayHistory'
import { useGalleryStore } from '../store'
import type { GalleryInputType } from '../input'
import type { Asset, LightboxCompareSide } from '../types'

export function isComparableAsset(asset: Pick<Asset, 'type'> | null | undefined): boolean {
  return asset != null && (asset.type === 'photo' || asset.type === 'live_photo')
}

// 协调暗房的 Store 状态与 URL 历史，保证打开、切图、双图对比和关闭由同一条状态链驱动。
export function useGalleryLightbox() {
  const store = useGalleryStore()
  const galleryData = useGalleryData()
  const gallerySelection = useGallerySelection()
  const overlayHistory = useGalleryOverlayHistory()

  const isCompareMode = computed(() => store.lightbox.mode === 'compare')

  function hasCompleteLayoutMeta(): boolean {
    return store.totalCount > 0 && store.layoutMetaItems.length === store.totalCount
  }

  function findLoadedAssetById(assetId?: number): Asset | null {
    if (assetId === undefined) return null
    for (const assets of store.paginatedAssets.values()) {
      const found = assets.find((item) => item.id === assetId)
      if (found) return found
    }
    return null
  }

  function findIndexByAssetId(assetId?: number): number | undefined {
    if (assetId === undefined) return undefined

    if (hasCompleteLayoutMeta()) {
      const idx = store.layoutMetaItems.findIndex((item) => item.id === assetId)
      return idx >= 0 ? idx : undefined
    }

    const perPage = Math.max(store.perPage, 1)
    for (const [page, assets] of store.paginatedAssets.entries()) {
      const offset = assets.findIndex((item) => item.id === assetId)
      if (offset >= 0) {
        return (page - 1) * perPage + offset
      }
    }

    return undefined
  }

  function getComparePaneAsset(side: LightboxCompareSide): Asset | null {
    const pane = store.lightbox.compare[side]
    if (pane.assetId === undefined) return null

    if (pane.index !== undefined) {
      const byIndex = store.getAssetAt(pane.index)
      if (byIndex && byIndex.id === pane.assetId) {
        return byIndex
      }
    }

    return findLoadedAssetById(pane.assetId)
  }

  async function loadAssetAtIndex(index: number): Promise<Asset | null> {
    if (index < 0 || index >= store.totalCount) return null
    const existing = store.getAssetAt(index)
    if (existing) return existing
    await galleryData.ensureIndexesLoaded([index])
    return store.getAssetAt(index)
  }

  // 在当前查询列表中沿指定方向查找下一张可对比图片（跳过视频和排除项）。
  async function findComparableIndex(
    fromIndex: number,
    direction: 1 | -1,
    excludeAssetId?: number
  ): Promise<number | undefined> {
    const total = store.totalCount
    if (total <= 0) return undefined

    if (hasCompleteLayoutMeta()) {
      const items = store.layoutMetaItems
      for (let i = fromIndex + direction; i >= 0 && i < total; i += direction) {
        const meta = items[i]
        if (!meta) continue
        if (isComparableAsset(meta) && meta.id !== excludeAssetId) {
          await galleryData.ensureIndexesLoaded([i])
          const loaded = store.getAssetAt(i)
          if (loaded && isComparableAsset(loaded) && loaded.id !== excludeAssetId) {
            return i
          }
        }
      }
      return undefined
    }

    const perPage = Math.max(store.perPage, 1)
    for (let i = fromIndex + direction; i >= 0 && i < total; i += direction) {
      const page = Math.floor(i / perPage) + 1
      if (!store.isPageLoaded(page)) {
        await galleryData.loadPage(page)
      }
      const asset = store.getAssetAt(i)
      if (asset && isComparableAsset(asset) && asset.id !== excludeAssetId) {
        return i
      }
    }
    return undefined
  }

  function hasComparableNeighbor(
    fromIndex: number | undefined,
    direction: 1 | -1,
    excludeAssetId?: number
  ): boolean {
    const total = store.totalCount
    if (fromIndex === undefined || total <= 1) return false

    if (hasCompleteLayoutMeta()) {
      const items = store.layoutMetaItems
      for (let i = fromIndex + direction; i >= 0 && i < total; i += direction) {
        const meta = items[i]
        if (meta && isComparableAsset(meta) && meta.id !== excludeAssetId) {
          return true
        }
      }
      return false
    }

    const perPage = Math.max(store.perPage, 1)
    for (let i = fromIndex + direction; i >= 0 && i < total; i += direction) {
      const page = Math.floor(i / perPage) + 1
      if (!store.isPageLoaded(page)) {
        return true
      }
      const asset = store.getAssetAt(i)
      if (asset && isComparableAsset(asset) && asset.id !== excludeAssetId) {
        return true
      }
    }
    return false
  }

  function countComparableKnownAssets(): number | null {
    if (!hasCompleteLayoutMeta()) return null
    let count = 0
    for (const item of store.layoutMetaItems) {
      if (isComparableAsset(item)) {
        count += 1
        if (count >= 2) return count
      }
    }
    return count
  }

  const canEnterCompareInLightbox = computed(() => {
    if (store.isCompactWindow || store.totalCount < 2) return false
    if (isCompareMode.value) return true

    const activeIndex = store.selection.activeIndex
    const current = activeIndex !== undefined ? store.getAssetAt(activeIndex) : null
    if (!isComparableAsset(current)) return false

    const knownComparable = countComparableKnownAssets()
    if (knownComparable !== null) {
      return knownComparable >= 2
    }

    return (
      hasComparableNeighbor(activeIndex, 1, current?.id) ||
      hasComparableNeighbor(activeIndex, -1, current?.id)
    )
  })

  function getOtherCompareSide(side: LightboxCompareSide): LightboxCompareSide {
    return side === 'left' ? 'right' : 'left'
  }

  // 检查当前主图库选区是否满足进入双图对比的条件（仅桌面宽屏）。
  const canOpenCompareFromSelection = computed(() => {
    if (store.isCompactWindow || store.totalCount < 2 || store.selection.selectedIds.size === 0) {
      return false
    }

    const knownComparable = countComparableKnownAssets()
    if (knownComparable !== null && knownComparable < 2) {
      return false
    }

    const selectedIds = store.selection.selectedIds
    if (hasCompleteLayoutMeta()) {
      for (const item of store.layoutMetaItems) {
        if (selectedIds.has(item.id) && isComparableAsset(item)) {
          return true
        }
      }
      return false
    }

    for (const id of selectedIds) {
      const loaded = findLoadedAssetById(id)
      if (!loaded || isComparableAsset(loaded)) {
        return true
      }
    }
    return false
  })

  async function syncLightboxSelection(index: number) {
    // 宽屏多选保留用户建立的集合，暗房导航只改变当前浏览位置；窄屏暗房一律单选，当前显示的那张就是操作对象。
    if (!store.isCompactWindow && store.selectedCount > 1) {
      return gallerySelection.activateIndex(index, { syncDetails: store.selectedCount > 1 })
    }

    return gallerySelection.selectOnlyIndex(index)
  }

  // 对比模式下，当前焦点槽位独占单选与详情焦点，让快捷键/审片/右侧详情栏天然精准作用在焦点图上；
  // 路由历史由 GalleryViewer 监听 activeAssetId 统一 replace，避免重复写入。
  async function syncCompareActiveSelection(side: LightboxCompareSide) {
    store.setLightboxCompareActiveSide(side)
    const pane = store.lightbox.compare[side]
    if (pane.index === undefined) return undefined

    return gallerySelection.selectOnlyIndex(pane.index)
  }

  // 先同步选中资产，再同时打开暗房并写入可返回的历史层。
  async function openLightbox(index: number, inputType: GalleryInputType = 'mouse') {
    const asset = await syncLightboxSelection(index)
    if (!asset) {
      return
    }

    store.openLightbox(inputType)
    try {
      // 历史写入失败时回滚 Store，避免出现看得见暗房但无法正常返回的半状态。
      await overlayHistory.openLightbox(asset.id)
    } catch (error) {
      console.error('[gallery:lightbox] Failed to record lightbox history entry:', error)
      store.closeLightbox()
    }
  }

  // 从主图库当前选区直接打开双图对比暗房：选中 ≥2 张可对比图取前两张，仅 1 张时自动拉取相邻图配对。
  async function openCompareFromSelection(inputType: GalleryInputType = 'mouse'): Promise<boolean> {
    if (store.isCompactWindow || store.totalCount < 2 || store.selection.selectedIds.size === 0) {
      return false
    }

    const selectedIds = store.selection.selectedIds
    const picked: Array<{ index: number; asset: Asset }> = []

    if (hasCompleteLayoutMeta()) {
      for (let i = 0; i < store.layoutMetaItems.length && picked.length < 2; i += 1) {
        const meta = store.layoutMetaItems[i]!
        if (!selectedIds.has(meta.id) || !isComparableAsset(meta)) continue
        const asset = await loadAssetAtIndex(i)
        if (asset && isComparableAsset(asset)) {
          picked.push({ index: i, asset })
        }
      }
    } else {
      const perPage = Math.max(store.perPage, 1)
      const sortedPages = [...store.paginatedAssets.keys()].sort((a, b) => a - b)
      for (const page of sortedPages) {
        if (picked.length >= 2) break
        const assets = store.paginatedAssets.get(page) ?? []
        for (let offset = 0; offset < assets.length && picked.length < 2; offset += 1) {
          const asset = assets[offset]!
          if (selectedIds.has(asset.id) && isComparableAsset(asset)) {
            picked.push({ index: (page - 1) * perPage + offset, asset })
          }
        }
      }
    }

    if (picked.length === 0) {
      return false
    }

    const left = picked[0]!
    let right = picked[1]

    if (!right) {
      const nextIdx =
        (await findComparableIndex(left.index, 1, left.asset.id)) ??
        (await findComparableIndex(left.index, -1, left.asset.id))
      if (nextIdx === undefined) {
        return false
      }
      const nextAsset = await loadAssetAtIndex(nextIdx)
      if (!nextAsset || !isComparableAsset(nextAsset)) {
        return false
      }
      right = { index: nextIdx, asset: nextAsset }
    }

    if (store.isCompactWindow) {
      return false
    }

    const activeAsset = await gallerySelection.selectOnlyIndex(right.index)
    if (!activeAsset) {
      return false
    }

    store.openLightbox(inputType)
    store.enterLightboxCompare({
      leftAssetId: left.asset.id,
      leftIndex: left.index,
      rightAssetId: right.asset.id,
      rightIndex: right.index,
      activeSide: 'right',
    })

    try {
      await overlayHistory.openLightbox(activeAsset.id)
    } catch (error) {
      console.error('[gallery:lightbox] Failed to record lightbox compare history entry:', error)
      store.closeLightbox()
      return false
    }

    return true
  }

  async function enterCompareMode(): Promise<boolean> {
    if (store.isCompactWindow || !store.lightbox.isOpen || isCompareMode.value) {
      return false
    }

    const leftIndex = store.selection.activeIndex
    if (leftIndex === undefined) return false

    const leftAsset = await loadAssetAtIndex(leftIndex)
    if (!leftAsset || !isComparableAsset(leftAsset)) {
      return false
    }

    const rightIndex =
      (await findComparableIndex(leftIndex, 1, leftAsset.id)) ??
      (await findComparableIndex(leftIndex, -1, leftAsset.id))
    if (rightIndex === undefined) {
      return false
    }

    const rightAsset = await loadAssetAtIndex(rightIndex)
    if (!rightAsset || !isComparableAsset(rightAsset)) {
      return false
    }

    if (store.isCompactWindow || !store.lightbox.isOpen || isCompareMode.value) {
      return false
    }

    store.enterLightboxCompare({
      leftAssetId: leftAsset.id,
      leftIndex,
      rightAssetId: rightAsset.id,
      rightIndex,
      activeSide: 'right',
    })
    await syncCompareActiveSelection('right')
    return true
  }

  async function exitCompareMode() {
    if (!isCompareMode.value) return

    const activeSide = store.lightbox.compare.activeSide
    const activeIndex = store.lightbox.compare[activeSide].index ?? store.selection.activeIndex
    store.exitLightboxCompare()

    if (activeIndex !== undefined && activeIndex >= 0 && activeIndex < store.totalCount) {
      await gallerySelection.selectOnlyIndex(activeIndex)
    }
  }

  async function toggleCompareMode() {
    if (isCompareMode.value) {
      await exitCompareMode()
      return
    }

    await enterCompareMode()
  }

  async function setCompareActiveSide(side: LightboxCompareSide) {
    if (!isCompareMode.value) return
    await syncCompareActiveSelection(side)
  }

  async function toggleCompareActiveSide() {
    if (!isCompareMode.value) return
    const nextSide: LightboxCompareSide =
      store.lightbox.compare.activeSide === 'left' ? 'right' : 'left'
    await syncCompareActiveSelection(nextSide)
  }

  async function swapComparePanes() {
    if (!isCompareMode.value) return
    store.swapLightboxComparePanes()
    await syncCompareActiveSelection(store.lightbox.compare.activeSide)
  }

  function toggleCompareSyncViewport() {
    if (!isCompareMode.value) return
    store.setLightboxCompareSyncViewport(!store.lightbox.compare.syncViewport)
  }

  // 对等双槽换图：
  // - 点击底片栏（swapIfInOtherSlot=false）若命中另一侧已显示的图，仅切换焦点到另一侧，画面不跳动；
  // - 拖拽放到指定槽位（swapIfInOtherSlot=true）若命中另一侧，交换左右两侧并激活目标槽位。
  async function setCompareSlotIndex(
    side: LightboxCompareSide,
    index: number,
    options: { swapIfInOtherSlot?: boolean; preserveZoom?: boolean } = {}
  ): Promise<boolean> {
    if (!isCompareMode.value) return false
    const asset = await loadAssetAtIndex(index)
    if (!asset || !isComparableAsset(asset)) return false

    const targetPane = store.lightbox.compare[side]
    const otherSide = getOtherCompareSide(side)
    const otherPane = store.lightbox.compare[otherSide]

    if (asset.id === targetPane.assetId) {
      store.setLightboxComparePaneIndex(side, index)
      await syncCompareActiveSelection(side)
      return true
    }

    if (asset.id === otherPane.assetId) {
      store.setLightboxComparePaneIndex(otherSide, index)
      if (options.swapIfInOtherSlot) {
        store.swapLightboxComparePanes()
        await syncCompareActiveSelection(side)
      } else {
        await syncCompareActiveSelection(otherSide)
      }
      return true
    }

    const shouldPreserveZoom =
      options.preserveZoom ??
      (store.lightbox.compare.syncViewport && otherPane.fitMode === 'actual')
    store.setLightboxComparePaneAsset(side, asset.id, index, {
      resetView: !shouldPreserveZoom,
    })
    await syncCompareActiveSelection(side)
    return true
  }

  async function setCompareSlotAssetId(
    side: LightboxCompareSide,
    assetId: number,
    options: { swapIfInOtherSlot?: boolean; preserveZoom?: boolean } = {}
  ): Promise<boolean> {
    if (!isCompareMode.value) return false
    const index = findIndexByAssetId(assetId)
    if (index === undefined) return false
    return setCompareSlotIndex(side, index, options)
  }

  // 沿指定方向切换当前激活槽位的下一张可对比图（跳过视频与另一侧已显示的图）。
  async function stepCompareActiveSlot(direction: -1 | 1): Promise<boolean> {
    if (!isCompareMode.value) return false
    const activeSide = store.lightbox.compare.activeSide
    const otherSide = getOtherCompareSide(activeSide)
    const activeIndex = store.lightbox.compare[activeSide].index
    if (activeIndex === undefined) return false

    const targetIndex = await findComparableIndex(
      activeIndex,
      direction,
      store.lightbox.compare[otherSide].assetId
    )
    if (targetIndex === undefined) return false

    return setCompareSlotIndex(activeSide, targetIndex)
  }

  // 查询刷新、删除或筛选变更后校准双图槽位；若某张资产已离开当前结果集则自动补位或平滑退回单图。
  async function reconcileCompareState() {
    if (!store.lightbox.isOpen || !isCompareMode.value) return

    if (store.totalCount < 2) {
      await exitCompareMode()
      return
    }

    const leftPane = store.lightbox.compare.left
    const rightPane = store.lightbox.compare.right
    const prevLeftIndex = leftPane.index ?? 0
    const prevRightIndex = rightPane.index ?? 0

    let nextLeftIndex = findIndexByAssetId(leftPane.assetId)
    let nextRightIndex = findIndexByAssetId(rightPane.assetId)

    if (nextLeftIndex !== undefined) {
      const leftAsset = await loadAssetAtIndex(nextLeftIndex)
      if (leftAsset && isComparableAsset(leftAsset)) {
        store.setLightboxComparePaneIndex('left', nextLeftIndex)
      } else {
        nextLeftIndex = undefined
      }
    }

    if (nextRightIndex !== undefined) {
      const rightAsset = await loadAssetAtIndex(nextRightIndex)
      if (rightAsset && isComparableAsset(rightAsset)) {
        store.setLightboxComparePaneIndex('right', nextRightIndex)
      } else {
        nextRightIndex = undefined
      }
    }

    if (nextLeftIndex === undefined && nextRightIndex === undefined) {
      const firstIndex = await findComparableIndex(-1, 1)
      const firstAsset = firstIndex !== undefined ? await loadAssetAtIndex(firstIndex) : null
      const secondIndex =
        firstIndex !== undefined && firstAsset
          ? await findComparableIndex(firstIndex, 1, firstAsset.id)
          : undefined
      const secondAsset = secondIndex !== undefined ? await loadAssetAtIndex(secondIndex) : null

      if (firstIndex === undefined || !firstAsset || secondIndex === undefined || !secondAsset) {
        await exitCompareMode()
        return
      }

      store.setLightboxComparePaneAsset('left', firstAsset.id, firstIndex, { resetView: true })
      store.setLightboxComparePaneAsset('right', secondAsset.id, secondIndex, { resetView: true })
      await syncCompareActiveSelection(store.lightbox.compare.activeSide)
      return
    }

    const replaceMissingSide = async (
      missingSide: LightboxCompareSide,
      survivingSide: LightboxCompareSide,
      prevMissingIndex: number,
      survivingIndex: number
    ) => {
      const survivingId = store.lightbox.compare[survivingSide].assetId
      const anchor = Math.min(Math.max(prevMissingIndex - 1, -1), store.totalCount - 1)
      const replacementIndex =
        (await findComparableIndex(anchor, 1, survivingId)) ??
        (await findComparableIndex(Math.min(prevMissingIndex, store.totalCount), -1, survivingId))
      const replacementAsset =
        replacementIndex !== undefined ? await loadAssetAtIndex(replacementIndex) : null

      if (replacementIndex === undefined || !replacementAsset) {
        store.exitLightboxCompare()
        await gallerySelection.selectOnlyIndex(survivingIndex)
        return
      }

      store.setLightboxComparePaneAsset(missingSide, replacementAsset.id, replacementIndex, {
        resetView: true,
      })
      await syncCompareActiveSelection(store.lightbox.compare.activeSide)
    }

    if (nextLeftIndex === undefined && nextRightIndex !== undefined) {
      await replaceMissingSide('left', 'right', prevLeftIndex, nextRightIndex)
      return
    }

    if (nextRightIndex === undefined && nextLeftIndex !== undefined) {
      await replaceMissingSide('right', 'left', prevRightIndex, nextLeftIndex)
      return
    }

    // 两张图都还在，保持 activeIndex 与当前焦点侧最新索引对齐。
    const activeSide = store.lightbox.compare.activeSide
    const activePane = store.lightbox.compare[activeSide]
    if (
      activePane.index !== undefined &&
      (store.selection.activeIndex !== activePane.index ||
        store.selection.activeAssetId !== activePane.assetId)
    ) {
      await syncCompareActiveSelection(activeSide)
    }
  }

  function setImmersive(immersive: boolean) {
    store.setLightboxImmersive(immersive)
    // 沉浸模式默认进入纯图片状态，退出时恢复工作区 chrome；底片栏偏好保持不变。
    store.setLightboxChromeVisible(!immersive)
  }

  function toggleImmersive() {
    setImmersive(!store.lightbox.isImmersive)
  }

  function toggleFilmstrip() {
    store.toggleLightboxFilmstrip()
  }

  function showFitMode() {
    if (isCompareMode.value) {
      const side = store.lightbox.compare.activeSide
      if (store.lightbox.compare.syncViewport) {
        store.setLightboxComparePaneFitMode('left', 'contain')
        store.setLightboxComparePaneFitMode('right', 'contain')
      } else {
        store.setLightboxComparePaneFitMode(side, 'contain')
      }
      return
    }

    store.setLightboxFitMode('contain')
  }

  function showActualSize() {
    if (isCompareMode.value) {
      const side = store.lightbox.compare.activeSide
      if (store.lightbox.compare.syncViewport) {
        store.setLightboxComparePaneFitMode('left', 'actual')
        store.setLightboxComparePaneZoom('left', 1)
        store.setLightboxComparePaneFitMode('right', 'actual')
        store.setLightboxComparePaneZoom('right', 1)
      } else {
        store.setLightboxComparePaneFitMode(side, 'actual')
        store.setLightboxComparePaneZoom(side, 1)
      }
      return
    }

    store.setLightboxFitMode('actual')
    store.setLightboxZoom(1)
  }

  function setActualZoom(zoom: number) {
    if (isCompareMode.value) {
      const side = store.lightbox.compare.activeSide
      store.setLightboxComparePaneFitMode(side, 'actual')
      store.setLightboxComparePaneZoom(side, zoom)
      return
    }

    store.setLightboxFitMode('actual')
    store.setLightboxZoom(zoom)
  }

  function rotateView(deltaDegrees: number) {
    if (isCompareMode.value) {
      store.rotateLightboxComparePane(store.lightbox.compare.activeSide, deltaDegrees)
      return
    }

    store.rotateLightboxView(deltaDegrees)
  }

  function toggleFitActual() {
    if (isCompareMode.value) {
      const activePane = store.lightbox.compare[store.lightbox.compare.activeSide]
      if (activePane.fitMode === 'contain') {
        showActualSize()
      } else {
        showFitMode()
      }
      return
    }

    if (store.lightbox.fitMode === 'contain') {
      showActualSize()
      return
    }

    showFitMode()
  }

  function goToPrevious() {
    if (isCompareMode.value) {
      void stepCompareActiveSlot(-1)
      return
    }

    const currentIndex = store.selection.activeIndex
    if (currentIndex === undefined || currentIndex <= 0) {
      return
    }

    void syncLightboxSelection(currentIndex - 1)
  }

  function goToNext() {
    if (isCompareMode.value) {
      void stepCompareActiveSlot(1)
      return
    }

    const currentIndex = store.selection.activeIndex
    if (currentIndex === undefined || currentIndex >= store.totalCount - 1) {
      return
    }

    void syncLightboxSelection(currentIndex + 1)
  }

  function goToIndex(index: number) {
    if (isCompareMode.value) {
      void setCompareSlotIndex(store.lightbox.compare.activeSide, index)
      return
    }

    void syncLightboxSelection(index)
  }

  // 有覆盖层历史时退出暗房；没有历史时保留 Store 兜底，兼容内部临时状态。
  function closeLightbox() {
    if (isGalleryLightboxOverlay(overlayHistory.snapshot.value.overlay)) {
      void overlayHistory.closeLightboxOverlay()
      return
    }

    store.closeLightbox()
  }

  return {
    isCompareMode,
    canEnterCompareInLightbox,
    canOpenCompareFromSelection,
    getComparePaneAsset,
    openLightbox,
    openCompareFromSelection,
    enterCompareMode,
    exitCompareMode,
    toggleCompareMode,
    setCompareActiveSide,
    toggleCompareActiveSide,
    swapComparePanes,
    toggleCompareSyncViewport,
    setCompareSlotIndex,
    setCompareSlotAssetId,
    stepCompareActiveSlot,
    reconcileCompareState,
    closeLightbox,
    setImmersive,
    toggleImmersive,
    toggleFilmstrip,
    showFitMode,
    showActualSize,
    setActualZoom,
    rotateView,
    toggleFitActual,
    goToPrevious,
    goToNext,
    goToIndex,
  }
}
