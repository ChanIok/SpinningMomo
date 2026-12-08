// Gallery模块类型定义 - Vue版本
// 基于 React 版本，去掉 React 特定的 Props 类型

import type { GalleryInputType } from './input'
import type { AspectRatioId, ResolutionTierId } from './dimensionFilters'
export type { AspectRatioId, ResolutionTierId } from './dimensionFilters'

// ============= 核心数据类型 =============

export interface Asset {
  id: number
  name: string
  path: string
  type: AssetType // photo, video, live_photo, unknown
  dominantColorHex?: string
  rating: number
  reviewFlag: ReviewFlag

  // 基本信息
  width?: number
  height?: number
  size?: number // 文件大小（字节）
  mimeType?: string
  hash?: string
  rootId?: number
  relativePath?: string
  folderId?: number
  description?: string
  extension?: string

  // 时间信息（统一使用时间戳）
  fileCreatedAt?: number
  fileModifiedAt?: number
  createdAt: number
  updatedAt: number
}

// 资产类型枚举
export type AssetType = 'photo' | 'video' | 'live_photo' | 'unknown'

export type ReviewFlag = 'none' | 'picked' | 'rejected'

// 文件夹类型
export interface Folder {
  id: number
  path: string
  parentId?: number
  name: string
  displayName?: string
  coverAssetId?: number
  sortOrder: number
  isHidden: boolean
  createdAt: number
  updatedAt: number
}

// 文件夹树节点类型（用于侧边栏导航）
export interface FolderTreeNode {
  id: number
  path: string
  parentId?: number
  name: string
  displayName?: string
  coverAssetId?: number
  sortOrder: number
  isHidden: boolean
  createdAt: number
  updatedAt: number
  isNetwork: boolean
  assetCount: number // 包含所有子文件夹的 assets 总数
  children: FolderTreeNode[]
}

// 标签类型
export interface Tag {
  id: number
  name: string
  parentId?: number
  sortOrder: number
  createdAt: number
  updatedAt: number
}

// 标签树节点类型（用于侧边栏导航）
export interface TagTreeNode {
  id: number
  name: string
  parentId?: number
  sortOrder: number
  createdAt: number
  updatedAt: number
  assetCount: number // 包含所有子标签的 assets 总数
  children: TagTreeNode[]
}

export type {
  // 资产动作/标签动作参数（RPC DTO）
  CreateFolderParams,
  UpdateFolderDisplayNameParams,
  CreateTagParams,
  UpdateTagParams,
  AddTagsToAssetParams,
  AddTagToAssetsParams,
  RemoveTagFromAssetsParams,
  RemoveTagsFromAssetParams,
  UpdateAssetsReviewStateParams,
  MoveAssetsToFolderParams,
  UpdateAssetDescriptionParams,
  UpdateAssetsDescriptionParams,
  GetAssetTagsParams,
  BatchSelectionSummary,
  // 统计/展示数据（仅由 API 返回）
  TagStats,
  HomeStats,
  // 颜色/关联数据
  AssetMainColor,
  AssetTag,
  // 扫描忽略规则（用于扫描对话框）
  IgnoreRule,
  ScanIgnoreRule,
} from './api/dto'

// ============= 视图配置类型 =============

// 视图模式
export type ViewMode = 'masonry' | 'grid' | 'list' | 'adaptive'

// 日期分组仅影响网格类视图的视觉布局，不改变资产实体和分页索引。
export type DateGrouping = 'none' | 'month' | 'day'

// 排序选项
export type SortBy = 'createdAt' | 'name' | 'size' | 'resolution' | 'colorSimilarity'
export type SortOrder = 'asc' | 'desc'

// 筛选器
export interface AssetFilter {
  type?: AssetType // photo, video, live_photo, unknown
  aspectRatios?: AspectRatioId[]
  resolutionTiers?: ResolutionTierId[]
  searchQuery?: string
  folderId?: string
  createdAtFrom?: number
  createdAtTo?: number // 结束日期的下一天 00:00，查询时使用半开区间
  ratings?: number[]
  reviewFlag?: ReviewFlag
  tagIds?: number[]
  tagMatchMode?: 'any' | 'all'
  colorHex?: string
  colorDistance?: number
}

export type {
  // 扫描/可达性
  OperationResult,
  PrepareDownloadResult,
  MissingAssetItem,
  MissingAssetsResponse,
  PurgeMissingAssetsParams,
  PurgeMissingAssetsResult,
  ScanAssetsParams,
  ScanAssetsResult,
  StartScanAssetsResult,
  AssetReachability,
  // 查询（timeline / grid / adaptive 共用过滤器语义）
  QueryAssetsFilters,
  QueryAssetsParams,
  QueryAssetsResponse,
  AssetLayoutMetaItem,
  QueryAssetLayoutMetaParams,
  QueryAssetLayoutMetaResponse,
  // 时间线日期桶与月份筛选
  TimelineBucket,
  GetTimelineBucketsParams,
  TimelineBucketsResponse,
  GetAssetsByMonthParams,
  GetAssetsByMonthResponse,
} from './api/dto'

// ============= UI状态类型 =============

// 图库选择模式；browse 保持单项/Ctrl/Shift 选择语义，multi-select 由触摸长按进入。
export type GalleryInteractionMode = 'browse' | 'multi-select'

// 选择状态
export interface SelectionState {
  mode: GalleryInteractionMode
  selectedIds: Set<number>
  anchorIndex?: number
  activeIndex?: number
  activeAssetId?: number
}

export type LightboxViewMode = 'single' | 'compare'
export type LightboxCompareSide = 'left' | 'right'

export interface LightboxComparePaneState {
  assetId?: number
  index?: number
  zoom: number
  fitMode: 'contain' | 'actual'
  rotationDegrees: number
}

export interface LightboxCompareState {
  activeSide: LightboxCompareSide
  syncViewport: boolean
  left: LightboxComparePaneState
  right: LightboxComparePaneState
}

// Lightbox状态
export interface LightboxState {
  isOpen: boolean
  /** 关闭动画阶段：为 true 时仍可认为灯箱打开，但 gallery 层已开始淡入 */
  isClosing: boolean
  /** 记录本次灯箱由哪种输入打开，用于保持触摸操作入口的一致性 */
  inputType: GalleryInputType
  /** 暗房查看模式：单图浏览或桌面端双图精比 */
  mode: LightboxViewMode
  /** 沉浸模式：仅当前应用内容区内 Teleport + 固定层铺满视口，不调用系统/浏览器全屏 */
  isImmersive: boolean
  /** 暗房 chrome 显隐：触摸点按或桌面边缘唤出的临时界面状态，不改变沉浸模式 */
  chromeVisible: boolean
  /** 用户主动选择的底片栏状态；沉浸模式隐藏 chrome 时不修改该偏好 */
  showFilmstrip: boolean
  zoom: number
  fitMode: 'contain' | 'cover' | 'actual'
  rotationDegrees: number
  compare: LightboxCompareState
}

// 侧边栏状态
export interface SidebarState {
  isOpen: boolean
}

// 详情面板焦点状态
export type DetailsPanelFocus =
  | { type: 'none' }
  | { type: 'folder'; folderId: number }
  | { type: 'tag'; tagId: number }
  | { type: 'asset'; assetId: number }
  | { type: 'batch' }

// ============= 错误类型 =============

export interface AssetError {
  code: string
  message: string
  details?: unknown
}

// 自定义错误类
export class GalleryError extends Error {
  code: string
  details?: unknown

  constructor(code: string, message: string, details?: unknown) {
    super(message)
    this.name = 'GalleryError'
    this.code = code
    this.details = details
  }
}
