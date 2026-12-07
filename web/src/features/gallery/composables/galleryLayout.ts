import type { AssetLayoutMetaItem, DateGrouping, TimelineBucket } from '../types'
import {
  buildTimelineSections,
  getTimelineHeaderDescriptors,
  getTimelineHeaderHeight,
  hasCompleteTimelineBuckets,
  type TimelineHeaderDescriptor,
  type TimelineHeaderKind,
} from './timelineLayout'

export type GalleryCanvasMode = 'grid' | 'adaptive' | 'masonry'

export interface LayoutSectionHeader {
  key: string
  kind: TimelineHeaderKind
  y: number
  height: number
  date?: string
  month: string
  count: number
  startIndex: number
  endIndex: number
}

export interface MasonryColumnIndex {
  indices: Int32Array
  ys: Float32Array
  bottoms: Float32Array
}

export interface GalleryLayoutResult {
  mode: GalleryCanvasMode
  count: number
  width: number
  totalHeight: number
  // 扁平几何坐标数组（Struct-of-Arrays），零逐项对象分配开销。
  xs: Float32Array
  ys: Float32Array
  ws: Float32Array
  hs: Float32Array
  // 行式空间索引（grid / adaptive 使用）
  rowTops?: Float32Array
  rowBottoms?: Float32Array
  rowStarts?: Int32Array
  rowCounts?: Int32Array
  // 列式空间索引（masonry 使用，每列按 y 严格单调递增）
  masonryCols?: MasonryColumnIndex[]
  headers: LayoutSectionHeader[]
}

export interface BuildGalleryLayoutOptions {
  mode: GalleryCanvasMode
  items: readonly AssetLayoutMetaItem[]
  contentWidth: number
  targetSize: number
  gap: number
  timelineBuckets: readonly TimelineBucket[]
  dateGrouping: DateGrouping
  isDateGroupingEnabled: boolean
  isCompactWindow: boolean
}

const EMPTY_F32 = new Float32Array(0)
const BOTTOM_PADDING_PX = 16

export function createEmptyGalleryLayout(mode: GalleryCanvasMode): GalleryLayoutResult {
  return {
    mode,
    count: 0,
    width: 0,
    totalHeight: 0,
    xs: EMPTY_F32,
    ys: EMPTY_F32,
    ws: EMPTY_F32,
    hs: EMPTY_F32,
    headers: [],
  }
}

function normalizeAspectRatio(item: AssetLayoutMetaItem | undefined): number {
  if (!item?.width || !item?.height || item.width <= 0 || item.height <= 0) {
    return 1
  }
  return Math.max(0.25, Math.min(4, item.width / item.height))
}

function computeColumnCount(contentWidth: number, targetSize: number, gap: number): number {
  return Math.max(1, Math.floor((contentWidth + gap) / (targetSize + gap)))
}

function buildSectionHeader(
  descriptor: TimelineHeaderDescriptor,
  y: number,
  height: number
): LayoutSectionHeader {
  const key =
    descriptor.kind === 'day'
      ? `day:${descriptor.date ?? ''}:${descriptor.startIndex}`
      : `month:${descriptor.month}:${descriptor.startIndex}`

  return {
    key,
    kind: descriptor.kind,
    y,
    height,
    date: descriptor.date,
    month: descriptor.month,
    count: descriptor.count,
    startIndex: descriptor.startIndex,
    endIndex: descriptor.endIndex,
  }
}

function resolveActiveSections(options: BuildGalleryLayoutOptions) {
  const { items, timelineBuckets, dateGrouping, isDateGroupingEnabled } = options
  if (
    !isDateGroupingEnabled ||
    timelineBuckets.length === 0 ||
    !hasCompleteTimelineBuckets(timelineBuckets as TimelineBucket[], items.length)
  ) {
    return []
  }

  return buildTimelineSections(timelineBuckets as TimelineBucket[], dateGrouping, items.length)
}

function buildGridLayout(options: BuildGalleryLayoutOptions): GalleryLayoutResult {
  const { items, contentWidth, targetSize, gap, dateGrouping, isCompactWindow } = options
  const count = items.length
  const safeWidth = Math.max(1, Math.floor(contentWidth))
  const columns = computeColumnCount(safeWidth, targetSize, gap)
  const totalGap = Math.max(0, columns - 1) * gap
  const exactCardSize = Math.max(1, (safeWidth - totalGap) / columns)
  const rowHeight = Math.max(1, Math.round(exactCardSize))

  // 预计算每列的整数起点和宽度，末列吸收取整误差，保证整行对齐且无亚像素缝隙。
  const colXs = new Float32Array(columns)
  const colWs = new Float32Array(columns)
  for (let col = 0; col < columns; col += 1) {
    const left = Math.round(col * (exactCardSize + gap))
    const right =
      col === columns - 1 ? safeWidth : Math.round((col + 1) * (exactCardSize + gap)) - gap
    colXs[col] = left
    colWs[col] = Math.max(1, right - left)
  }

  const xs = new Float32Array(count)
  const ys = new Float32Array(count)
  const ws = new Float32Array(count)
  const hs = new Float32Array(count)

  const rowTopsList: number[] = []
  const rowBottomsList: number[] = []
  const rowStartsList: number[] = []
  const rowCountsList: number[] = []
  const headers: LayoutSectionHeader[] = []
  const headerHeight = getTimelineHeaderHeight(isCompactWindow)

  let currentY = 0

  const layoutRange = (startIndex: number, endIndex: number) => {
    for (let rowStart = startIndex; rowStart < endIndex; rowStart += columns) {
      const rowCount = Math.min(columns, endIndex - rowStart)
      const rowTop = currentY
      const rowBottom = rowTop + rowHeight

      rowTopsList.push(rowTop)
      rowBottomsList.push(rowBottom)
      rowStartsList.push(rowStart)
      rowCountsList.push(rowCount)

      for (let col = 0; col < rowCount; col += 1) {
        const index = rowStart + col
        xs[index] = colXs[col]!
        ys[index] = rowTop
        ws[index] = colWs[col]!
        hs[index] = rowHeight
      }

      currentY = rowBottom + gap
    }
  }

  const sections = resolveActiveSections(options)
  if (sections.length > 0) {
    for (const section of sections) {
      for (const descriptor of getTimelineHeaderDescriptors(section, dateGrouping)) {
        headers.push(buildSectionHeader(descriptor, currentY, headerHeight))
        currentY += headerHeight + gap
      }
      layoutRange(section.startIndex, section.endIndex)
    }
  } else {
    layoutRange(0, count)
  }

  const totalHeight = currentY > 0 ? Math.max(0, currentY - gap) + BOTTOM_PADDING_PX : 0

  return {
    mode: 'grid',
    count,
    width: safeWidth,
    totalHeight,
    xs,
    ys,
    ws,
    hs,
    rowTops: Float32Array.from(rowTopsList),
    rowBottoms: Float32Array.from(rowBottomsList),
    rowStarts: Int32Array.from(rowStartsList),
    rowCounts: Int32Array.from(rowCountsList),
    headers,
  }
}

function buildAdaptiveLayout(options: BuildGalleryLayoutOptions): GalleryLayoutResult {
  const { items, contentWidth, targetSize, gap, dateGrouping, isCompactWindow } = options
  const count = items.length
  const safeWidth = Math.max(1, Math.floor(contentWidth))
  const maxRowHeight = Math.max(1, targetSize)

  const xs = new Float32Array(count)
  const ys = new Float32Array(count)
  const ws = new Float32Array(count)
  const hs = new Float32Array(count)

  const rowTopsList: number[] = []
  const rowBottomsList: number[] = []
  const rowStartsList: number[] = []
  const rowCountsList: number[] = []
  const headers: LayoutSectionHeader[] = []
  const headerHeight = getTimelineHeaderHeight(isCompactWindow)

  let currentY = 0
  let rowStart = 0
  let rowCount = 0
  let aspectSum = 0
  const rowAspects: number[] = []

  const finalizeRow = (justify: boolean) => {
    if (rowCount === 0) {
      return
    }

    const totalGap = Math.max(0, rowCount - 1) * gap
    const availableWidth = Math.max(1, safeWidth - totalGap)
    const fittedHeight = Math.max(1, availableWidth / aspectSum)
    const rowHeight = Math.max(
      1,
      Math.round(justify ? fittedHeight : Math.min(maxRowHeight, fittedHeight))
    )

    const rowTop = currentY
    const rowBottom = rowTop + rowHeight
    rowTopsList.push(rowTop)
    rowBottomsList.push(rowBottom)
    rowStartsList.push(rowStart)
    rowCountsList.push(rowCount)

    let currentX = 0
    let remainingWidth = availableWidth
    for (let offset = 0; offset < rowCount; offset += 1) {
      const index = rowStart + offset
      const aspectRatio = rowAspects[offset]!
      const remainingItems = rowCount - offset
      let width = Math.max(1, Math.round(aspectRatio * rowHeight))

      if (justify && offset === rowCount - 1) {
        width = Math.max(1, remainingWidth)
      } else if (justify) {
        width = Math.min(Math.max(1, remainingWidth - (remainingItems - 1)), width)
      }

      xs[index] = currentX
      ys[index] = rowTop
      ws[index] = width
      hs[index] = rowHeight

      currentX += width + gap
      remainingWidth -= width
    }

    currentY = rowBottom + gap
    rowCount = 0
    aspectSum = 0
    rowAspects.length = 0
  }

  const appendAsset = (index: number) => {
    if (rowCount === 0) {
      rowStart = index
    }
    const aspectRatio = normalizeAspectRatio(items[index])
    rowAspects.push(aspectRatio)
    rowCount += 1
    aspectSum += aspectRatio

    const totalGap = Math.max(0, rowCount - 1) * gap
    if (aspectSum * maxRowHeight + totalGap >= safeWidth) {
      finalizeRow(true)
    }
  }

  const sections = resolveActiveSections(options)
  if (sections.length > 0) {
    for (const section of sections) {
      for (const descriptor of getTimelineHeaderDescriptors(section, dateGrouping)) {
        headers.push(buildSectionHeader(descriptor, currentY, headerHeight))
        currentY += headerHeight + gap
      }
      for (let index = section.startIndex; index < section.endIndex; index += 1) {
        appendAsset(index)
      }
      // 分组边界强制收束当前行，下一组从新行开始。
      finalizeRow(false)
    }
  } else {
    for (let index = 0; index < count; index += 1) {
      appendAsset(index)
    }
    finalizeRow(false)
  }

  const totalHeight = currentY > 0 ? Math.max(0, currentY - gap) + BOTTOM_PADDING_PX : 0

  return {
    mode: 'adaptive',
    count,
    width: safeWidth,
    totalHeight,
    xs,
    ys,
    ws,
    hs,
    rowTops: Float32Array.from(rowTopsList),
    rowBottoms: Float32Array.from(rowBottomsList),
    rowStarts: Int32Array.from(rowStartsList),
    rowCounts: Int32Array.from(rowCountsList),
    headers,
  }
}

function buildMasonryLayout(options: BuildGalleryLayoutOptions): GalleryLayoutResult {
  const { items, contentWidth, targetSize, gap, dateGrouping, isCompactWindow } = options
  const count = items.length
  const safeWidth = Math.max(1, Math.floor(contentWidth))
  const columns = computeColumnCount(safeWidth, targetSize, gap)
  const totalGap = Math.max(0, columns - 1) * gap
  const exactColWidth = Math.max(1, (safeWidth - totalGap) / columns)

  const colXs = new Float32Array(columns)
  const colWs = new Float32Array(columns)
  for (let col = 0; col < columns; col += 1) {
    const left = Math.round(col * (exactColWidth + gap))
    const right =
      col === columns - 1 ? safeWidth : Math.round((col + 1) * (exactColWidth + gap)) - gap
    colXs[col] = left
    colWs[col] = Math.max(1, right - left)
  }

  const xs = new Float32Array(count)
  const ys = new Float32Array(count)
  const ws = new Float32Array(count)
  const hs = new Float32Array(count)

  const colHeights = new Float32Array(columns)
  const colIndices: number[][] = Array.from({ length: columns }, () => [])
  const colYs: number[][] = Array.from({ length: columns }, () => [])
  const colBottoms: number[][] = Array.from({ length: columns }, () => [])
  const headers: LayoutSectionHeader[] = []
  const headerHeight = getTimelineHeaderHeight(isCompactWindow)

  let currentY = 0

  const layoutRange = (startIndex: number, endIndex: number) => {
    // 每个分组从同一水平基线开始排布，确保各列 y/bottom 跨分组严格单调递增。
    colHeights.fill(currentY)

    for (let index = startIndex; index < endIndex; index += 1) {
      let targetCol = 0
      let minHeight = colHeights[0]!
      for (let col = 1; col < columns; col += 1) {
        if (colHeights[col]! < minHeight) {
          minHeight = colHeights[col]!
          targetCol = col
        }
      }

      const item = items[index]
      const width = colWs[targetCol]!
      const height =
        item?.width && item?.height && item.width > 0 && item.height > 0
          ? Math.max(1, Math.round((width * item.height) / item.width))
          : Math.max(1, Math.round(width))

      const top = minHeight
      const bottom = top + height

      xs[index] = colXs[targetCol]!
      ys[index] = top
      ws[index] = width
      hs[index] = height

      colIndices[targetCol]!.push(index)
      colYs[targetCol]!.push(top)
      colBottoms[targetCol]!.push(bottom)
      colHeights[targetCol] = bottom + gap
    }

    let maxColHeight = currentY
    for (let col = 0; col < columns; col += 1) {
      if (colHeights[col]! > maxColHeight) {
        maxColHeight = colHeights[col]!
      }
    }
    currentY = maxColHeight
  }

  const sections = resolveActiveSections(options)
  if (sections.length > 0) {
    for (const section of sections) {
      for (const descriptor of getTimelineHeaderDescriptors(section, dateGrouping)) {
        headers.push(buildSectionHeader(descriptor, currentY, headerHeight))
        currentY += headerHeight + gap
      }
      layoutRange(section.startIndex, section.endIndex)
    }
  } else {
    layoutRange(0, count)
  }

  const totalHeight = currentY > 0 ? Math.max(0, currentY - gap) + BOTTOM_PADDING_PX : 0

  return {
    mode: 'masonry',
    count,
    width: safeWidth,
    totalHeight,
    xs,
    ys,
    ws,
    hs,
    masonryCols: colIndices.map((indices, col) => ({
      indices: Int32Array.from(indices),
      ys: Float32Array.from(colYs[col]!),
      bottoms: Float32Array.from(colBottoms[col]!),
    })),
    headers,
  }
}

export function buildGalleryLayout(options: BuildGalleryLayoutOptions): GalleryLayoutResult {
  if (options.items.length === 0 || options.contentWidth <= 0 || options.targetSize <= 0) {
    return createEmptyGalleryLayout(options.mode)
  }

  if (options.mode === 'grid') {
    return buildGridLayout(options)
  }
  if (options.mode === 'masonry') {
    return buildMasonryLayout(options)
  }
  return buildAdaptiveLayout(options)
}

/** 二分查找第一个满足 arr[idx] > target 的位置（用于定位首个底部穿过 topY 的行/项）。 */
function upperBoundFloat32(arr: Float32Array, target: number): number {
  let low = 0
  let high = arr.length
  while (low < high) {
    const mid = (low + high) >>> 1
    if (arr[mid]! <= target) {
      low = mid + 1
    } else {
      high = mid
    }
  }
  return low
}

/** O(log N) 查询纵坐标与 [topY, bottomY) 相交的全部资产索引。 */
export function queryLayoutIndices(
  layout: GalleryLayoutResult,
  topY: number,
  bottomY: number
): number[] {
  if (layout.count === 0 || bottomY <= topY) {
    return []
  }

  if (layout.rowTops && layout.rowBottoms && layout.rowStarts && layout.rowCounts) {
    const rowCount = layout.rowTops.length
    if (rowCount === 0) {
      return []
    }

    const firstRow = upperBoundFloat32(layout.rowBottoms, topY)
    const result: number[] = []
    for (let row = firstRow; row < rowCount && layout.rowTops[row]! < bottomY; row += 1) {
      const start = layout.rowStarts[row]!
      const end = start + layout.rowCounts[row]!
      for (let index = start; index < end; index += 1) {
        result.push(index)
      }
    }
    return result
  }

  if (layout.masonryCols) {
    const result: number[] = []
    for (const col of layout.masonryCols) {
      const len = col.indices.length
      if (len === 0) {
        continue
      }
      const first = upperBoundFloat32(col.bottoms, topY)
      for (let pos = first; pos < len && col.ys[pos]! < bottomY; pos += 1) {
        result.push(col.indices[pos]!)
      }
    }
    return result
  }

  return []
}

/** O(log H) 查询纵坐标与 [topY, bottomY) 相交的日期分组标题。 */
export function queryLayoutHeaders(
  layout: GalleryLayoutResult,
  topY: number,
  bottomY: number
): LayoutSectionHeader[] {
  const headers = layout.headers
  if (headers.length === 0 || bottomY <= topY) {
    return []
  }

  let low = 0
  let high = headers.length
  while (low < high) {
    const mid = (low + high) >>> 1
    const header = headers[mid]!
    if (header.y + header.height <= topY) {
      low = mid + 1
    } else {
      high = mid
    }
  }

  const result: LayoutSectionHeader[] = []
  for (let i = low; i < headers.length; i += 1) {
    const header = headers[i]!
    if (header.y >= bottomY) {
      break
    }
    result.push(header)
  }
  return result
}
