import { useDebounceFn } from '@vueuse/core'
import { useI18n } from '@/composables/useI18n'
import { useGalleryStore } from '../store'
import { isGalleryLightboxOverlay, useGalleryOverlayHistory } from './useGalleryOverlayHistory'
import { galleryApi } from '../api'
import type { Asset, AssetLayoutMetaItem, DetailsPanelFocus, ScanAssetsParams } from '../types'
import {
  hasAttributeAssetFilter,
  toDimensionFilterScope,
  toQueryAssetsFilters,
} from '../queryFilters'

/** 模块级在途页码加载 Promise 映射，Key 为 `${queryVersion}:${pageNum}`，防止并发重复拉取并天然支持版本隔离 */
const inFlightPageLoads = new Map<string, Promise<void>>()

let notificationRefreshInFlight = false
let notificationRefreshQueued = false

const scheduleNotificationRefresh = useDebounceFn(async () => {
  if (notificationRefreshInFlight) {
    notificationRefreshQueued = true
    return
  }

  notificationRefreshInFlight = true
  do {
    notificationRefreshQueued = false
    try {
      const store = useGalleryStore()
      store.setFoldersError(null)
      const folderTree = await galleryApi.getFolderTree()
      store.setFolders(folderTree)

      const galleryData = useGalleryData()
      await galleryData.refreshCurrentQuery()
    } catch (error) {
      console.error('Failed to refresh gallery after notification:', error)
    }
  } while (notificationRefreshQueued)

  notificationRefreshInFlight = false
}, 400)

/**
 * Gallery数据管理 Composable
 * 负责协调 API 调用和 Store 操作
 * 组件应直接从 Store 读取状态，而不是通过这里的 computed 属性
 */
export function useGalleryData() {
  const store = useGalleryStore()
  const overlayHistory = useGalleryOverlayHistory()
  const { t } = useI18n()

  async function refreshDimensionOptions(force: boolean) {
    const scope = toDimensionFilterScope(store.filter, store.includeSubfolders)
    const scopeKey = JSON.stringify(scope)
    const previous = store.dimensionOptionsScope === scopeKey ? store.dimensionOptions : null
    if (!force && previous) return
    // 候选项只随浏览范围或素材变化更新，保留用户已选尺寸以便切回目录时继续生效。
    const requestVersion = store.beginDimensionOptionsRequest(scopeKey)
    const isCurrentRequest = () =>
      store.dimensionOptionsVersion === requestVersion &&
      JSON.stringify(toDimensionFilterScope(store.filter, store.includeSubfolders)) === scopeKey
    try {
      const options = await galleryApi.getDimensionFilterOptions(scope)
      if (!isCurrentRequest()) return
      store.setDimensionOptions(scopeKey, options)
    } catch (error) {
      if (!isCurrentRequest()) return
      console.error('Failed to load dimension filter options:', error)
      store.setDimensionOptions(scopeKey, null, t('gallery.toolbar.dimensionFilter.loadFailed'))
    }
  }

  async function refreshDateFilterBuckets(force: boolean) {
    const scope = toDimensionFilterScope(store.filter, store.includeSubfolders)
    const scopeKey = JSON.stringify(scope)
    const previous = store.dateFilterBucketsScope === scopeKey ? store.dateFilterBuckets : null
    if (!force && previous) return
    // 日期计数与有图标记只跟随浏览范围（文件夹/子目录/标签），不受其他属性筛选影响。
    const requestVersion = store.beginDateFilterBucketsRequest(scopeKey)
    const isCurrentRequest = () =>
      store.dateFilterBucketsVersion === requestVersion &&
      JSON.stringify(toDimensionFilterScope(store.filter, store.includeSubfolders)) === scopeKey
    try {
      const response = await galleryApi.getTimelineBuckets({
        folderId: scope.folderId,
        includeSubfolders: scope.includeSubfolders,
        tagIds: scope.tagIds,
        tagMatchMode: scope.tagMatchMode,
        sortOrder: 'desc',
      })
      if (!isCurrentRequest()) return
      store.setDateFilterBuckets(scopeKey, response.buckets)
    } catch (error) {
      if (!isCurrentRequest()) return
      console.error('Failed to load date filter buckets:', error)
      store.setDateFilterBuckets(scopeKey, null, t('gallery.toolbar.dateFilter.loadFailed'))
    }
  }

  function scheduleScopeMetaRefresh(force: boolean, reuseMainTimelineBuckets: boolean) {
    // 筛选栏范围元数据与主画布查询完全并行，不阻塞首屏渲染。
    void refreshDimensionOptions(force)

    if (!reuseMainTimelineBuckets) {
      void refreshDateFilterBuckets(force)
      return null
    }

    const scope = toDimensionFilterScope(store.filter, store.includeSubfolders)
    const scopeKey = JSON.stringify(scope)
    const previous = store.dateFilterBucketsScope === scopeKey ? store.dateFilterBuckets : null
    if (!force && previous) {
      return null
    }

    // 无属性筛选的时间线主查询与日期筛选范围一致，占位后直接复用主查询返回的 buckets。
    const version = store.beginDateFilterBucketsRequest(scopeKey)
    return { scopeKey, version }
  }

  function commitSharedDateFilterBuckets(
    target: { scopeKey: string; version: number } | null,
    buckets: Awaited<ReturnType<typeof galleryApi.getTimelineBuckets>>['buckets'] | null,
    error: string | null = null
  ) {
    if (!target) {
      return
    }
    const currentScopeKey = JSON.stringify(
      toDimensionFilterScope(store.filter, store.includeSubfolders)
    )
    if (store.dateFilterBucketsVersion !== target.version || currentScopeKey !== target.scopeKey) {
      return
    }
    store.setDateFilterBuckets(target.scopeKey, buckets, error)
  }

  function getAnchorPageNumber() {
    const startIndex = store.visibleRange.startIndex
    if (startIndex === undefined || startIndex < 0) {
      return 1
    }

    return Math.floor(startIndex / store.perPage) + 1
  }

  function getVisiblePageNumbers(total: number): number[] {
    if (total <= 0) {
      return []
    }

    const maxIndex = total - 1
    const startIndex = store.visibleRange.startIndex
    const endIndex = store.visibleRange.endIndex

    if (startIndex === undefined || endIndex === undefined) {
      return [1]
    }

    const clampedStart = Math.max(0, Math.min(startIndex, maxIndex))
    const clampedEnd = Math.max(clampedStart, Math.min(endIndex, maxIndex))
    const startPage = Math.floor(clampedStart / store.perPage) + 1
    const endPage = Math.floor(clampedEnd / store.perPage) + 1
    const pages: number[] = []

    for (let pageNum = startPage; pageNum <= endPage; pageNum += 1) {
      pages.push(pageNum)
    }

    return pages.length > 0 ? pages : [1]
  }

  async function queryAssetPage(pageNum: number, activeAssetId?: number, perPage = store.perPage) {
    const filters = toQueryAssetsFilters(store.filter, store.includeSubfolders)

    return galleryApi.queryAssets({
      filters,
      sortBy: store.sortBy,
      sortOrder: store.sortOrder,
      activeAssetId,
      page: pageNum,
      perPage,
    })
  }

  async function queryCurrentAssetIds() {
    if (store.totalCount > 0 && store.layoutMetaItems.length === store.totalCount) {
      return store.layoutMetaItems.map((item) => item.id)
    }

    const filters = toQueryAssetsFilters(store.filter, store.includeSubfolders)
    const response = await galleryApi.queryAssetLayoutMeta({
      filters,
      sortBy: store.sortBy,
      sortOrder: store.sortOrder,
    })

    return response.items.map((item) => item.id)
  }

  async function queryVisiblePages(
    total: number,
    preferredPage: number,
    preferredPageItems?: Asset[]
  ) {
    if (total <= 0) {
      return new Map<number, Asset[]>()
    }

    const maxPage = Math.max(1, Math.ceil(total / store.perPage))
    const visiblePages = new Set(getVisiblePageNumbers(total))
    const normalizedPreferredPage = Math.max(1, Math.min(preferredPage, maxPage))
    visiblePages.add(normalizedPreferredPage)
    const pageNumbers = [...visiblePages].sort((left, right) => left - right)

    const pages = new Map<number, Asset[]>()
    const pagesToFetch: number[] = []

    pageNumbers.forEach((pageNum) => {
      if (pageNum === normalizedPreferredPage && preferredPageItems) {
        pages.set(pageNum, preferredPageItems)
      } else {
        pagesToFetch.push(pageNum)
      }
    })

    if (pagesToFetch.length > 0) {
      const responses = await Promise.all(pagesToFetch.map((pageNum) => queryAssetPage(pageNum)))
      pagesToFetch.forEach((pageNum, index) => {
        pages.set(pageNum, responses[index]?.items ?? [])
      })
    }

    return pages
  }

  // 在筛选结果刷新后，用 activeAssetId 将当前位置重建到新的结果集上。
  async function reconcileActiveAsset(
    requestVersion: number,
    listPosition?: { assetId: number | undefined; index: number | undefined }
  ) {
    const activeAssetId = store.selection.activeAssetId
    if (activeAssetId === undefined) {
      return
    }

    // 取消选中后可能仍保留键盘导航的 activeAssetId，异步交接还需确认详情焦点未变。
    const focus = store.detailsPanel
    const isCurrentFocus = () =>
      store.isQueryVersionCurrent(requestVersion) &&
      store.selection.activeAssetId === activeAssetId &&
      store.detailsPanel === focus

    let activeAssetIndex: number | undefined
    if (!listPosition) {
      const index = store.layoutMetaItems.findIndex((item) => item.id === activeAssetId)
      activeAssetIndex = index >= 0 ? index : undefined
    } else if (listPosition.assetId === activeAssetId) {
      activeAssetIndex = listPosition.index
    } else if (store.totalCount > 0) {
      // 列表请求在途时用户改选了图片，旧索引不再适用。只查询新焦点的位置。
      const response = await queryAssetPage(1, activeAssetId, 1)
      if (!isCurrentFocus()) return
      activeAssetIndex = response.activeAssetIndex
    }

    // 资产详情/暗房是当前查询结果集的连续浏览器：当前资产消失时，落到同索引的新资产。
    if (activeAssetIndex === undefined) {
      const detailsTracksSelection =
        (focus.type === 'asset' && focus.assetId === activeAssetId) || focus.type === 'batch'
      const shouldRestoreAdjacentFocus = store.lightbox.isOpen || detailsTracksSelection

      if (shouldRestoreAdjacentFocus && store.totalCount > 0) {
        const targetIndex = Math.min(store.selection.activeIndex ?? 0, store.totalCount - 1)
        const targetPage = Math.floor(targetIndex / store.perPage) + 1
        if (!store.isPageLoaded(targetPage)) {
          await loadPage(targetPage)
          if (!isCurrentFocus()) return
        }

        const targetAsset = store.getAssetAt(targetIndex)
        if (targetAsset) {
          store.setActiveAsset(targetAsset.id, targetIndex)
          store.replaceSelection([targetAsset.id])
          store.setSelectionAnchor(targetIndex)
          store.setDetailsFocus({ type: 'asset', assetId: targetAsset.id })
          return
        }
      }

      if (store.lightbox.isOpen) {
        // 当前资产已从结果集消失，先关闭 URL 暗房层，让浏览器历史和 Store 同步收口。
        if (isGalleryLightboxOverlay(overlayHistory.snapshot.value.overlay)) {
          void overlayHistory.closeLightboxOverlay()
        } else {
          store.closeLightbox()
        }
      }

      if (detailsTracksSelection) {
        store.clearDetailsFocus()
      }

      store.clearSelection()
      store.clearActiveAsset()
      return
    }

    store.setSelectionActive(activeAssetIndex)

    // 重定位只返回索引；这里确保对应页面已加载，后续 UI 才能拿到完整资产对象。
    const targetPage = Math.floor(activeAssetIndex / store.perPage) + 1
    if (!store.isPageLoaded(targetPage)) {
      await loadPage(targetPage)
      if (!isCurrentFocus()) return
    }

    // 分页就绪后详情会自动读到新对象，无需重设同一焦点。
    if (store.lightbox.isOpen && store.getAssetAt(activeAssetIndex)?.id === activeAssetId) {
      store.replaceSelection([activeAssetId])
      store.setSelectionAnchor(activeAssetIndex)
      if (focus.type !== 'asset' || focus.assetId !== activeAssetId) {
        store.setDetailsFocus({ type: 'asset', assetId: activeAssetId })
      }
    }
  }

  /**
   * 桌面端保留原有的资源管理器式初始聚焦；紧凑布局必须从未选择的浏览态开始。
   */
  function tryFocusFirstResultWhenDetailsEmpty(
    requestVersion: number,
    initialFocus: DetailsPanelFocus
  ) {
    if (store.isCompactWindow || !store.isQueryVersionCurrent(requestVersion)) {
      return
    }
    // 等待首屏时用户主动取消选择，也不能自动选回第一张。
    if (
      store.totalCount <= 0 ||
      store.detailsPanel !== initialFocus ||
      initialFocus.type !== 'none'
    ) {
      return
    }
    if (store.selection.activeAssetId !== undefined || store.selectedCount > 0) {
      return
    }

    const firstAsset = store.paginatedAssets.get(1)?.[0]
    if (!firstAsset) {
      return
    }

    store.replaceSelection([firstAsset.id])
    store.setSelectionAnchor(0)
    store.setActiveAsset(firstAsset.id, 0)
    store.setDetailsFocus({ type: 'asset', assetId: firstAsset.id })
  }

  async function fetchLayoutMeta() {
    const filters = toQueryAssetsFilters(store.filter, store.includeSubfolders)
    return galleryApi.queryAssetLayoutMeta({
      filters,
      sortBy: store.sortBy,
      sortOrder: store.sortOrder,
    })
  }

  // 画布渲染只依赖 layoutMeta；上屏后静默预热可见页/第 1 页，点选或开暗房可直接命中。
  function preheatCanvasPages(
    totalCount: number,
    requestVersion: number,
    preserveVisibleRange: boolean,
    initialFocus = store.detailsPanel
  ) {
    if (totalCount <= 0 || !store.isQueryVersionCurrent(requestVersion)) {
      return
    }

    const pagesToPreheat = preserveVisibleRange ? getVisiblePageNumbers(totalCount) : [1]
    void Promise.all(pagesToPreheat.map((pageNum) => loadPage(pageNum)))
      .then(() => {
        tryFocusFirstResultWhenDetailsEmpty(requestVersion, initialFocus)
      })
      .catch((error) => {
        console.warn('Failed to preheat gallery asset page:', error)
      })
  }

  /**
   * 重新拉取当前查询条件下的布局元数据（宽高等轻量信息）。
   */
  async function reloadLayoutMeta(): Promise<AssetLayoutMetaItem[]> {
    const requestVersion = store.queryVersion

    try {
      const response = await fetchLayoutMeta()

      if (!store.isQueryVersionCurrent(requestVersion)) {
        return []
      }

      return response.items
    } catch (error) {
      console.error('Failed to load asset layout meta:', error)
      return []
    }
  }

  /**
   * 确保当前查询条件的布局元数据已就绪。
   * 切换至瀑布流或自适应布局前调用；若已有可用缓存则直接复用。
   */
  async function ensureLayoutMetaLoaded(): Promise<AssetLayoutMetaItem[]> {
    if (
      store.totalCount === 0 ||
      (store.layoutMetaItems.length === store.totalCount && store.totalCount > 0)
    ) {
      return store.layoutMetaItems
    }

    const items = await reloadLayoutMeta()
    if (items.length > 0) {
      store.setLayoutMetaItems(items)
    }
    return store.layoutMetaItems
  }

  /**
   * 非时间线模式：
   * - 画布视图首屏只拉全量轻量 layoutMeta（1 条 RPC），上屏后后台静默预热第 1 页；
   * - 列表视图直接拉取目标分页的完整资产对象。
   */
  async function refreshPagedAssetQuery({
    refreshScopeMeta = true,
    preserveVisibleRange = true,
  }: {
    refreshScopeMeta?: boolean
    preserveVisibleRange?: boolean
  } = {}) {
    const requestVersion = store.beginQueryRefresh()
    const initialFocus = store.detailsPanel

    try {
      store.setError(null)
      scheduleScopeMetaRefresh(refreshScopeMeta, false)

      const requiresLayoutMeta = store.isCompactWindow || store.view.mode !== 'list'

      if (requiresLayoutMeta) {
        const layoutMetaResponse = await fetchLayoutMeta()
        if (!store.isQueryVersionCurrent(requestVersion)) {
          return
        }

        const totalCount = layoutMetaResponse.totalCount
        const maxPage = Math.max(1, Math.ceil(totalCount / store.perPage))
        const pageNum = preserveVisibleRange
          ? Math.max(1, Math.min(getAnchorPageNumber(), maxPage))
          : 1

        store.clearTimelineData()
        store.setPagination(totalCount, pageNum, pageNum < maxPage)
        store.setLayoutMetaItems(layoutMetaResponse.items)
        store.replacePaginatedAssets(new Map())
        await reconcileActiveAsset(requestVersion)
        preheatCanvasPages(totalCount, requestVersion, preserveVisibleRange, initialFocus)

        console.log('📊 加载完成(画布):', {
          totalCount,
          perPage: store.perPage,
        })
        return
      }

      let pageNum = preserveVisibleRange ? getAnchorPageNumber() : 1
      const activeAssetId = store.selection.activeAssetId
      let response = await queryAssetPage(pageNum, activeAssetId)

      if (!store.isQueryVersionCurrent(requestVersion)) {
        return
      }

      const maxPage = Math.max(1, Math.ceil(response.totalCount / store.perPage))
      if (response.totalCount > 0 && pageNum > maxPage) {
        pageNum = maxPage
        response = await queryAssetPage(pageNum, activeAssetId)
        if (!store.isQueryVersionCurrent(requestVersion)) {
          return
        }
      }

      const pages = preserveVisibleRange
        ? await queryVisiblePages(response.totalCount, pageNum, response.items)
        : response.totalCount > 0
          ? new Map([[pageNum, response.items]])
          : new Map<number, Asset[]>()
      if (!store.isQueryVersionCurrent(requestVersion)) {
        return
      }

      store.clearTimelineData()
      store.setPagination(response.totalCount, pageNum, pageNum < maxPage)
      store.clearLayoutMetaItems()
      store.replacePaginatedAssets(pages)
      await reconcileActiveAsset(requestVersion, {
        assetId: activeAssetId,
        index: response.activeAssetIndex,
      })
      tryFocusFirstResultWhenDetailsEmpty(requestVersion, initialFocus)

      console.log('📊 加载完成(列表):', {
        totalCount: response.totalCount,
        loadedPages: [...pages.keys()],
        perPage: store.perPage,
      })
    } catch (error) {
      if (!store.isQueryVersionCurrent(requestVersion)) return
      console.error('加载失败:', error)
      store.setError(t('gallery.query.loadFailed'))
    } finally {
      store.finishQueryRefresh(requestVersion)
    }
  }

  async function refreshTimelineData({
    refreshScopeMeta = true,
    preserveVisibleRange = true,
  }: {
    refreshScopeMeta?: boolean
    preserveVisibleRange?: boolean
  } = {}) {
    const requestVersion = store.beginQueryRefresh()
    const initialFocus = store.detailsPanel
    const canReuseBucketsForDateFilter = !hasAttributeAssetFilter(store.filter)
    const sharedDateBucketsTarget = scheduleScopeMetaRefresh(
      refreshScopeMeta,
      canReuseBucketsForDateFilter
    )

    try {
      store.setError(null)

      const filters = toQueryAssetsFilters(store.filter, store.includeSubfolders)
      const requiresLayoutMeta = store.isCompactWindow || store.view.mode !== 'list'
      const bucketsParams = {
        folderId: filters.folderId,
        includeSubfolders: filters.includeSubfolders,
        sortOrder: store.sortOrder,
        // 画布模式直接从全量 layoutMeta 定位 activeAssetIndex，省去后端窗口函数计算。
        activeAssetId: requiresLayoutMeta ? undefined : store.selection.activeAssetId,
        createdAtFrom: filters.createdAtFrom,
        createdAtTo: filters.createdAtTo,
        type: filters.type,
        aspectRatios: filters.aspectRatios,
        resolutionTiers: filters.resolutionTiers,
        search: filters.search,
        ratings: filters.ratings,
        reviewFlag: filters.reviewFlag,
        tagIds: filters.tagIds,
        tagMatchMode: filters.tagMatchMode,
        colorHexes: filters.colorHexes,
        colorMatchMode: filters.colorMatchMode,
        colorDistance: filters.colorDistance,
      }

      if (requiresLayoutMeta) {
        // 时间线画布模式：时间线桶与布局元数据 1 波并行，返回即上屏，第 1 页后台静默预热。
        const [bucketsResponse, layoutMetaResponse] = await Promise.all([
          galleryApi.getTimelineBuckets(bucketsParams),
          fetchLayoutMeta(),
        ])

        if (!store.isQueryVersionCurrent(requestVersion)) {
          return
        }

        commitSharedDateFilterBuckets(sharedDateBucketsTarget, bucketsResponse.buckets)

        const totalCount = bucketsResponse.totalCount
        const maxPage = Math.max(1, Math.ceil(totalCount / store.perPage))
        const pageNum = preserveVisibleRange
          ? Math.max(1, Math.min(getAnchorPageNumber(), maxPage))
          : 1

        store.setTimelineBuckets(bucketsResponse.buckets)
        store.setTimelineTotalCount(totalCount)
        store.setPagination(totalCount, pageNum, pageNum < maxPage)
        store.setLayoutMetaItems(layoutMetaResponse.items)
        store.replacePaginatedAssets(new Map())
        await reconcileActiveAsset(requestVersion)
        preheatCanvasPages(totalCount, requestVersion, preserveVisibleRange, initialFocus)

        console.log('📅 时间线数据加载成功(画布):', {
          days: bucketsResponse.buckets.length,
          total: totalCount,
        })
        return
      }

      if (!preserveVisibleRange) {
        const [bucketsResponse, firstPageResponse] = await Promise.all([
          galleryApi.getTimelineBuckets(bucketsParams),
          queryAssetPage(1),
        ])

        if (!store.isQueryVersionCurrent(requestVersion)) {
          return
        }

        commitSharedDateFilterBuckets(sharedDateBucketsTarget, bucketsResponse.buckets)

        const totalCount = bucketsResponse.totalCount
        const maxPage = Math.max(1, Math.ceil(totalCount / store.perPage))
        const pages =
          totalCount > 0 ? new Map([[1, firstPageResponse.items]]) : new Map<number, Asset[]>()

        store.setTimelineBuckets(bucketsResponse.buckets)
        store.setTimelineTotalCount(totalCount)
        store.setPagination(totalCount, 1, 1 < maxPage)
        store.clearLayoutMetaItems()
        store.replacePaginatedAssets(pages)
        await reconcileActiveAsset(requestVersion, {
          assetId: bucketsParams.activeAssetId,
          index: bucketsResponse.activeAssetIndex,
        })
        tryFocusFirstResultWhenDetailsEmpty(requestVersion, initialFocus)

        console.log('📅 时间线数据加载成功(列表):', {
          days: bucketsResponse.buckets.length,
          total: totalCount,
          loadedPages: [...pages.keys()],
        })
        return
      }

      const bucketsResponse = await galleryApi.getTimelineBuckets(bucketsParams)
      if (!store.isQueryVersionCurrent(requestVersion)) {
        return
      }

      commitSharedDateFilterBuckets(sharedDateBucketsTarget, bucketsResponse.buckets)

      const totalCount = bucketsResponse.totalCount
      const maxPage = Math.max(1, Math.ceil(totalCount / store.perPage))
      const pageNum = Math.max(1, Math.min(getAnchorPageNumber(), maxPage))
      const pages = await queryVisiblePages(totalCount, pageNum)
      if (!store.isQueryVersionCurrent(requestVersion)) {
        return
      }

      store.setTimelineBuckets(bucketsResponse.buckets)
      store.setTimelineTotalCount(totalCount)
      store.setPagination(totalCount, pageNum, pageNum < maxPage)
      store.clearLayoutMetaItems()
      store.replacePaginatedAssets(pages)
      await reconcileActiveAsset(requestVersion, {
        assetId: bucketsParams.activeAssetId,
        index: bucketsResponse.activeAssetIndex,
      })
      tryFocusFirstResultWhenDetailsEmpty(requestVersion, initialFocus)

      console.log('📅 时间线数据加载成功(列表原位刷新):', {
        days: bucketsResponse.buckets.length,
        total: totalCount,
        loadedPages: [...pages.keys()],
      })
    } catch (error) {
      if (!store.isQueryVersionCurrent(requestVersion)) return
      commitSharedDateFilterBuckets(
        sharedDateBucketsTarget,
        null,
        t('gallery.toolbar.dateFilter.loadFailed')
      )
      console.error('Failed to load timeline data:', error)
      store.setError(t('gallery.timeline.loadFailed'))
    } finally {
      store.finishQueryRefresh(requestVersion)
    }
  }

  // ============= 数据加载操作 =============

  /**
   * 加载时间线数据（日期元数据 + 当前可见页）
   */
  async function loadTimelineData() {
    await refreshTimelineData()
  }

  /**
   * 加载普通模式资产 - 保留旧结果，等新结果就绪后原子替换
   */
  async function loadAllAssets() {
    await refreshPagedAssetQuery()
  }

  async function refreshCurrentQuery({
    refreshScopeMeta = true,
    preserveVisibleRange = true,
  }: {
    refreshScopeMeta?: boolean
    preserveVisibleRange?: boolean
  } = {}) {
    if (store.isTimelineMode) {
      await refreshTimelineData({ refreshScopeMeta, preserveVisibleRange })
      return
    }

    await refreshPagedAssetQuery({ refreshScopeMeta, preserveVisibleRange })
  }

  /**
   * 确保当前查询数据已就绪。
   * 首次挂载或跨路由切入时调用：若已有完整有效缓存则直接复用，否则触发刷新。
   */
  async function ensureCurrentQueryLoaded() {
    if (!store.hasInitialQueried) {
      await refreshCurrentQuery()
      return
    }

    // 仅当缓存非空且各维度数据（资产页、时间线、几何元数据）均满足当前视图时才免请求复用
    const requiresLayoutMeta = store.isCompactWindow || store.view.mode !== 'list'
    const hasAssets = requiresLayoutMeta || (store.totalCount > 0 && store.paginatedAssets.size > 0)
    const hasTimeline =
      !store.isTimelineMode || (store.totalCount > 0 && store.timelineBuckets.length > 0)
    const hasLayoutMeta =
      !requiresLayoutMeta ||
      (store.totalCount > 0 && store.layoutMetaItems.length === store.totalCount)

    if (hasAssets && hasTimeline && hasLayoutMeta) {
      if (requiresLayoutMeta && store.totalCount > 0 && store.paginatedAssets.size === 0) {
        preheatCanvasPages(store.totalCount, store.queryVersion, false)
      }
      return
    }

    await refreshCurrentQuery()
  }

  function cancelNotificationRefresh() {
    scheduleNotificationRefresh.cancel()
  }

  /**
   * 加载指定页（带查询版本隔离与并发去重）
   */
  async function loadPage(pageNum: number): Promise<void> {
    if (store.isPageLoaded(pageNum)) {
      return
    }

    const requestVersion = store.queryVersion
    const requestKey = `${requestVersion}:${pageNum}`

    const existingPromise = inFlightPageLoads.get(requestKey)
    if (existingPromise) {
      return existingPromise
    }

    const loadPromise = (async () => {
      try {
        const response = await queryAssetPage(pageNum)
        if (!store.isQueryVersionCurrent(requestVersion)) {
          return
        }

        store.setPageAssets(pageNum, response.items)

        console.log('✅ 第', pageNum, '页加载完成:', response.items.length, '个资产')
      } catch (error) {
        console.error('加载第', pageNum, '页失败:', error)
        throw error
      } finally {
        inFlightPageLoads.delete(requestKey)
      }
    })()

    inFlightPageLoads.set(requestKey, loadPromise)
    return loadPromise
  }

  /**
   * 确保指定的一组全局资产索引已加载完成。
   * 虚拟列表滚动时调用，内部自动换算缺失页码并并发拉取。
   */
  async function ensureIndexesLoaded(indexes: number[]): Promise<void> {
    if (indexes.length === 0 || store.perPage <= 0) return

    const neededPages = new Set(indexes.map((idx) => Math.floor(idx / store.perPage) + 1))
    await Promise.all([...neededPages].map((pageNum) => loadPage(pageNum)))
  }

  /**
   * 加载文件夹树
   */
  async function loadFolderTree() {
    try {
      store.setFoldersError(null)
      const folderTree = await galleryApi.getFolderTree()
      store.setFolders(folderTree)
    } catch (error) {
      console.error('Failed to load folder tree:', error)
      store.setFoldersError(t('gallery.sidebar.folders.loadFailed'))
      throw error
    }
  }

  /**
   * 加载标签树
   */
  async function loadTagTree() {
    try {
      store.setTagsError(null)
      const tagTree = await galleryApi.getTagTree()
      store.setTags(tagTree)
    } catch (error) {
      console.error('Failed to load tag tree:', error)
      store.setTagsError(t('gallery.sidebar.tags.loadFailed'))
      throw error
    }
  }

  /**
   * 扫描资产目录
   */
  async function scanAssets(options: ScanAssetsParams) {
    try {
      const result = await galleryApi.scanAssets(options)

      return result
    } catch (error) {
      console.error('Failed to scan assets:', error)
      throw error
    }
  }

  /**
   * 提交后台扫描任务
   */
  async function startScanAssets(options: ScanAssetsParams) {
    try {
      const result = await galleryApi.startScanAssets(options)

      return result
    } catch (error) {
      console.error('Failed to start scan task:', error)
      throw error
    }
  }

  /**
   * 根据内容 hash 获取缩略图URL
   */
  function getThumbnailUrl(hash?: string | null) {
    return galleryApi.getThumbnailUrl(hash)
  }

  function getAssetUrl(asset: Asset) {
    return galleryApi.getAssetUrl(asset)
  }

  return {
    // 数据加载方法
    loadTimelineData,
    loadAllAssets,
    refreshCurrentQuery,
    refreshDimensionOptions,
    refreshDateFilterBuckets,
    ensureCurrentQueryLoaded,
    scheduleNotificationRefresh,
    cancelNotificationRefresh,
    loadPage,
    ensureIndexesLoaded,
    reloadLayoutMeta,
    ensureLayoutMetaLoaded,
    queryCurrentAssetIds,
    loadFolderTree,
    loadTagTree,
    scanAssets,
    startScanAssets,

    // 工具函数
    getThumbnailUrl,
    getAssetUrl,
  }
}
