import type {
  Asset,
  AspectRatioId,
  ResolutionTierId,
  AssetType,
  ReviewFlag,
  SortBy,
  SortOrder,
  Tag,
} from '../types'

// =========================
// Gallery API DTO (RPC types)
// =========================

// ============= 文件夹/标签/资产动作参数 =============

export interface UpdateFolderDisplayNameParams {
  id: number
  displayName: string
}

export interface CreateFolderParams {
  parentFolderId: number
  name: string
}

// 标签统计类型（仅 API 查询/展示用）
export interface TagStats {
  id: number
  name: string
  assetCount: number
}

export interface HomeStats {
  totalCount: number
  photoCount: number
  videoCount: number
  livePhotoCount: number
  totalSize: number
  todayAddedCount: number
}

// 创建标签参数
export interface CreateTagParams {
  name: string
  parentId?: number
  sortOrder?: number
}

// 更新标签参数
export interface UpdateTagParams {
  id: number
  name?: string
  parentId?: number
  sortOrder?: number
}

// 为资产添加标签参数
export interface AddTagsToAssetParams {
  assetId: number
  tagIds: number[]
}

export interface AddTagToAssetsParams {
  assetIds: number[]
  tagId: number
}

export interface RemoveTagFromAssetsParams {
  assetIds: number[]
  tagId: number
}

// 从资产移除标签参数
export interface RemoveTagsFromAssetParams {
  assetId: number
  tagIds: number[]
}

export interface UpdateAssetsReviewStateParams {
  assetIds: number[]
  rating?: number
  reviewFlag?: ReviewFlag
}

export interface MoveAssetsToFolderParams {
  ids: number[]
  targetFolderId: number
}

export interface UpdateAssetDescriptionParams {
  assetId: number
  description?: string
}

export interface UpdateAssetsDescriptionParams {
  assetIds: number[]
  description?: string
}

// 获取资产标签参数
export interface GetAssetTagsParams {
  assetId: number
}

// 资产标签关联类型
export interface AssetTag {
  assetId: number
  tagId: number
  createdAt: number
}

export interface AssetMainColor {
  r: number
  g: number
  b: number
  weight: number
}

export interface BatchSelectionSummary {
  selectedCount: number
  rating: number | null
  rejectedState: boolean | null
  description: string | null
  commonTags: Tag[]
}

// 忽略规则类型
export interface IgnoreRule {
  id: number
  folderId?: number
  rulePattern: string
  patternType: 'glob' | 'regex'
  ruleType: 'exclude' | 'include'
  isEnabled: boolean
  description?: string
  createdAt: number
  updatedAt: number
}

// 扫描时提交的忽略规则（对应后端 ScanIgnoreRule）
export interface ScanIgnoreRule {
  pattern: string
  patternType?: 'glob' | 'regex'
  ruleType?: 'exclude' | 'include'
  description?: string
}

// ============= API请求/响应类型 =============

// 查询响应数据（grid/list/masonry 时间线等共用）
export interface QueryAssetsResponseData {
  items: Asset[]
  totalCount: number
  currentPage: number
  perPage: number
  totalPages: number
  activeAssetIndex?: number
}

// 操作结果
export interface OperationResult {
  success: boolean
  message: string
  affectedCount?: number
  failedCount?: number
  notFoundCount?: number
  unchangedCount?: number
}

export interface PrepareDownloadResult {
  downloadUrl: string
  localDownloadUrl: string
  fileName: string
  failedCount: number
}

export type DeleteAssetsMode = 'recycle_where_possible' | 'permanent'

export interface DeleteAssetsParams {
  ids: number[]
  mode: DeleteAssetsMode
}

export interface DeleteAssetsResult extends OperationResult {
  recycleBinCount: number
  permanentCount: number
}

export interface MissingAssetItem {
  id: number
  name: string
  path: string
  hash?: string
  missingAt: number
}

export interface MissingAssetsResponse {
  items: MissingAssetItem[]
  totalCount: number
  reclaimableThumbnailCount: number
  reclaimableThumbnailBytes: number
}

export interface PurgeMissingAssetsParams {
  ids?: number[]
}

export interface PurgeMissingAssetsResult {
  success: boolean
  message: string
  deletedAssetCount: number
  skippedAssetCount: number
  deletedThumbnailCount: number
  releasedThumbnailBytes: number
  failedThumbnailCount: number
}

// 扫描参数
export interface ScanAssetsParams {
  directory: string
  supportedExtensions?: string[]
  ignoreRules?: ScanIgnoreRule[]
  forceReanalyze?: boolean
  rebuildThumbnails?: boolean
}

// 扫描结果
export interface ScanAssetsResult {
  totalFiles: number
  newItems: number
  updatedItems: number
  deletedItems: number
  errors: string[]
  scanDuration: string
}

export interface StartScanAssetsResult {
  taskId: string
}

export interface AssetReachability {
  exists: boolean
  readable: boolean
  path?: string
  reason?: string
}

// ============= 统一查询相关类型 =============

export interface DimensionFilterScope {
  folderId?: number
  includeSubfolders?: boolean
  tagIds?: number[]
  tagMatchMode?: 'any' | 'all'
}

export interface DimensionFilterOptions {
  aspectRatios: AspectRatioId[]
  resolutionTiers: ResolutionTierId[]
}

// 查询过滤器
export interface QueryAssetsFilters {
  folderId?: number
  includeSubfolders?: boolean
  month?: string // "2024-10" 格式
  year?: string // "2024" 格式
  createdAtFrom?: number
  createdAtTo?: number
  type?: AssetType // photo, video, live_photo
  aspectRatios?: AspectRatioId[]
  resolutionTiers?: ResolutionTierId[]
  search?: string // 搜索关键词
  ratings?: number[]
  reviewFlag?: ReviewFlag
  tagIds?: number[]
  tagMatchMode?: 'any' | 'all'
  colorHexes?: string[]
  colorMatchMode?: 'any' | 'all'
  colorDistance?: number
}

// 查询参数
export interface QueryAssetsParams {
  filters: QueryAssetsFilters
  sortBy?: SortBy
  sortOrder?: SortOrder
  activeAssetId?: number
  // 分页是可选的：传page就分页，不传就返回所有结果
  page?: number
  perPage?: number
}

// 查询响应（grid/list/masonry 时间线等共用）
export type QueryAssetsResponse = QueryAssetsResponseData

export interface AssetLayoutMetaItem {
  id: number
  type: AssetType
  width?: number
  height?: number
  hash?: string
  dominantColorHex?: string
  rating: number
  reviewFlag: ReviewFlag
}

export interface QueryAssetLayoutMetaParams {
  filters: QueryAssetsFilters
  sortBy?: SortBy
  sortOrder?: SortOrder
}

export interface QueryAssetLayoutMetaResponse {
  items: AssetLayoutMetaItem[]
  totalCount: number
}

// ============= 时间线相关类型 =============

export interface TimelineBucket {
  date: string // "2024-10-24" 格式
  month: string // "2024-10" 格式
  count: number // 该日期资产数量
}

export interface GetTimelineBucketsParams {
  folderId?: number
  includeSubfolders?: boolean
  sortOrder?: 'asc' | 'desc'
  activeAssetId?: number
  createdAtFrom?: number
  createdAtTo?: number
  type?: AssetType
  aspectRatios?: AspectRatioId[]
  resolutionTiers?: ResolutionTierId[]
  search?: string
  ratings?: number[]
  reviewFlag?: ReviewFlag
  tagIds?: number[]
  tagMatchMode?: 'any' | 'all'
  colorHexes?: string[]
  colorMatchMode?: 'any' | 'all'
  colorDistance?: number
}

export interface TimelineBucketsResponse {
  buckets: TimelineBucket[]
  totalCount: number // 所有匹配资产数量
  activeAssetIndex?: number
}

export interface GetAssetsByMonthParams {
  month: string // "2024-10" 格式
  folderId?: number
  includeSubfolders?: boolean
  sortOrder?: 'asc' | 'desc'
  createdAtFrom?: number
  createdAtTo?: number
  type?: AssetType
  aspectRatios?: AspectRatioId[]
  resolutionTiers?: ResolutionTierId[]
  search?: string
  ratings?: number[]
  reviewFlag?: ReviewFlag
  tagIds?: number[]
  tagMatchMode?: 'any' | 'all'
  colorHexes?: string[]
  colorMatchMode?: 'any' | 'all'
  colorDistance?: number
}

export interface GetAssetsByMonthResponse {
  month: string
  assets: Asset[]
  count: number
}
