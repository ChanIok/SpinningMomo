import type { AssetFilter, QueryAssetsFilters } from './types'
import type { DimensionFilterScope } from './api/dto'

export function toDimensionFilterScope(
  filter: AssetFilter,
  includeSubfolders: boolean
): DimensionFilterScope {
  return {
    folderId: filter.folderId ? Number(filter.folderId) : undefined,
    includeSubfolders,
    tagIds: [...(filter.tagIds ?? [])].sort((a, b) => a - b),
    tagMatchMode: filter.tagMatchMode ?? 'any',
  }
}

export function hasAttributeAssetFilter(filter: AssetFilter): boolean {
  return (
    Boolean(filter.searchQuery?.trim()) ||
    filter.createdAtFrom !== undefined ||
    filter.createdAtTo !== undefined ||
    filter.type !== undefined ||
    (filter.aspectRatios?.length ?? 0) > 0 ||
    (filter.resolutionTiers?.length ?? 0) > 0 ||
    (filter.ratings?.length ?? 0) > 0 ||
    filter.reviewFlag !== undefined ||
    Boolean(filter.colorHex)
  )
}

export function hasActiveAssetFilter(filter: AssetFilter): boolean {
  return (
    Boolean(filter.folderId?.trim()) ||
    (filter.tagIds?.length ?? 0) > 0 ||
    hasAttributeAssetFilter(filter)
  )
}

export function toQueryAssetsFilters(
  filter: AssetFilter,
  includeSubfolders: boolean
): QueryAssetsFilters {
  return {
    folderId: filter.folderId ? Number(filter.folderId) : undefined,
    includeSubfolders,
    createdAtFrom: filter.createdAtFrom,
    createdAtTo: filter.createdAtTo,
    type: filter.type,
    aspectRatios: filter.aspectRatios,
    resolutionTiers: filter.resolutionTiers,
    search: filter.searchQuery,
    ratings: filter.ratings,
    reviewFlag: filter.reviewFlag,
    tagIds: filter.tagIds,
    tagMatchMode: filter.tagMatchMode,
    colorHexes: filter.colorHex ? [filter.colorHex] : undefined,
    colorDistance: filter.colorDistance,
  }
}
