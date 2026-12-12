import { onScopeDispose, watch } from 'vue'
import { getDyeCodeAssetIds } from '@/extensions/infinity_nikki/api'
import { galleryApi } from '../api'
import { useGalleryStore } from '../store'

const VISIBLE_BADGES_DEBOUNCE_MS = 100
const VISIBLE_TAGS_BATCH_SIZE = 400
const VISIBLE_DYE_CODE_BATCH_SIZE = 800

function chunkAssetIds(assetIds: number[], batchSize: number): number[][] {
  const chunks: number[][] = []
  for (let start = 0; start < assetIds.length; start += batchSize) {
    chunks.push(assetIds.slice(start, start + batchSize))
  }
  return chunks
}

/**
 * 只为虚拟列表当前可见范围按需加载增强角标（标签 + 染色码）。
 * 优先直接从全量轻量元数据读取 ID，不再依赖分页资产缓存。
 */
export function useVisibleAssetTags() {
  const store = useGalleryStore()
  const inFlightTagAssetIds = new Set<number>()
  const inFlightDyeCodeAssetIds = new Set<number>()
  let debounceTimer: ReturnType<typeof setTimeout> | undefined
  let disposed = false

  function collectVisibleAssetIds(): number[] {
    const { startIndex, endIndex } = store.visibleRange
    if (startIndex === undefined || endIndex === undefined || endIndex < startIndex) {
      return []
    }

    const ids: number[] = []
    const seen = new Set<number>()
    const metaItems = store.layoutMetaItems

    if (metaItems.length > 0) {
      const clampedStart = Math.max(0, startIndex)
      const clampedEnd = Math.min(metaItems.length - 1, endIndex)
      for (let index = clampedStart; index <= clampedEnd; index += 1) {
        const assetId = metaItems[index]?.id
        if (assetId !== undefined && !seen.has(assetId)) {
          seen.add(assetId)
          ids.push(assetId)
        }
      }
      return ids
    }

    for (const asset of store.getAssetsInRange(startIndex, endIndex)) {
      if (asset !== null && !seen.has(asset.id)) {
        seen.add(asset.id)
        ids.push(asset.id)
      }
    }

    return ids
  }

  function scheduleVisibleBadgeLoad() {
    if (debounceTimer !== undefined) {
      clearTimeout(debounceTimer)
    }

    debounceTimer = setTimeout(() => {
      debounceTimer = undefined
      void loadVisibleBadges()
    }, VISIBLE_BADGES_DEBOUNCE_MS)
  }

  async function loadVisibleTagBadges(visibleAssetIds: number[]) {
    if (disposed || !store.view.showTagBadges || visibleAssetIds.length === 0) {
      return
    }

    const pendingAssetIds = visibleAssetIds.filter(
      (assetId) => !store.loadedAssetTagIds.has(assetId) && !inFlightTagAssetIds.has(assetId)
    )

    for (const batch of chunkAssetIds(pendingAssetIds, VISIBLE_TAGS_BATCH_SIZE)) {
      const requestVersion = store.assetTagsVersion
      batch.forEach((assetId) => inFlightTagAssetIds.add(assetId))

      try {
        const tagsByAssetId = await galleryApi.getTagsByAssetIds(batch)
        if (!disposed && requestVersion === store.assetTagsVersion) {
          store.setAssetTagsForAssets(batch, tagsByAssetId)
        }
      } catch (error) {
        // 标签胶囊是增强展示，请求失败不阻断图库主体。
        console.warn('[gallery] Failed to load visible gallery tags:', error)
      } finally {
        batch.forEach((assetId) => inFlightTagAssetIds.delete(assetId))
        if (!disposed && requestVersion !== store.assetTagsVersion) {
          scheduleVisibleBadgeLoad()
        }
      }
    }
  }

  async function loadVisibleDyeCodeBadges(visibleAssetIds: number[]) {
    if (disposed || !store.view.showDyeCodeBadge || visibleAssetIds.length === 0) {
      return
    }

    const pendingAssetIds = visibleAssetIds.filter(
      (assetId) =>
        !store.loadedDyeCodeAssetIds.has(assetId) && !inFlightDyeCodeAssetIds.has(assetId)
    )

    for (const batch of chunkAssetIds(pendingAssetIds, VISIBLE_DYE_CODE_BATCH_SIZE)) {
      const requestVersion = store.queryVersion
      batch.forEach((assetId) => inFlightDyeCodeAssetIds.add(assetId))

      try {
        const matchingAssetIds = await getDyeCodeAssetIds({ assetIds: batch })
        if (!disposed && store.isQueryVersionCurrent(requestVersion)) {
          store.setDyeCodeStatuses(batch, matchingAssetIds)
        }
      } catch (error) {
        // 染色码角标是增强展示，失败不影响图库主体浏览。
        console.warn('[gallery] Failed to load visible Infinity Nikki dye code badges:', error)
      } finally {
        batch.forEach((assetId) => inFlightDyeCodeAssetIds.delete(assetId))
      }
    }
  }

  async function loadVisibleBadges() {
    if (disposed || (!store.view.showTagBadges && !store.view.showDyeCodeBadge)) {
      return
    }

    const visibleAssetIds = collectVisibleAssetIds()
    if (visibleAssetIds.length === 0) {
      return
    }

    await Promise.all([
      loadVisibleTagBadges(visibleAssetIds),
      loadVisibleDyeCodeBadges(visibleAssetIds),
    ])
  }

  watch(
    () => [
      store.view.showTagBadges,
      store.view.showDyeCodeBadge,
      store.visibleRange.startIndex,
      store.visibleRange.endIndex,
      store.layoutGeometryVersion,
      store.paginatedAssetsVersion,
      store.assetTagsVersion,
      store.queryVersion,
    ],
    scheduleVisibleBadgeLoad,
    { immediate: true }
  )

  onScopeDispose(() => {
    disposed = true
    if (debounceTimer !== undefined) {
      clearTimeout(debounceTimer)
    }
  })
}
