<script setup lang="ts">
import { computed, nextTick, onBeforeUnmount, onMounted, ref, watch } from 'vue'
import { Play } from '@lucide/vue'
import { useI18n } from '@/composables/useI18n'
import { useGalleryStore } from '../../store'
import { getThumbnailUrl } from '../../api/urls'
import {
  useGallerySelection,
  useGalleryLightbox,
  useTimelineRail,
  useGalleryVirtualScrollMargin,
  useGalleryViewerSize,
} from '../../composables'
import { buildGalleryLayout, type GalleryCanvasMode } from '../../composables/galleryLayout'
import { useGalleryVirtualViewport } from '../../composables/useGalleryVirtualViewport'
import {
  vThumb,
  getCachedPlaceholderBackground,
  getCachedPlaceholderSolidColor,
} from '../../composables/thumbDirective'
import { useThumbnailPreloader } from '../../composables/useThumbnailPreloader'
import { useOriginalCardUpgrade } from '../../composables/useOriginalCardUpgrade'
import { prepareHero } from '../../composables/useHeroTransition'
import { useGalleryDragPayload } from '../../composables/useGalleryDragPayload'
import MediaStatusChips from '../asset/MediaStatusChips.vue'
import GalleryScrollbarRail from '../shell/GalleryScrollbarRail.vue'
import GalleryHeroHeader from '../shell/GalleryHeroHeader.vue'
import GalleryTimelineHeader from '../shell/GalleryTimelineHeader.vue'
import {
  isGalleryScrollRecent,
  isGalleryTouchContextMenu,
  isGalleryTouchInput,
  markGalleryScroll,
  normalizeGalleryInputType,
  shouldOpenAssetOnTap,
  type GalleryInputType,
} from '../../input'
import type { ReviewFlag, Tag } from '../../types'

const props = withDefaults(
  defineProps<{
    mode: GalleryCanvasMode
    toolbarHeight?: number
    initialAnchorIndex?: number
  }>(),
  {
    toolbarHeight: 0,
  }
)

const store = useGalleryStore()
const gallerySelection = useGallerySelection()
const galleryLightbox = useGalleryLightbox()
const { prepareAssetDrag } = useGalleryDragPayload()
const { locale } = useI18n()

const scrollContainerRef = ref<HTMLElement | null>(null)
const heroHeaderRef = ref<HTMLElement | null>(null)
const scrollContentRef = ref<HTMLElement | null>(null)

const gap = computed(() => store.cardGap)
const targetSize = computed(() => store.getEffectiveViewSize())
const toolbarHeight = computed(() => props.toolbarHeight)
const isMultiSelectMode = computed(() => store.selection.mode === 'multi-select')
const isCompactWindow = computed(() => store.isCompactWindow)
const cardCornerClass = computed(() => store.cardCornerClass)
const showRatingBadge = computed(() => store.view.showRatingBadge)
const showTagBadges = computed(() => store.view.showTagBadges)
const showDyeCodeBadge = computed(() => store.view.showDyeCodeBadge)
const enableHoverScale = computed(() => !store.isCompactWindow)

const { scrollMargin } = useGalleryVirtualScrollMargin(
  scrollContainerRef,
  heroHeaderRef,
  toolbarHeight
)
const { width: containerWidth, height: containerHeight } = useGalleryViewerSize(scrollContainerRef)

// 布局只依赖几何版本号与排版参数；审片评分等原地更新不会触发几何重算。
const layout = computed(() => {
  void store.layoutGeometryVersion
  return buildGalleryLayout({
    mode: props.mode,
    items: store.layoutMetaItems,
    contentWidth: Math.max(0, containerWidth.value),
    targetSize: targetSize.value,
    gap: gap.value,
    timelineBuckets: store.timelineBuckets,
    dateGrouping: store.view.dateGrouping,
    isDateGroupingEnabled: store.isDateGroupingEnabled,
    isCompactWindow: store.isCompactWindow,
  })
})

const preloader = useThumbnailPreloader({
  layout,
  items: computed(() => store.layoutMetaItems),
})

const viewport = useGalleryVirtualViewport({
  containerRef: scrollContainerRef,
  layout,
  scrollMargin,
  viewportHeight: containerHeight,
  resetVersion: computed(() => store.queryResultVersion),
  onViewportSync({
    strictVisibleIndices,
    renderIndices,
    viewTop,
    viewBottom,
    scrollDir,
    isFastScrolling,
  }) {
    if (strictVisibleIndices.length === 0) {
      store.setVisibleRange(undefined, undefined)
    } else {
      let minIndex = strictVisibleIndices[0]!
      let maxIndex = minIndex
      for (let i = 1; i < strictVisibleIndices.length; i += 1) {
        const index = strictVisibleIndices[i]!
        if (index < minIndex) minIndex = index
        if (index > maxIndex) maxIndex = index
      }
      store.setVisibleRange(minIndex, maxIndex)
    }

    if (!isFastScrolling) {
      preloader.scheduleFromViewport({
        renderIndices,
        viewTop,
        viewBottom,
        scrollDir,
      })
    }
  },
})

const originalUpgrade = useOriginalCardUpgrade({
  containerRef: scrollContainerRef,
  visibleCells: viewport.visibleCells,
  scrollMargin,
  enabled: computed(() => store.view.useOriginalImagesForCards),
})

interface RenderCell {
  slot: number
  active: boolean
  index: number
  id: number
  x: number
  y: number
  w: number
  h: number
  thumbUrl: string
  placeholderBg: string
  placeholderSolid: string
  isVideo: boolean
  selected: boolean
  rating: number
  reviewFlag: ReviewFlag
  hasDyeCode: boolean
  tags: Tag[]
  tagsKey: string
  hasStatusChips: boolean
}

const EMPTY_TAGS: Tag[] = []

function createIdleRenderCell(slot: number): RenderCell {
  return {
    slot,
    active: false,
    index: -1,
    id: -1,
    x: 0,
    y: 0,
    w: 0,
    h: 0,
    thumbUrl: '',
    placeholderBg: '',
    placeholderSolid: '',
    isVideo: false,
    selected: false,
    rating: 0,
    reviewFlag: 'none',
    hasDyeCode: false,
    tags: EMPTY_TAGS,
    tagsKey: '',
    hasStatusChips: false,
  }
}

// 仅为池中槽位构造轻量渲染对象：idle 槽位隐藏驻留零销毁，配合 v-memo 跳过未变化槽位。
const renderCells = computed<RenderCell[]>(() => {
  void store.layoutVisualVersion
  void store.dyeCodeVersion
  void store.assetTagsVersion

  const cells = viewport.visibleCells.value
  const metaItems = store.layoutMetaItems
  const selectedIds = store.selection.selectedIds
  const showSelection = !store.isCompactWindow || store.selection.mode === 'multi-select'
  const ratingEnabled = showRatingBadge.value
  const tagsEnabled = showTagBadges.value
  const dyeEnabled = showDyeCodeBadge.value
  const dyeIds = store.dyeCodeAssetIds
  const tagsById = store.assetTagsById

  const result: RenderCell[] = new Array(cells.length)
  for (let i = 0; i < cells.length; i += 1) {
    const cell = cells[i]!
    if (!cell.active) {
      result[i] = createIdleRenderCell(cell.slot)
      continue
    }

    const meta = metaItems[cell.index]
    if (!meta) {
      result[i] = createIdleRenderCell(cell.slot)
      continue
    }

    const selected = showSelection && selectedIds.has(meta.id)
    const hasDyeCode = dyeEnabled && dyeIds.has(meta.id)
    const tags = tagsEnabled ? (tagsById.get(meta.id) ?? EMPTY_TAGS) : EMPTY_TAGS
    const tagsKey = tags.length > 0 ? tags.map((t) => t.id).join(',') : ''
    const hasStatusChips =
      (ratingEnabled && meta.rating > 0) ||
      hasDyeCode ||
      tags.length > 0 ||
      meta.reviewFlag === 'rejected'

    result[i] = {
      slot: cell.slot,
      active: true,
      index: cell.index,
      id: meta.id,
      x: cell.x,
      y: cell.y,
      w: cell.w,
      h: cell.h,
      thumbUrl: getThumbnailUrl(meta.hash),
      placeholderBg: getCachedPlaceholderBackground(meta.dominantColorHex),
      placeholderSolid: getCachedPlaceholderSolidColor(meta.dominantColorHex),
      isVideo: meta.type === 'video',
      selected,
      rating: meta.rating,
      reviewFlag: meta.reviewFlag,
      hasDyeCode,
      tags,
      tagsKey,
      hasStatusChips,
    }
  }

  return result
})

const { markers: railMarkers, labels: railLabels } = useTimelineRail({
  isTimelineMode: computed(() => store.isTimelineMode),
  buckets: computed(() => store.timelineBuckets),
  locale,
  getOffsetByAssetIndex(assetIndex) {
    const currentLayout = layout.value
    if (assetIndex < 0 || assetIndex >= currentLayout.count) {
      return undefined
    }
    return scrollMargin.value + currentLayout.ys[assetIndex]!
  },
})

// 模式切换或窄间距切换前保留顶部锚点，布局重算后回到原素材位置，避免画面跳动。
let pendingAnchorRestore: number | undefined

watch(
  [() => props.mode, () => store.view.useNarrowCardSpacing],
  () => {
    const topIndex = viewport.getTopVisibleAssetIndex()
    if (topIndex > 0 && topIndex < store.totalCount) {
      pendingAnchorRestore = topIndex
      void nextTick().then(() => {
        if (pendingAnchorRestore !== undefined) {
          const anchor = pendingAnchorRestore
          pendingAnchorRestore = undefined
          viewport.scrollToIndex(anchor, 'start')
        }
      })
    }
  },
  { flush: 'sync' }
)

watch(
  () => store.queryResultVersion,
  () => {
    preloader.clear()
    originalUpgrade.clearAllDisplayedOriginals()
  }
)

onMounted(async () => {
  await nextTick()
  viewport.syncViewportNow()
  if (props.initialAnchorIndex !== undefined && props.initialAnchorIndex > 0) {
    viewport.scrollToIndex(props.initialAnchorIndex, 'start')
  }
})

// ============= 滚动处理 =============

function handleScroll(event: Event) {
  const target = event.target as HTMLElement
  markGalleryScroll()
  preloader.markScrolling()
  originalUpgrade.markScrolling()
  viewport.handleScroll()
  if (store.isCompactWindow) {
    store.handleCompactScroll(target.scrollTop)
  }
}

// ============= 容器级事件委托（单卡片 0 事件监听器） =============

const LONG_PRESS_DELAY = 500
const LONG_PRESS_MOVE_THRESHOLD = 16
let longPressTimer: ReturnType<typeof setTimeout> | null = null
let longPressStartPoint: { x: number; y: number } | null = null
let longPressTriggered = false
let longPressBlocked = false
let lastInputType: GalleryInputType = 'mouse'

function cancelLongPress() {
  if (longPressTimer !== null) {
    clearTimeout(longPressTimer)
    longPressTimer = null
  }
  longPressStartPoint = null
}

function resolveCardFromTarget(target: EventTarget | null) {
  if (!(target instanceof Element)) {
    return null
  }
  const slotEl = target.closest<HTMLElement>('[data-index]')
  if (!slotEl) {
    return null
  }
  const index = Number(slotEl.dataset.index)
  if (!Number.isInteger(index) || index < 0) {
    return null
  }
  const meta = store.getLayoutMetaAt(index)
  if (!meta) {
    return null
  }
  return { index, meta, slotEl }
}

function openAssetLightbox(index: number, slotEl: HTMLElement, inputType: GalleryInputType) {
  const meta = store.getLayoutMetaAt(index)
  const cardEl = slotEl.querySelector<HTMLElement>('[data-asset-card]')
  if (cardEl && meta) {
    const rect = cardEl.getBoundingClientRect()
    prepareHero(rect, getThumbnailUrl(meta.hash), meta.width ?? 1, meta.height ?? 1)
  }

  void galleryLightbox.openLightbox(index, inputType)
}

function handleCanvasPointerDown(event: PointerEvent) {
  if (event.isPrimary === false) {
    return
  }

  lastInputType = normalizeGalleryInputType(event.pointerType)
  if (!isGalleryTouchInput(lastInputType)) {
    longPressTriggered = false
    longPressBlocked = false
    cancelLongPress()
    return
  }

  if (lastInputType === 'pen' && event.button !== 0) {
    return
  }

  const resolved = resolveCardFromTarget(event.target)
  if (!resolved) {
    return
  }

  longPressTriggered = false
  cancelLongPress()
  longPressBlocked = isGalleryScrollRecent()
  if (longPressBlocked) {
    return
  }

  longPressStartPoint = { x: event.clientX, y: event.clientY }
  const { index, meta } = resolved
  longPressTimer = setTimeout(() => {
    longPressTimer = null
    if (longPressBlocked || longPressStartPoint === null || isGalleryScrollRecent()) {
      longPressBlocked = true
      return
    }

    longPressTriggered = true
    navigator.vibrate?.(10)
    if (store.selection.mode === 'multi-select') {
      return
    }
    if (!store.isCompactWindow) {
      void gallerySelection.selectOnlyIndex(index)
      return
    }
    gallerySelection.enterMultiSelectMode(meta, index)
  }, LONG_PRESS_DELAY)
}

function handleCanvasPointerMove(event: PointerEvent) {
  if (!longPressStartPoint || longPressTriggered || longPressBlocked) {
    return
  }

  const distance = Math.hypot(
    event.clientX - longPressStartPoint.x,
    event.clientY - longPressStartPoint.y
  )
  if (distance > LONG_PRESS_MOVE_THRESHOLD) {
    longPressBlocked = true
    cancelLongPress()
  }
}

function handleCanvasPointerUp() {
  cancelLongPress()
  longPressBlocked = false
}

function handleCanvasClick(event: MouseEvent) {
  const resolved = resolveCardFromTarget(event.target)
  if (!resolved) {
    return
  }

  if (longPressTriggered) {
    longPressTriggered = false
    event.preventDefault()
    event.stopPropagation()
    return
  }

  const inputType: GalleryInputType = event.detail === 0 ? 'keyboard' : lastInputType
  const { index, meta, slotEl } = resolved

  if (store.selection.mode === 'multi-select') {
    void gallerySelection.toggleIndex(index)
    return
  }

  if (shouldOpenAssetOnTap(store.isCompactWindow, inputType)) {
    openAssetLightbox(index, slotEl, inputType)
    return
  }

  void gallerySelection.handleAssetClick(meta, event, index)
}

function handleCanvasDoubleClick(event: MouseEvent) {
  const resolved = resolveCardFromTarget(event.target)
  if (!resolved) {
    return
  }

  if (store.isCompactWindow && isGalleryTouchInput(lastInputType)) {
    return
  }

  openAssetLightbox(resolved.index, resolved.slotEl, lastInputType)
}

async function handleCanvasContextMenu(event: MouseEvent) {
  const resolved = resolveCardFromTarget(event.target)
  if (!resolved) {
    // 空白区域交由外层 GalleryViewer 打开背景菜单。
    return
  }

  event.preventDefault()
  event.stopPropagation()
  const isLongPressGesture = longPressStartPoint !== null || longPressTriggered
  if (isGalleryTouchContextMenu(event, lastInputType) || isLongPressGesture) {
    return
  }

  await gallerySelection.prepareContextMenuForIndex(resolved.index)
  store.openContextMenuForAsset(event)
}

function handleCanvasDragStart(event: DragEvent) {
  const resolved = resolveCardFromTarget(event.target)
  if (!resolved) {
    return
  }

  if (lastInputType !== 'mouse') {
    event.preventDefault()
    return
  }

  prepareAssetDrag(event, resolved.meta.id)
}

onBeforeUnmount(() => {
  cancelLongPress()
})

// ============= 对外暴露接口（与 ListView / GalleryContent 对齐） =============

function scrollToIndex(index: number, align: 'auto' | 'start' = 'auto') {
  viewport.scrollToIndex(index, align)
}

function getCardRect(index: number): DOMRect | null {
  const container = scrollContainerRef.value
  if (!container) {
    return null
  }

  const card = container.querySelector<HTMLElement>(`[data-index="${index}"] [data-asset-card]`)
  return card?.getBoundingClientRect() ?? null
}

function getTopVisibleAssetIndex(): number {
  return viewport.getTopVisibleAssetIndex()
}

defineExpose({ scrollToIndex, getCardRect, getTopVisibleAssetIndex })
</script>

<template>
  <div class="relative flex h-full">
    <div
      ref="scrollContainerRef"
      :class="[
        isCompactWindow ? 'px-0 pt-[var(--gallery-toolbar-height)]' : 'px-4 py-2 sm:pr-2',
        isMultiSelectMode || isCompactWindow
          ? 'pb-[calc(max(var(--app-bottom-inset),var(--gallery-action-bar-height))+0.5rem)]'
          : '',
      ]"
      class="hide-scrollbar flex-1 overflow-auto"
      @scroll.passive="handleScroll"
      @click="handleCanvasClick"
      @dblclick="handleCanvasDoubleClick"
      @pointerdown="handleCanvasPointerDown"
      @pointermove="handleCanvasPointerMove"
      @pointerup="handleCanvasPointerUp"
      @pointercancel="handleCanvasPointerUp"
      @pointerleave="handleCanvasPointerUp"
      @contextmenu="handleCanvasContextMenu"
      @dragstart="handleCanvasDragStart"
    >
      <div ref="scrollContentRef">
        <div ref="heroHeaderRef">
          <GalleryHeroHeader />
        </div>
        <div class="pb-3">
          <div
            class="gallery-virtual-inner relative w-full"
            :style="{ height: `${layout.totalHeight}px` }"
          >
            <!-- 日期分组标题（按可见窗口二分裁剪） -->
            <div
              v-for="header in viewport.visibleHeaders.value"
              :key="header.key"
              class="gallery-section-header absolute top-0 left-0 w-full"
              :style="{
                height: `${header.height}px`,
                transform: `translate3d(0, ${header.y}px, 0)`,
              }"
            >
              <GalleryTimelineHeader
                :kind="header.kind"
                :date="header.date"
                :month="header.month"
                :count="header.count"
                :compact="isCompactWindow"
                :is-multi-select="isMultiSelectMode"
                :start-index="header.startIndex"
                :end-index="header.endIndex"
                :is-all-selected="
                  gallerySelection.isRangeAllSelected(header.startIndex, header.endIndex)
                "
                @select-group="
                  gallerySelection.toggleRangeSelection($event.startIndex, $event.endIndex)
                "
              />
            </div>

            <!-- 高水位槽位池卡片：key = slot，idle 槽位 display:none 零销毁，v-memo 跳过未变化槽位 -->
            <div
              v-for="cell in renderCells"
              :key="cell.slot"
              v-memo="[
                cell.active,
                cell.id,
                cell.x,
                cell.y,
                cell.w,
                cell.h,
                cell.thumbUrl,
                cell.selected,
                cell.rating,
                cell.reviewFlag,
                cell.hasDyeCode,
                cell.tagsKey,
                showRatingBadge,
                showTagBadges,
                cardCornerClass,
                isCompactWindow,
              ]"
              :data-index="cell.active ? cell.index : undefined"
              class="gallery-slot-cell absolute top-0 left-0"
              :style="
                cell.active
                  ? {
                      transform: `translate3d(${cell.x}px, ${cell.y}px, 0)`,
                      width: `${cell.w}px`,
                      height: `${cell.h}px`,
                    }
                  : { display: 'none' }
              "
            >
              <div
                data-asset-card
                draggable="true"
                class="group relative h-full w-full overflow-hidden select-none [--asset-placeholder-alpha:0.7] dark:[--asset-placeholder-alpha:0.76]"
                :class="cardCornerClass"
                :style="{
                  touchAction: 'pan-y',
                  backgroundColor: cell.placeholderBg,
                  '--cell-error-bg': cell.placeholderSolid,
                }"
              >
                <div
                  :ref="
                    (el) =>
                      originalUpgrade.syncSlotElement(cell.slot, cell.id, el as HTMLElement | null)
                  "
                  v-thumb="cell.thumbUrl"
                  :data-asset-id="cell.active ? cell.id : undefined"
                  data-asset-thumbnail
                  class="thumb-stage relative h-full w-full"
                >
                  <!-- 常驻缩略图层：v-thumb 直写 src 与 data-thumb，零 Vue 响应式重渲染 -->
                  <img
                    data-thumb-img
                    alt=""
                    decoding="async"
                    draggable="false"
                    class="thumb-img pointer-events-none h-full w-full object-cover"
                    :class="{
                      'transition-transform duration-200 group-hover:scale-105': enableHoverScale,
                    }"
                  />

                  <!-- 常驻原图覆盖层：仅在大卡片静止增强时由 useOriginalCardUpgrade 写入 -->
                  <img
                    data-original-img
                    alt=""
                    decoding="async"
                    draggable="false"
                    class="original-img pointer-events-none absolute inset-0 h-full w-full object-cover"
                    :class="{
                      'transition-transform duration-200 group-hover:scale-105': enableHoverScale,
                    }"
                  />
                </div>

                <!-- 选中遮罩与内描边：位于媒体层之上，保留槽位 contain: strict 隔离且不被失败占位遮挡 -->
                <div
                  v-if="cell.selected"
                  data-selection-mask
                  class="pointer-events-none absolute inset-0 bg-black/20 inset-ring-primary"
                  :class="[cardCornerClass, isCompactWindow ? 'inset-ring-2' : 'inset-ring-4']"
                />

                <div
                  v-if="cell.isVideo"
                  class="pointer-events-none absolute flex items-center justify-center rounded-full border border-white/20 bg-black/55 text-white shadow-sm backdrop-blur-sm"
                  :class="
                    isCompactWindow ? 'bottom-1.5 left-1.5 h-6 w-6' : 'bottom-2.5 left-2.5 h-8 w-8'
                  "
                >
                  <Play
                    class="ml-0.5 fill-current"
                    :class="isCompactWindow ? 'h-3 w-3' : 'h-4 w-4'"
                  />
                </div>

                <MediaStatusChips
                  v-if="cell.hasStatusChips"
                  :rating="cell.rating"
                  :review-flag="cell.reviewFlag"
                  :dense="isCompactWindow"
                  :show-rating="showRatingBadge"
                  :has-dye-code="cell.hasDyeCode"
                  :show-tags="showTagBadges"
                  :tags="cell.tags"
                />

                <div
                  v-if="cell.selected"
                  data-selection-indicator
                  class="pointer-events-none absolute flex items-center justify-center rounded-full bg-primary text-primary-foreground shadow-sm"
                  :class="
                    isCompactWindow ? 'top-1.5 right-1.5 h-5 w-5' : 'top-2.5 right-2.5 h-6 w-6'
                  "
                >
                  <svg
                    class="h-4 w-4"
                    :class="isCompactWindow && 'h-3 w-3'"
                    fill="currentColor"
                    viewBox="0 0 20 20"
                  >
                    <path
                      fill-rule="evenodd"
                      d="M16.707 5.293a1 1 0 010 1.414l-8 8a1 1 0 01-1.414 0l-4-4a1 1 0 011.414-1.414L8 12.586l7.293-7.293a1 1 0 011.414 0z"
                      clip-rule="evenodd"
                    />
                  </svg>
                </div>
              </div>
            </div>
          </div>
        </div>
      </div>
    </div>

    <GalleryScrollbarRail
      :container-height="containerHeight"
      :scroll-top="viewport.scrollTop.value"
      :viewport-height="containerHeight"
      :scroll-container="scrollContainerRef"
      :content-element="scrollContentRef"
      :virtualizer="viewport.scrollbarVirtualizer"
      :markers="railMarkers"
      :labels="railLabels"
    />
  </div>
</template>

<style scoped>
.hide-scrollbar::-webkit-scrollbar {
  display: none;
}

.hide-scrollbar {
  scrollbar-width: none;
}

.gallery-virtual-inner {
  contain: size style;
  overflow-anchor: none;
}

.gallery-section-header {
  contain: layout style paint;
}

.gallery-slot-cell {
  contain: strict;
}

.thumb-stage .thumb-img,
.thumb-stage .original-img {
  opacity: 0;
  visibility: hidden;
}

.thumb-stage[data-thumb='1'] .thumb-img {
  opacity: 1;
  visibility: visible;
}

.thumb-stage[data-original='1'] .original-img {
  opacity: 1;
  visibility: visible;
}

.thumb-stage[data-thumb-error='1']::after {
  content: '加载失败';
  position: absolute;
  inset: 0;
  display: flex;
  align-items: center;
  justify-content: center;
  background-color: var(--cell-error-bg);
  color: rgb(255 255 255 / 0.88);
  font-size: 12px;
  font-weight: 500;
  pointer-events: none;
}
</style>
