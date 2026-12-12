import { computed } from 'vue'
import { useGalleryData } from './useGalleryData'
import { useGalleryOverlayHistory } from './useGalleryOverlayHistory'
import { useGalleryStore } from '../store'
import type { Asset } from '../types'

// 选择入口和紧凑 Header 是不同组件实例；共享这段 pending 状态，避免快速点击退出时遗留 selection URL。
let selectionHistoryOpenPromise: Promise<void> | null = null

/**
 * Gallery选择管理 Composable
 * 负责资产的选择交互逻辑：单选、多选、范围选择等
 */
export function useGallerySelection() {
  const store = useGalleryStore()
  const galleryData = useGalleryData()
  const overlayHistory = useGalleryOverlayHistory()

  const selectedIds = computed(() => store.selection.selectedIds)
  const selectedCount = computed(() => store.selectedCount)
  const hasSelection = computed(() => store.hasSelection)
  const activeIndex = computed(() => store.selection.activeIndex)
  const activeAssetId = computed(() => store.selection.activeAssetId)
  const totalCount = computed(() => store.totalCount)
  const perPage = computed(() => store.perPage)

  function clearSelection() {
    store.clearSelection()
    store.clearDetailsFocus()
  }

  function normalizeIndex(index: number): number | undefined {
    if (totalCount.value <= 0) {
      return undefined
    }

    return Math.max(0, Math.min(index, totalCount.value - 1))
  }

  function findLoadedAssetById(id: number): Asset | undefined {
    for (const pageAssets of store.paginatedAssets.values()) {
      const asset = pageAssets.find((item) => item.id === id)
      if (asset) {
        return asset
      }
    }

    return undefined
  }

  function getLoadedAssetByIndex(index: number): Asset | undefined {
    const asset = store.getAssetAt(index)
    return asset ?? undefined
  }

  function getKnownAssetIdAt(index: number): number | undefined {
    return store.getLayoutMetaAt(index)?.id ?? getLoadedAssetByIndex(index)?.id
  }

  async function ensureRangeLoaded(startIndex: number, endIndex: number) {
    const startPage = Math.floor(startIndex / perPage.value) + 1
    const endPage = Math.floor(endIndex / perPage.value) + 1
    const loadPromises: Promise<void>[] = []

    for (let page = startPage; page <= endPage; page++) {
      if (!store.isPageLoaded(page)) {
        loadPromises.push(galleryData.loadPage(page))
      }
    }

    if (loadPromises.length > 0) {
      await Promise.all(loadPromises)
    }
  }

  async function getAssetByIndex(index: number): Promise<Asset | undefined> {
    const normalizedIndex = normalizeIndex(index)
    if (normalizedIndex === undefined) {
      return undefined
    }

    await ensureRangeLoaded(normalizedIndex, normalizedIndex)
    return getLoadedAssetByIndex(normalizedIndex)
  }

  function getPrimarySelectedAsset(preferredAsset?: Asset): Asset | undefined {
    if (preferredAsset && selectedIds.value.has(preferredAsset.id)) {
      return preferredAsset
    }

    const currentActiveAssetId = activeAssetId.value
    if (currentActiveAssetId !== undefined) {
      const activeAsset = findLoadedAssetById(currentActiveAssetId)
      if (activeAsset && selectedIds.value.has(activeAsset.id)) {
        return activeAsset
      }
    }

    for (const id of selectedIds.value) {
      const asset = findLoadedAssetById(id)
      if (asset) {
        return asset
      }
    }

    return undefined
  }

  function syncDetailsFocusFromSelection(preferredAsset?: Asset) {
    if (store.selectedCount > 1) {
      store.setDetailsFocus({ type: 'batch' })
      return
    }

    if (store.selectedCount === 1) {
      const asset = getPrimarySelectedAsset(preferredAsset)
      if (asset) {
        store.setDetailsFocus({ type: 'asset', assetId: asset.id })
        return
      }
    }

    store.clearDetailsFocus()
  }

  async function activateIndex(index: number, options: { syncDetails?: boolean } = {}) {
    const normalizedIndex = normalizeIndex(index)
    if (normalizedIndex === undefined) {
      return undefined
    }

    const asset = await getAssetByIndex(normalizedIndex)
    if (!asset) {
      return undefined
    }

    store.setActiveAsset(asset.id, normalizedIndex)
    if (options.syncDetails) {
      syncDetailsFocusFromSelection(asset)
    }

    return asset
  }

  async function selectOnlyIndex(index: number) {
    const normalizedIndex = normalizeIndex(index)
    if (normalizedIndex === undefined) {
      return undefined
    }

    const asset = await getAssetByIndex(normalizedIndex)
    if (!asset) {
      return undefined
    }

    store.replaceSelection([asset.id])
    store.setSelectionAnchor(normalizedIndex)
    store.setActiveAsset(asset.id, normalizedIndex)
    syncDetailsFocusFromSelection(asset)
    return asset
  }

  async function toggleIndex(index: number, preferredAsset?: Pick<Asset, 'id'>) {
    const normalizedIndex = normalizeIndex(index)
    if (normalizedIndex === undefined) {
      return undefined
    }

    const assetId = preferredAsset?.id ?? getKnownAssetIdAt(normalizedIndex)
    const resolvedAsset =
      assetId !== undefined
        ? getLoadedAssetByIndex(normalizedIndex)
        : await getAssetByIndex(normalizedIndex)
    const targetId = assetId ?? resolvedAsset?.id
    if (targetId === undefined) {
      return undefined
    }

    const wasSelected = selectedIds.value.has(targetId)
    store.selectAsset(targetId, !wasSelected, true)

    if (!wasSelected) {
      store.setSelectionAnchor(normalizedIndex)
    } else if (store.selectedCount === 0) {
      store.setSelectionAnchor(undefined)
    }

    store.setActiveAsset(targetId, normalizedIndex)
    if (store.selectedCount === 1 && !resolvedAsset) {
      const loaded = await getAssetByIndex(normalizedIndex)
      syncDetailsFocusFromSelection(loaded)
      return loaded
    }

    syncDetailsFocusFromSelection(resolvedAsset)
    return resolvedAsset
  }

  function enterMultiSelectMode(asset: Pick<Asset, 'id'>, index: number) {
    const normalizedIndex = normalizeIndex(index)
    if (normalizedIndex === undefined) {
      return undefined
    }

    store.enterMultiSelectMode()
    store.replaceSelection([asset.id])
    store.setSelectionAnchor(normalizedIndex)
    store.setActiveAsset(asset.id, normalizedIndex)
    syncDetailsFocusFromSelection(getLoadedAssetByIndex(normalizedIndex))
    selectionHistoryOpenPromise = overlayHistory
      .openSelectionMode()
      .then(async () => {
        // 用户可能在 push 完成前就点了退出；不要让延迟完成的导航把 selection 层重新留在地址栏。
        if (
          store.selection.mode !== 'multi-select' &&
          overlayHistory.snapshot.value.overlay === 'selection'
        ) {
          await overlayHistory.closeSelectionMode()
        }
      })
      .catch((error) => {
        console.error('[gallery] Failed to record selection history entry:', error)
        store.exitMultiSelectMode()
      })
    return asset
  }

  async function exitMultiSelectMode() {
    store.exitMultiSelectMode()
    if (selectionHistoryOpenPromise) {
      await selectionHistoryOpenPromise
      selectionHistoryOpenPromise = null
    }
    if (overlayHistory.snapshot.value.overlay === 'selection') {
      await overlayHistory.closeSelectionMode()
    }
  }

  async function rangeSelectToIndex(index: number) {
    const normalizedIndex = normalizeIndex(index)
    if (normalizedIndex === undefined) {
      return undefined
    }

    const anchorIndex = store.selection.anchorIndex
    if (anchorIndex === undefined || anchorIndex < 0 || anchorIndex >= totalCount.value) {
      return selectOnlyIndex(normalizedIndex)
    }

    const startIndex = Math.min(anchorIndex, normalizedIndex)
    const endIndex = Math.max(anchorIndex, normalizedIndex)

    // 画布模式已有全量轻量索引时直接收集 ID，避免为 Shift 连选额外拉取整页资产。
    const hasCompleteLayoutMeta =
      store.totalCount > 0 && store.layoutMetaItems.length === store.totalCount
    if (!hasCompleteLayoutMeta) {
      await ensureRangeLoaded(startIndex, endIndex)
    }

    const selectedRangeIds: number[] = []
    for (let currentIndex = startIndex; currentIndex <= endIndex; currentIndex++) {
      const assetId = getKnownAssetIdAt(currentIndex)
      if (assetId !== undefined) {
        selectedRangeIds.push(assetId)
      }
    }

    if (selectedRangeIds.length === 0) {
      return undefined
    }

    const targetAssetId = getKnownAssetIdAt(normalizedIndex)
    const targetAsset = getLoadedAssetByIndex(normalizedIndex)
    store.replaceSelection(selectedRangeIds)
    if (targetAssetId !== undefined) {
      store.setActiveAsset(targetAssetId, normalizedIndex)
    } else {
      store.setSelectionActive(normalizedIndex)
    }
    syncDetailsFocusFromSelection(targetAsset)
    return targetAsset
  }

  async function applyCurrentQuerySelection(queryIds: number[], selectedIds: number[]) {
    if (selectedIds.length === 0) {
      clearSelection()
      store.clearActiveAsset()
      return
    }

    store.replaceSelection(selectedIds)

    const selectedIdSet = new Set(selectedIds)
    const currentActiveAssetId = store.selection.activeAssetId
    const activeIndex =
      currentActiveAssetId === undefined
        ? -1
        : queryIds.findIndex((id) => id === currentActiveAssetId && selectedIdSet.has(id))
    const targetIndex =
      activeIndex >= 0 ? activeIndex : queryIds.findIndex((id) => selectedIdSet.has(id))

    if (targetIndex < 0) {
      clearSelection()
      store.clearActiveAsset()
      return
    }

    const targetAssetId = queryIds[targetIndex]!

    store.setSelectionAnchor(targetIndex)
    store.setActiveAsset(targetAssetId, targetIndex)

    if (selectedIds.length === 1) {
      const asset = await getAssetByIndex(targetIndex)
      syncDetailsFocusFromSelection(asset)
      return
    }

    syncDetailsFocusFromSelection()
  }

  async function selectAllCurrentQuery() {
    const ids = await galleryData.queryCurrentAssetIds()
    await applyCurrentQuerySelection(ids, ids)
  }

  async function invertCurrentQuery() {
    const ids = await galleryData.queryCurrentAssetIds()
    const selectedIdSet = store.selection.selectedIds
    const invertedIds = ids.filter((id) => !selectedIdSet.has(id))
    await applyCurrentQuerySelection(ids, invertedIds)
  }

  async function handleAssetClick(
    _asset: Pick<Asset, 'id'> | null,
    event: MouseEvent,
    index: number
  ) {
    if (event.shiftKey) {
      await rangeSelectToIndex(index)
      return
    }

    if (event.ctrlKey || event.metaKey) {
      await toggleIndex(index)
      return
    }

    await selectOnlyIndex(index)
  }

  async function prepareContextMenuForIndex(index: number) {
    const normalizedIndex = normalizeIndex(index)
    if (normalizedIndex === undefined) {
      return undefined
    }

    const asset = await getAssetByIndex(normalizedIndex)
    if (!asset) {
      return undefined
    }

    if (selectedIds.value.has(asset.id)) {
      store.setActiveAsset(asset.id, normalizedIndex)
      syncDetailsFocusFromSelection(asset)
      return asset
    }

    return selectOnlyIndex(normalizedIndex)
  }

  async function handleAssetContextMenu(asset: Asset, _event: MouseEvent, index?: number) {
    if (index !== undefined) {
      return prepareContextMenuForIndex(index)
    }

    if (!selectedIds.value.has(asset.id)) {
      store.replaceSelection([asset.id])
      store.setActiveAssetId(asset.id)
      syncDetailsFocusFromSelection(asset)
      return asset
    }

    store.setActiveAssetId(asset.id)
    syncDetailsFocusFromSelection(asset)
    return asset
  }

  function isAssetSelected(id: number): boolean {
    return selectedIds.value.has(id)
  }

  function isRangeAllSelected(startIndex?: number, endIndex?: number): boolean {
    if (startIndex === undefined || endIndex === undefined || startIndex >= endIndex) {
      return false
    }

    const count = endIndex - startIndex
    if (selectedIds.value.size < count) {
      return false
    }

    for (let i = startIndex; i < endIndex; i++) {
      const assetId = getKnownAssetIdAt(i)
      if (assetId === undefined || !selectedIds.value.has(assetId)) {
        return false
      }
    }

    return true
  }

  async function toggleRangeSelection(startIndex?: number, endIndex?: number) {
    if (startIndex === undefined || endIndex === undefined || startIndex >= endIndex) {
      return
    }

    const hasCompleteLayoutMeta =
      store.totalCount > 0 && store.layoutMetaItems.length === store.totalCount
    if (!hasCompleteLayoutMeta) {
      await ensureRangeLoaded(startIndex, endIndex)
    }

    const targetIds: number[] = []
    for (let i = startIndex; i < endIndex; i++) {
      const assetId = getKnownAssetIdAt(i)
      if (assetId !== undefined) {
        targetIds.push(assetId)
      }
    }

    if (targetIds.length === 0) {
      return
    }

    const currentSelectedIds = store.selection.selectedIds
    const isAllSelected = targetIds.every((id) => currentSelectedIds.has(id))
    const nextSelectedIds = new Set(currentSelectedIds)

    if (isAllSelected) {
      targetIds.forEach((id) => nextSelectedIds.delete(id))
    } else {
      targetIds.forEach((id) => nextSelectedIds.add(id))
      if (store.isCompactWindow && store.selection.mode !== 'multi-select') {
        store.enterMultiSelectMode()
        void overlayHistory.openSelectionMode()
      }
    }

    if (nextSelectedIds.size === 0) {
      clearSelection()
      store.clearActiveAsset()
      return
    }

    store.replaceSelection(Array.from(nextSelectedIds))
    store.setSelectionAnchor(startIndex)
    if (targetIds[0] !== undefined) {
      store.setActiveAsset(targetIds[0], startIndex)
    }
    syncDetailsFocusFromSelection()
  }

  return {
    selectedIds,
    selectedCount,
    hasSelection,
    activeIndex,
    activeAssetId,

    clearSelection,
    activateIndex,
    selectOnlyIndex,
    toggleIndex,
    enterMultiSelectMode,
    exitMultiSelectMode,
    rangeSelectToIndex,
    selectAllCurrentQuery,
    invertCurrentQuery,
    syncDetailsFocusFromSelection,
    prepareContextMenuForIndex,

    handleAssetClick,
    handleAssetContextMenu,

    isAssetSelected,
    isRangeAllSelected,
    toggleRangeSelection,
  }
}
