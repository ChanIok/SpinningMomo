import { ref, reactive, shallowRef } from 'vue'
import type { Asset, AssetLayoutMetaItem, Tag, TimelineBucket } from '../types'
import type { DimensionFilterOptions } from '../api/dto'

export type GalleryQueryStatus = 'idle' | 'loading' | 'refreshing' | 'error'

/**
 * Query Slice
 *
 * 关注点:
 * - 面向“当前查询结果集”的状态，不关心具体交互（selection/lightbox）
 * - 提供分页缓存与时间线元数据，供虚拟列表和数据加载层复用
 */
export function createQuerySlice() {
  // 全局查询态：状态、错误、总量、当前页。
  const queryStatus = ref<GalleryQueryStatus>('idle')
  const error = ref<string | null>(null)
  const totalCount = ref(0)
  const currentPage = ref(1)
  const hasNextPage = ref(false)
  const queryVersion = ref(0)
  const hasInitialQueried = ref(false)
  const dimensionOptions = shallowRef<DimensionFilterOptions | null>(null)
  const dimensionOptionsScope = ref<string | null>(null)
  const dimensionOptionsError = ref<string | null>(null)
  const dimensionOptionsVersion = ref(0)
  const dateFilterBuckets = shallowRef<TimelineBucket[] | null>(null)
  const dateFilterBucketsScope = ref<string | null>(null)
  const dateFilterBucketsError = ref<string | null>(null)
  const dateFilterBucketsVersion = ref(0)
  const dyeCodeAssetIds = ref<Set<number>>(new Set())
  const loadedDyeCodeAssetIds = ref<Set<number>>(new Set())
  const dyeCodeVersion = ref(0)
  const assetTagsById = ref<Map<number, Tag[]>>(new Map())
  const loadedAssetTagIds = ref<Set<number>>(new Set())
  // 资产标签缓存失效和详情面板刷新共用一个版本号，避免两个“标签变更信号”分叉。
  const assetTagsVersion = ref(0)

  // ============= 分页缓存状态（普通模式使用） =============
  // paginatedAssets: 只缓存已加载页，避免一次性加载全量资产。
  const paginatedAssets = shallowRef<Map<number, Asset[]>>(new Map()) // key: pageNumber
  // 显式 version 用于触发依赖 Map 结构变化的更新（Map 原地改动不总能被外层感知）。
  const paginatedAssetsVersion = ref(0)
  // 仅在完整查询结果原子替换后递增，供布局元数据与结果集保持同步。
  const queryResultVersion = ref(0)
  const perPage = ref(500) // 每页数量
  // 可见区由虚拟列表回传，用于决定“优先加载哪些页”。
  const visibleRange = reactive<{
    startIndex?: number
    endIndex?: number
  }>({
    startIndex: undefined,
    endIndex: undefined,
  })

  // ============= 时间线数据状态 =============
  // buckets 仅保存按日聚合的轻量元信息，不保存日期资产明细（明细仍走分页查询）。
  const timelineBuckets = shallowRef<TimelineBucket[]>([])
  const timelineTotalCount = ref(0)

  // ============= 布局元数据状态（画布视图共用） =============
  // layoutMetaItems: 轻量渲染与几何元数据缓存，驱动统一布局引擎与画布，无需等待 500 条分页 RPC。
  const layoutMetaItems = shallowRef<AssetLayoutMetaItem[]>([])
  // 仅在结果集变化时递增，驱动几何重算；审片等原地视觉更新不触碰该版本号。
  const layoutGeometryVersion = ref(0)
  // 审片评分/弃用等原地视觉更新递增该版本号，只刷新受影响槽位而不触发重排。
  const layoutVisualVersion = ref(0)

  function setDimensionOptions(
    scope: string,
    options: DimensionFilterOptions | null,
    error: string | null = null
  ) {
    dimensionOptionsScope.value = scope
    dimensionOptions.value = options
    dimensionOptionsError.value = error
  }

  function beginDimensionOptionsRequest(scope: string): number {
    const previous = dimensionOptionsScope.value === scope ? dimensionOptions.value : null
    setDimensionOptions(scope, previous)
    dimensionOptionsVersion.value += 1
    return dimensionOptionsVersion.value
  }

  function setDateFilterBuckets(
    scope: string,
    buckets: TimelineBucket[] | null,
    error: string | null = null
  ) {
    dateFilterBucketsScope.value = scope
    dateFilterBuckets.value = buckets
    dateFilterBucketsError.value = error
  }

  function beginDateFilterBucketsRequest(scope: string): number {
    const previous = dateFilterBucketsScope.value === scope ? dateFilterBuckets.value : null
    setDateFilterBuckets(scope, previous)
    dateFilterBucketsVersion.value += 1
    return dateFilterBucketsVersion.value
  }

  function setLayoutMetaItems(items: AssetLayoutMetaItem[]) {
    layoutMetaItems.value = items
    layoutGeometryVersion.value += 1
    layoutVisualVersion.value += 1
  }

  function clearLayoutMetaItems() {
    if (layoutMetaItems.value.length === 0) {
      return
    }
    layoutMetaItems.value = []
    layoutGeometryVersion.value += 1
    layoutVisualVersion.value += 1
  }

  function getLayoutMetaAt(index: number): AssetLayoutMetaItem | null {
    if (!Number.isInteger(index) || index < 0 || index >= layoutMetaItems.value.length) {
      return null
    }
    return layoutMetaItems.value[index] ?? null
  }

  function setError(errorMessage: string | null) {
    error.value = errorMessage
    if (errorMessage !== null) {
      queryStatus.value = 'error'
    }
  }

  function setPagination(total: number, page: number, hasNext: boolean) {
    totalCount.value = total
    currentPage.value = page
    hasNextPage.value = hasNext
  }

  function beginQueryRefresh(): number {
    // 版本号是并发请求裁决核心：后到的旧响应不会覆盖新查询。
    queryVersion.value += 1
    const hasExistingResults =
      paginatedAssets.value.size > 0 || totalCount.value > 0 || timelineBuckets.value.length > 0
    queryStatus.value = hasExistingResults ? 'refreshing' : 'loading'
    return queryVersion.value
  }

  function finishQueryRefresh(version: number) {
    if (queryVersion.value === version && queryStatus.value !== 'error') {
      queryStatus.value = 'idle'
      hasInitialQueried.value = true
    }
  }

  function isQueryVersionCurrent(version: number): boolean {
    return queryVersion.value === version
  }

  function setPerPage(count: number) {
    perPage.value = count
  }

  /** 获取指定全局索引的资产；页面尚未加载时返回 null。 */
  function getAssetAt(index: number): Asset | null {
    const pageSize = perPage.value
    if (!Number.isInteger(index) || index < 0 || pageSize <= 0) {
      return null
    }

    // 全局索引 -> 页号 + 页内索引。
    const pageNum = Math.floor(index / pageSize) + 1
    const indexInPage = index % pageSize
    return paginatedAssets.value.get(pageNum)?.[indexInPage] ?? null
  }

  /**
   * 获取指定索引范围的资产（用于虚拟列表）
   * @returns Asset[] | null[] - null 表示该位置数据未加载
   */
  function getAssetsInRange(startIndex: number, endIndex: number): (Asset | null)[] {
    const result: (Asset | null)[] = []

    for (let i = startIndex; i <= endIndex; i++) {
      result.push(getAssetAt(i))
    }

    return result
  }

  function isPageLoaded(pageNum: number): boolean {
    return paginatedAssets.value.has(pageNum)
  }

  function setPageAssets(pageNum: number, pageAssets: Asset[]) {
    const nextPages = new Map(paginatedAssets.value)
    nextPages.set(pageNum, pageAssets)
    paginatedAssets.value = nextPages
    paginatedAssetsVersion.value += 1
  }

  function setDyeCodeStatuses(queriedAssetIds: number[], matchingAssetIds: number[]) {
    const next = new Set(dyeCodeAssetIds.value)
    const nextLoaded = new Set(loadedDyeCodeAssetIds.value)
    for (const assetId of queriedAssetIds) {
      next.delete(assetId)
      nextLoaded.add(assetId)
    }
    for (const assetId of matchingAssetIds) {
      next.add(assetId)
    }
    dyeCodeAssetIds.value = next
    loadedDyeCodeAssetIds.value = nextLoaded
    dyeCodeVersion.value += 1
  }

  function clearDyeCodeStatuses() {
    dyeCodeAssetIds.value = new Set()
    loadedDyeCodeAssetIds.value = new Set()
    dyeCodeVersion.value += 1
  }

  function setAssetTagsForAssets(assetIds: number[], tagsByAssetId: Record<number, Tag[]>) {
    const nextTagsById = new Map(assetTagsById.value)
    const nextLoadedIds = new Set(loadedAssetTagIds.value)

    for (const assetId of assetIds) {
      nextTagsById.set(assetId, tagsByAssetId[assetId] ?? [])
      nextLoadedIds.add(assetId)
    }

    assetTagsById.value = nextTagsById
    loadedAssetTagIds.value = nextLoadedIds
  }

  function addTagsToAssetMap(assetIds: number[], tagsToAdd: Tag[]) {
    if (assetIds.length === 0 || tagsToAdd.length === 0) {
      return
    }

    const nextTagsById = new Map(assetTagsById.value)
    const nextLoadedIds = new Set(loadedAssetTagIds.value)

    for (const assetId of assetIds) {
      const currentTags = nextTagsById.get(assetId) ?? []
      const existingTagIds = new Set(currentTags.map((t) => t.id))
      const newTags = tagsToAdd.filter((t) => !existingTagIds.has(t.id))
      if (newTags.length > 0) {
        nextTagsById.set(assetId, [...currentTags, ...newTags])
      }
      nextLoadedIds.add(assetId)
    }

    assetTagsById.value = nextTagsById
    loadedAssetTagIds.value = nextLoadedIds
    assetTagsVersion.value += 1
  }

  function removeTagsFromAssetMap(assetIds: number[], tagIdsToRemove: number[]) {
    if (assetIds.length === 0 || tagIdsToRemove.length === 0) {
      return
    }

    const removeSet = new Set(tagIdsToRemove)
    const nextTagsById = new Map(assetTagsById.value)

    for (const assetId of assetIds) {
      const currentTags = nextTagsById.get(assetId)
      if (currentTags && currentTags.some((t) => removeSet.has(t.id))) {
        nextTagsById.set(
          assetId,
          currentTags.filter((t) => !removeSet.has(t.id))
        )
      }
    }

    assetTagsById.value = nextTagsById
    assetTagsVersion.value += 1
  }

  function invalidateAssetTags(assetIds?: number[]) {
    if (assetIds === undefined) {
      assetTagsById.value = new Map()
      loadedAssetTagIds.value = new Set()
      assetTagsVersion.value += 1
      return
    }

    // 局部失效仅清除已加载标记，保留已有标签以维持 UI 连续性，由后台查询异步覆盖
    const nextLoadedIds = new Set(loadedAssetTagIds.value)
    for (const assetId of assetIds) {
      nextLoadedIds.delete(assetId)
    }

    loadedAssetTagIds.value = nextLoadedIds
    assetTagsVersion.value += 1
  }

  function replacePaginatedAssets(pages: Map<number, Asset[]>) {
    paginatedAssets.value = new Map(pages)
    clearDyeCodeStatuses()
    paginatedAssetsVersion.value += 1
    queryResultVersion.value += 1
  }

  function clearPaginatedAssets() {
    // shallowRef 只跟踪顶层引用；清空缓存直接替换 Map，语义更明确。
    paginatedAssets.value = new Map()
    paginatedAssetsVersion.value += 1
  }

  function setVisibleRange(startIndex?: number, endIndex?: number) {
    visibleRange.startIndex = startIndex
    visibleRange.endIndex = endIndex
  }

  function setTimelineBuckets(buckets: TimelineBucket[]) {
    timelineBuckets.value = buckets
  }

  function setTimelineTotalCount(count: number) {
    timelineTotalCount.value = count
  }

  function clearTimelineData() {
    timelineBuckets.value = []
    timelineTotalCount.value = 0
  }

  function resetQueryState() {
    // query slice 的 reset 只负责“查询域”，不触碰筛选与交互态。
    queryStatus.value = 'idle'
    error.value = null
    totalCount.value = 0
    currentPage.value = 1
    hasNextPage.value = false
    queryVersion.value = 0
    hasInitialQueried.value = false
    dimensionOptions.value = null
    dimensionOptionsScope.value = null
    dimensionOptionsError.value = null
    dimensionOptionsVersion.value += 1
    dateFilterBuckets.value = null
    dateFilterBucketsScope.value = null
    dateFilterBucketsError.value = null
    dateFilterBucketsVersion.value += 1

    clearTimelineData()
    clearPaginatedAssets()
    clearLayoutMetaItems()
    clearDyeCodeStatuses()
    invalidateAssetTags()
    setVisibleRange(undefined, undefined)
  }

  return {
    queryStatus,
    error,
    totalCount,
    currentPage,
    hasNextPage,
    queryVersion,
    hasInitialQueried,
    dimensionOptions,
    dimensionOptionsScope,
    dimensionOptionsError,
    dimensionOptionsVersion,
    beginDimensionOptionsRequest,
    setDimensionOptions,
    dateFilterBuckets,
    dateFilterBucketsScope,
    dateFilterBucketsError,
    dateFilterBucketsVersion,
    beginDateFilterBucketsRequest,
    setDateFilterBuckets,
    dyeCodeAssetIds,
    loadedDyeCodeAssetIds,
    dyeCodeVersion,
    assetTagsById,
    loadedAssetTagIds,
    assetTagsVersion,
    paginatedAssets,
    paginatedAssetsVersion,
    layoutMetaItems,
    layoutGeometryVersion,
    layoutVisualVersion,
    perPage,
    visibleRange,
    timelineBuckets,
    timelineTotalCount,
    queryResultVersion,
    setError,
    setPagination,
    beginQueryRefresh,
    finishQueryRefresh,
    isQueryVersionCurrent,
    setPerPage,
    getAssetAt,
    getLayoutMetaAt,
    getAssetsInRange,
    isPageLoaded,
    setPageAssets,
    setDyeCodeStatuses,
    clearDyeCodeStatuses,
    setAssetTagsForAssets,
    addTagsToAssetMap,
    removeTagsFromAssetMap,
    invalidateAssetTags,
    replacePaginatedAssets,
    clearPaginatedAssets,
    setLayoutMetaItems,
    clearLayoutMetaItems,
    setVisibleRange,
    setTimelineBuckets,
    setTimelineTotalCount,
    clearTimelineData,
    resetQueryState,
  }
}
