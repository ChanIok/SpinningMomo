import { onBeforeUnmount, ref, shallowRef, watch, type Ref } from 'vue'
import {
  queryLayoutHeaders,
  queryLayoutIndices,
  type GalleryLayoutResult,
  type LayoutSectionHeader,
} from './galleryLayout'

export interface PooledVirtualCell {
  /** 稳定 DOM 槽位键（0 .. poolSize-1），v-for 按 slot 复用节点。 */
  slot: number
  /** false 表示空闲槽位（display: none 驻留池中，滚动热路径零 DOM 销毁）。 */
  active: boolean
  index: number
  x: number
  y: number
  w: number
  h: number
}

export interface UseGalleryVirtualViewportOptions {
  containerRef: Ref<HTMLElement | null>
  layout: Ref<GalleryLayoutResult>
  scrollMargin: Ref<number>
  viewportHeight: Ref<number>
  /** 查询结果集更换版本：结果集切换时重置槽位池，避免残留旧查询槽位。 */
  resetVersion: Ref<number>
  /** 每次视口范围同步后的回调，供 store.visibleRange 与预热层消费。 */
  onViewportSync?: (payload: {
    strictVisibleIndices: number[]
    renderIndices: number[]
    viewTop: number
    viewBottom: number
    scrollDir: 1 | -1
    isFastScrolling: boolean
  }) => void
}

// 正常滚动方向非对称 Overscan（像素上限 ∩ 总活跃槽位软预算，静止后由无 DOM 预热器补齐正 1 屏 + 反 0.5 屏）。
const NORMAL_FORWARD_MIN_PX = 240
const NORMAL_FORWARD_MAX_PX = 480
const NORMAL_FORWARD_RATIO = 0.45
const NORMAL_BACKWARD_MIN_PX = 160
const NORMAL_BACKWARD_MAX_PX = 280
const NORMAL_BACKWARD_RATIO = 0.25
// 避开 WebView2 / Chromium 在 ~180-200 张并发 <img> 处的加载/解码悬崖：屏内永远直出，仅压屏外 Overscan。
const SOFT_ACTIVE_SLOT_BUDGET = 175
const ROW_BUDGET_EDGE_MARGIN_RATIO = 0.95

// 高速甩动或单次跨屏瞬跳（|ΔscrollTop| >= 1 屏）期间，屏外 Overscan 收紧为 0/0，把 100% 并发通道留给屏内可见图。
const FAST_SCROLL_SPEED_PX_PER_SEC = 4500
const FAST_SCROLL_MIN_STREAK = 2
const FAST_SCROLL_EXIT_MS = 60

// 高水位槽位池滞回收缩参数：滚动热路径只扩不删，静止空闲后才温和裁剪尾部冗余槽位。
const POOL_TRIM_IDLE_MS = 600
const POOL_HYSTERESIS_RATIO = 1.35
const POOL_HYSTERESIS_MIN_SPARE = 24

function clamp(value: number, min: number, max: number): number {
  return Math.min(max, Math.max(min, value))
}

function createIdleCell(slot: number): PooledVirtualCell {
  return {
    slot,
    active: false,
    index: -1,
    x: 0,
    y: 0,
    w: 0,
    h: 0,
  }
}

/**
 * 自研虚拟视口 + 高水位滞回槽位池 + 方向/速度自适应屏外 Overscan：
 * - 滚动热路径只扩不删（多余槽位转 idle 隐藏），连续滚动零 DOM 创建/销毁；
 * - 优先分配低位槽位 ID，让活跃槽位自然聚拢在池前部，空闲时从池尾无闪烁裁剪；
 * - 屏内可见区永远零延迟直出，仅屏外 Overscan 按方向和速度收缩以省掉无效离屏解码。
 */
export function useGalleryVirtualViewport(options: UseGalleryVirtualViewportOptions) {
  const { containerRef, layout, scrollMargin, viewportHeight, resetVersion, onViewportSync } =
    options

  const scrollTop = ref(0)
  const scrollDir = ref<1 | -1>(1)
  const visibleCells = shallowRef<PooledVirtualCell[]>([])
  const visibleHeaders = shallowRef<LayoutSectionHeader[]>([])

  // 槽位池状态
  let poolSize = 0
  let slotByIndex = new Map<number, number>()
  let freeSlots: number[] = []
  let activeSlotCount = 0

  // 滚动速度估算状态（仅用于收缩屏外 Overscan）
  let lastScrollTop = 0
  let lastSpeedSampleTop = 0
  let lastSpeedSampleTime = 0
  let speedEma = 0
  let fastScrollStreak = 0
  let isFastScrolling = false
  let fastScrollExitTimer: number | null = null
  let poolTrimTimer: number | null = null
  let rafId: number | null = null

  function clearFastScrollTimer() {
    if (fastScrollExitTimer !== null) {
      window.clearTimeout(fastScrollExitTimer)
      fastScrollExitTimer = null
    }
  }

  function clearPoolTrimTimer() {
    if (poolTrimTimer !== null) {
      window.clearTimeout(poolTrimTimer)
      poolTrimTimer = null
    }
  }

  function resetSlotPool() {
    clearPoolTrimTimer()
    poolSize = 0
    slotByIndex = new Map()
    freeSlots = []
    activeSlotCount = 0
  }

  function allocateLowestFreeSlot(): number {
    if (freeSlots.length === 0) {
      return poolSize++
    }

    // 优先取最小槽位号，让活跃槽位自然靠前、空闲槽位自然留在尾部，便于无闪烁裁剪池尾。
    let minPos = 0
    let minSlot = freeSlots[0]!
    for (let i = 1; i < freeSlots.length; i += 1) {
      const candidate = freeSlots[i]!
      if (candidate < minSlot) {
        minSlot = candidate
        minPos = i
      }
    }
    const last = freeSlots.pop()!
    if (minPos < freeSlots.length) {
      freeSlots[minPos] = last
    }
    return minSlot
  }

  function getEffectiveViewportHeight(): number {
    if (viewportHeight.value > 0) {
      return viewportHeight.value
    }
    return containerRef.value?.clientHeight ?? 0
  }

  function computeOverscan(
    height: number,
    currentLayout: GalleryLayoutResult
  ): { top: number; bottom: number } {
    if (isFastScrolling) {
      return { top: 0, bottom: 0 }
    }

    const safeHeight = Math.max(0, height)
    const forwardPxCap = Math.round(
      clamp(safeHeight * NORMAL_FORWARD_RATIO, NORMAL_FORWARD_MIN_PX, NORMAL_FORWARD_MAX_PX)
    )
    const backwardPxCap = Math.round(
      clamp(safeHeight * NORMAL_BACKWARD_RATIO, NORMAL_BACKWARD_MIN_PX, NORMAL_BACKWARD_MAX_PX)
    )

    if (currentLayout.count <= 0 || currentLayout.totalHeight <= 0 || safeHeight <= 0) {
      return scrollDir.value >= 0
        ? { top: backwardPxCap, bottom: forwardPxCap }
        : { top: forwardPxCap, bottom: backwardPxCap }
    }

    // 使用布局稳态几何密度估算一屏张数与单行均摊卡片数，避免滚动过程中 Overscan 像素抖动。
    const cardsPerPx = currentLayout.count / currentLayout.totalHeight
    const rowCount = currentLayout.rowTops?.length ?? 0
    let avgCardsPerRow = 1
    let avgRowHeight = 1 / cardsPerPx

    if (rowCount > 0) {
      avgCardsPerRow = currentLayout.count / rowCount
      avgRowHeight = currentLayout.totalHeight / rowCount
    } else if (currentLayout.masonryCols && currentLayout.masonryCols.length > 0) {
      avgCardsPerRow = currentLayout.masonryCols.length
      avgRowHeight = avgCardsPerRow / cardsPerPx
    }

    const estVisibleCards = Math.min(currentLayout.count, cardsPerPx * safeHeight)
    const overscanCardBudget = Math.max(0, SOFT_ACTIVE_SLOT_BUDGET - estVisibleCards)
    // 按「整行」分配剩余槽位预算，避免反方向几十像素蹭进相邻整行导致实际槽位爆预算。
    const totalOverscanRows = Math.floor(overscanCardBudget / Math.max(1, avgCardsPerRow))

    let forwardRows = 0
    let backwardRows = 0
    if (totalOverscanRows === 1) {
      forwardRows = 1
    } else if (totalOverscanRows >= 2) {
      forwardRows = Math.ceil(totalOverscanRows * 0.65)
      backwardRows = totalOverscanRows - forwardRows
    }

    const forwardBudgetPx =
      forwardRows > 0 ? Math.round(forwardRows * avgRowHeight * ROW_BUDGET_EDGE_MARGIN_RATIO) : 0
    const backwardBudgetPx =
      backwardRows > 0 ? Math.round(backwardRows * avgRowHeight * ROW_BUDGET_EDGE_MARGIN_RATIO) : 0

    const forward = Math.min(forwardPxCap, forwardBudgetPx)
    const backward = Math.min(backwardPxCap, backwardBudgetPx)

    return scrollDir.value >= 0
      ? { top: backward, bottom: forward }
      : { top: forward, bottom: backward }
  }

  function trimTrailingIdleSlotsIfNeeded() {
    const targetCap = Math.max(
      Math.ceil(activeSlotCount * POOL_HYSTERESIS_RATIO),
      activeSlotCount + POOL_HYSTERESIS_MIN_SPARE
    )
    if (poolSize <= targetCap) {
      return
    }

    const currentCells = visibleCells.value
    let nextPoolSize = poolSize
    while (nextPoolSize > targetCap && !currentCells[nextPoolSize - 1]?.active) {
      nextPoolSize -= 1
    }

    if (nextPoolSize === poolSize) {
      return
    }

    poolSize = nextPoolSize
    freeSlots = freeSlots.filter((slot) => slot < nextPoolSize)
    visibleCells.value = currentCells.slice(0, nextPoolSize)
  }

  function schedulePoolTrim() {
    clearPoolTrimTimer()
    const targetCap = Math.max(
      Math.ceil(activeSlotCount * POOL_HYSTERESIS_RATIO),
      activeSlotCount + POOL_HYSTERESIS_MIN_SPARE
    )
    if (poolSize <= targetCap) {
      return
    }

    poolTrimTimer = window.setTimeout(() => {
      poolTrimTimer = null
      trimTrailingIdleSlotsIfNeeded()
    }, POOL_TRIM_IDLE_MS)
  }

  function updateScrollVelocity(nextTop: number, deltaPx: number) {
    const now = performance.now()
    const viewportH = getEffectiveViewportHeight()
    const isTeleportJump = viewportH > 0 && deltaPx >= viewportH

    if (isTeleportJump) {
      isFastScrolling = true
      fastScrollStreak = FAST_SCROLL_MIN_STREAK
    } else if (lastSpeedSampleTime > 0 && deltaPx > 0) {
      const dtMs = now - lastSpeedSampleTime
      if (dtMs >= 4 && dtMs <= 200) {
        const instantSpeed = (Math.abs(nextTop - lastSpeedSampleTop) * 1000) / dtMs
        speedEma = speedEma * 0.55 + instantSpeed * 0.45
        if (instantSpeed >= FAST_SCROLL_SPEED_PX_PER_SEC) {
          fastScrollStreak += 1
          if (
            fastScrollStreak >= FAST_SCROLL_MIN_STREAK &&
            speedEma >= FAST_SCROLL_SPEED_PX_PER_SEC
          ) {
            isFastScrolling = true
          }
        } else {
          fastScrollStreak = 0
        }
      } else if (dtMs > 200) {
        speedEma = 0
        fastScrollStreak = 0
      }
    }

    if (deltaPx > 0 || lastSpeedSampleTime === 0) {
      lastSpeedSampleTop = nextTop
      lastSpeedSampleTime = now
    }

    if (isFastScrolling && deltaPx > 0) {
      clearFastScrollTimer()
      fastScrollExitTimer = window.setTimeout(() => {
        fastScrollExitTimer = null
        isFastScrolling = false
        speedEma = 0
        fastScrollStreak = 0
        // 退出高速/跨屏瞬跳模式后补回常规屏外 Overscan（直接复用池中已有 idle 槽位，零 DOM 新建）。
        syncViewportNow()
      }, FAST_SCROLL_EXIT_MS)
    }
  }

  function syncViewportNow() {
    const currentLayout = layout.value
    const container = containerRef.value
    const currentScrollTop = container ? container.scrollTop : scrollTop.value
    const height = getEffectiveViewportHeight()

    if (currentScrollTop !== lastScrollTop) {
      scrollDir.value = currentScrollTop >= lastScrollTop ? 1 : -1
      lastScrollTop = currentScrollTop
    }
    scrollTop.value = currentScrollTop

    if (currentLayout.count === 0 || height <= 0) {
      activeSlotCount = 0
      if (visibleCells.value.length > 0) {
        resetSlotPool()
        visibleCells.value = []
      }
      if (visibleHeaders.value.length > 0) {
        visibleHeaders.value = []
      }
      onViewportSync?.({
        strictVisibleIndices: [],
        renderIndices: [],
        viewTop: 0,
        viewBottom: 0,
        scrollDir: scrollDir.value,
        isFastScrolling,
      })
      return
    }

    const margin = scrollMargin.value
    const viewTop = currentScrollTop - margin
    const viewBottom = viewTop + height
    const overscan = computeOverscan(height, currentLayout)
    const renderTop = Math.max(0, viewTop - overscan.top)
    const renderBottom = viewBottom + overscan.bottom

    const renderIndices = queryLayoutIndices(currentLayout, renderTop, renderBottom)
    const headers = queryLayoutHeaders(currentLayout, renderTop, renderBottom)

    // 1. 保留仍在渲染窗口内的槽位，归还滑出窗口的槽位到空闲栈（不销毁 DOM）。
    const nextSlotByIndex = new Map<number, number>()
    const newlyEnteringIndices: number[] = []

    for (let i = 0; i < renderIndices.length; i += 1) {
      const index = renderIndices[i]!
      const existingSlot = slotByIndex.get(index)
      if (existingSlot !== undefined) {
        nextSlotByIndex.set(index, existingSlot)
      } else {
        newlyEnteringIndices.push(index)
      }
    }

    slotByIndex.forEach((slot, index) => {
      if (!nextSlotByIndex.has(index)) {
        freeSlots.push(slot)
      }
    })

    // 2. 新进入的项优先复用最低位空闲槽位，不足时再扩容 poolSize。
    for (let i = 0; i < newlyEnteringIndices.length; i += 1) {
      const index = newlyEnteringIndices[i]!
      nextSlotByIndex.set(index, allocateLowestFreeSlot())
    }

    slotByIndex = nextSlotByIndex
    activeSlotCount = renderIndices.length

    // 3. 按固定下标 0 .. poolSize-1 构造槽位数组；未占用槽位保持 idle 对象复用引用以命中 v-memo。
    const prevCells = visibleCells.value
    const cells: PooledVirtualCell[] = new Array(poolSize)
    for (let slot = 0; slot < poolSize; slot += 1) {
      const prev = prevCells[slot]
      cells[slot] = prev && !prev.active ? prev : createIdleCell(slot)
    }

    const { xs, ys, ws, hs } = currentLayout
    const strictVisibleIndices: number[] = []

    for (let i = 0; i < renderIndices.length; i += 1) {
      const index = renderIndices[i]!
      const slot = nextSlotByIndex.get(index)!
      const y = ys[index]!
      const h = hs[index]!
      if (y + h > viewTop && y < viewBottom) {
        strictVisibleIndices.push(index)
      }
      cells[slot] = {
        slot,
        active: true,
        index,
        x: xs[index]!,
        y,
        w: ws[index]!,
        h,
      }
    }

    visibleCells.value = cells
    visibleHeaders.value = headers

    if (!isFastScrolling) {
      schedulePoolTrim()
    } else {
      clearPoolTrimTimer()
    }

    onViewportSync?.({
      strictVisibleIndices,
      renderIndices,
      viewTop,
      viewBottom,
      scrollDir: scrollDir.value,
      isFastScrolling,
    })
  }

  function scheduleViewportSync() {
    if (rafId !== null) {
      return
    }
    rafId = window.requestAnimationFrame(() => {
      rafId = null
      syncViewportNow()
    })
  }

  function handleScroll() {
    const container = containerRef.value
    if (container) {
      const nextTop = container.scrollTop
      const deltaPx = Math.abs(nextTop - lastScrollTop)
      if (nextTop !== lastScrollTop) {
        scrollDir.value = nextTop >= lastScrollTop ? 1 : -1
        lastScrollTop = nextTop
      }
      updateScrollVelocity(nextTop, deltaPx)
      scrollTop.value = nextTop
    }
    scheduleViewportSync()
  }

  function scrollToOffset(offset: number, scrollOptions?: { behavior?: 'auto' | 'smooth' }) {
    const container = containerRef.value
    if (!container) {
      return
    }
    const clamped = Math.max(0, offset)
    const prevTop = lastScrollTop
    if (scrollOptions?.behavior === 'smooth') {
      container.scrollTo({ top: clamped, behavior: 'smooth' })
    } else {
      container.scrollTop = clamped
    }
    const actualTop = container.scrollTop
    const deltaPx = Math.abs(actualTop - prevTop)
    if (actualTop !== prevTop) {
      scrollDir.value = actualTop >= prevTop ? 1 : -1
      lastScrollTop = actualTop
    }
    updateScrollVelocity(actualTop, deltaPx)
    syncViewportNow()
  }

  function scrollToIndex(index: number, align: 'auto' | 'start' = 'auto') {
    const container = containerRef.value
    const currentLayout = layout.value
    if (!container || index < 0 || index >= currentLayout.count) {
      return
    }

    const itemTop = scrollMargin.value + currentLayout.ys[index]!
    const itemHeight = currentLayout.hs[index]!
    const itemBottom = itemTop + itemHeight

    if (align === 'start') {
      scrollToOffset(itemTop)
      return
    }

    const viewTop = container.scrollTop
    const viewBottom = viewTop + container.clientHeight
    if (itemTop < viewTop) {
      scrollToOffset(itemTop)
    } else if (itemBottom > viewBottom) {
      scrollToOffset(Math.max(0, itemBottom - container.clientHeight))
    }
  }

  function getTopVisibleAssetIndex(): number {
    const container = containerRef.value
    const currentLayout = layout.value
    if (!container || currentLayout.count === 0) {
      return 0
    }

    const viewTop = container.scrollTop - scrollMargin.value
    const viewBottom = viewTop + Math.max(1, container.clientHeight)
    const visibleIndices = queryLayoutIndices(currentLayout, viewTop, viewBottom)
    if (visibleIndices.length === 0) {
      return 0
    }

    let minIndex = visibleIndices[0]!
    for (let i = 1; i < visibleIndices.length; i += 1) {
      if (visibleIndices[i]! < minIndex) {
        minIndex = visibleIndices[i]!
      }
    }
    return minIndex
  }

  const scrollbarVirtualizer = {
    getTotalSize: () => layout.value.totalHeight,
    scrollToOffset,
  }

  watch(resetVersion, () => {
    clearFastScrollTimer()
    isFastScrolling = false
    speedEma = 0
    fastScrollStreak = 0
    const currentTop = containerRef.value?.scrollTop ?? 0
    lastScrollTop = currentTop
    lastSpeedSampleTop = currentTop
    lastSpeedSampleTime = 0
    resetSlotPool()
  })

  watch([layout, scrollMargin, viewportHeight], () => {
    syncViewportNow()
  })

  onBeforeUnmount(() => {
    if (rafId !== null) {
      window.cancelAnimationFrame(rafId)
      rafId = null
    }
    clearFastScrollTimer()
    resetSlotPool()
  })

  return {
    scrollTop,
    scrollDir,
    visibleCells,
    visibleHeaders,
    scrollbarVirtualizer,
    handleScroll,
    syncViewportNow,
    scrollToOffset,
    scrollToIndex,
    getTopVisibleAssetIndex,
  }
}
