<script setup lang="ts">
import { computed, nextTick, onMounted, onUnmounted, ref, watch, type CSSProperties } from 'vue'
import { useElementSize } from '@vueuse/core'
import { galleryApi } from '../../api'
import { LIGHTBOX_MAX_ZOOM, LIGHTBOX_MIN_ZOOM } from '../../constants'
import { computeLightboxFitScale } from '../../composables/lightboxFit'
import { waitForLightboxImageReady } from '../../composables/lightboxDom'
import {
  draggingCompareAssetId,
  endCompareAssetDrag,
  hasCompareAssetDrag,
  readCompareAssetDragId,
} from '../../composables/useGalleryDragPayload'
import type { WebglRenderSlot } from '../../composables/lightboxWebglSurface'
import { useLightboxPhotoSession } from '../../composables/useLightboxPhotoSession'
import { useGalleryStore } from '../../store'
import type { Asset, LightboxCompareSide } from '../../types'
import { useI18n } from '@/composables/useI18n'

const FIT_MODE_SNAP_RATIO = 1.02
const ZOOM_STEP = 1.1
const DRAG_THRESHOLD = 4

const props = defineProps<{
  side: LightboxCompareSide
  asset: Asset | null
  isActive: boolean
  fitMode: 'contain' | 'actual'
  actualZoom: number
  rotationDegrees: number
  syncViewport: boolean
}>()

const emit = defineEmits<{
  activate: [side: LightboxCompareSide]
  'drop-asset': [side: LightboxCompareSide, assetId: number]
  'zoom-request': [
    payload: { side: LightboxCompareSide; factor: number; relX: number; relY: number },
  ]
  'toggle-actual-click': [payload: { side: LightboxCompareSide; relX: number; relY: number }]
  'pan-delta': [
    payload: {
      side: LightboxCompareSide
      deltaScrollX: number
      deltaScrollY: number
      independent: boolean
    },
  ]
  'frame-ready': [assetId: number]
  'context-menu-trigger': [side: LightboxCompareSide, event: MouseEvent]
}>()

const { t } = useI18n()
const store = useGalleryStore()
const session = useLightboxPhotoSession()

const paneRootRef = ref<HTMLElement | null>(null)
const viewportRef = ref<HTMLElement | null>(null)
const stageRef = ref<HTMLElement | null>(null)
const thumbnailImageRef = ref<HTMLImageElement | null>(null)
const fallbackImageRef = ref<HTMLImageElement | null>(null)

const { width: viewportWidth, height: viewportHeight } = useElementSize(viewportRef)
const viewportInnerWidth = computed(() => Math.max(viewportWidth.value, 1))
const viewportInnerHeight = computed(() => Math.max(viewportHeight.value, 1))

const dragOverDepth = ref(0)
const isDropTarget = computed(() => dragOverDepth.value > 0)
const isImmersive = computed(() => store.lightbox.isImmersive)
const isImmersiveFilmstripVisible = computed(
  () => isImmersive.value && store.lightbox.chromeVisible && store.lightbox.showFilmstrip
)
const isImmersiveChromeHidden = computed(() => isImmersive.value && !store.lightbox.chromeVisible)
const fallbackImgLoaded = ref(false)
const fallbackImgFailed = ref(false)
const thumbnailError = ref(false)
let disposed = false

// 鼠标拖拽状态
const activePointerId = ref<number | null>(null)
let dragStartX = 0
let dragStartY = 0
let lastPointerX = 0
let lastPointerY = 0
let dragMoved = false
let activatedOnCurrentPointerDown = false
let suppressStageClick = false
let suppressStageClickTimer: number | null = null
let zoomRenderToken = 0

const assetUrl = computed(() => (props.asset ? galleryApi.getAssetUrl(props.asset) : ''))
const thumbnailUrl = computed(() =>
  props.asset ? galleryApi.getThumbnailUrl(props.asset.hash) : ''
)

const imageWidth = computed(() => props.asset?.width || 0)
const imageHeight = computed(() => props.asset?.height || 0)
const hasImageDimensions = computed(() => imageWidth.value > 0 && imageHeight.value > 0)
const normalizedRotation = computed(() => ((props.rotationDegrees % 360) + 360) % 360)
const isQuarterTurn = computed(() => normalizedRotation.value % 180 !== 0)
const visualImageWidth = computed(() =>
  isQuarterTurn.value ? imageHeight.value : imageWidth.value
)
const visualImageHeight = computed(() =>
  isQuarterTurn.value ? imageWidth.value : imageHeight.value
)

const fitScale = computed(() =>
  computeLightboxFitScale(
    viewportInnerWidth.value,
    viewportInnerHeight.value,
    visualImageWidth.value,
    visualImageHeight.value
  )
)

const displayScale = computed(() =>
  props.fitMode === 'contain' ? fitScale.value : props.actualZoom
)

const renderWidth = computed(() =>
  hasImageDimensions.value
    ? Math.max(visualImageWidth.value * displayScale.value, 1)
    : viewportInnerWidth.value
)

const renderHeight = computed(() =>
  hasImageDimensions.value
    ? Math.max(visualImageHeight.value * displayScale.value, 1)
    : viewportInnerHeight.value
)

const canvasWidth = computed(() => Math.max(renderWidth.value, viewportInnerWidth.value))
const canvasHeight = computed(() => Math.max(renderHeight.value, viewportInnerHeight.value))

const canvasStyle = computed(() => ({
  width: `${canvasWidth.value}px`,
  height: `${canvasHeight.value}px`,
}))

const isPannable = computed(
  () =>
    props.fitMode === 'actual' &&
    (renderWidth.value > viewportInnerWidth.value || renderHeight.value > viewportInnerHeight.value)
)

const slotId = computed(() => (props.asset ? `compare:${props.side}:${props.asset.id}` : ''))

const hasWebglEntry = computed(() => {
  void session.cacheVersion.value
  return Boolean(
    props.asset && session.webglAvailable.value && session.hasReadyEntryForAsset(props.asset)
  )
})

const useFallbackImg = computed(() => {
  void session.cacheVersion.value
  if (!props.asset || !assetUrl.value) return false
  return !session.webglAvailable.value || session.hasAssetDecodeFailed(props.asset)
})

const isWebglPainted = computed(
  () =>
    Boolean(slotId.value) && hasWebglEntry.value && session.paintedSlotIds.value.has(slotId.value)
)

const originalLoaded = computed(
  () => isWebglPainted.value || (useFallbackImg.value && fallbackImgLoaded.value)
)

const imageError = computed(
  () => useFallbackImg.value && fallbackImgFailed.value && thumbnailError.value
)

const stageCursor = computed<CSSProperties['cursor']>(() => {
  if (!props.asset || imageError.value) return 'default'
  if (props.fitMode === 'contain') return props.isActive ? 'zoom-in' : 'pointer'
  if (isPannable.value) return activePointerId.value !== null ? 'grabbing' : 'grab'
  return 'zoom-out'
})

const stageStyle = computed<CSSProperties>(() => ({
  width: `${renderWidth.value}px`,
  height: `${renderHeight.value}px`,
  cursor: stageCursor.value,
}))

const imageLayerStyle = computed<CSSProperties>(() => {
  const layerW = hasImageDimensions.value
    ? Math.max(imageWidth.value * displayScale.value, 1)
    : renderWidth.value
  const layerH = hasImageDimensions.value
    ? Math.max(imageHeight.value * displayScale.value, 1)
    : renderHeight.value
  return {
    width: `${layerW}px`,
    height: `${layerH}px`,
    transform: `translate(-50%, -50%) rotate(${normalizedRotation.value}deg)`,
  }
})

function clamp(value: number, min: number, max: number): number {
  return Math.max(min, Math.min(max, value))
}

function clampZoom(scale: number): number {
  return clamp(scale, LIGHTBOX_MIN_ZOOM, LIGHTBOX_MAX_ZOOM)
}

function setViewportScroll(left: number, top: number) {
  const viewport = viewportRef.value
  if (!viewport) return
  const maxLeft = Math.max(viewport.scrollWidth - viewport.clientWidth, 0)
  const maxTop = Math.max(viewport.scrollHeight - viewport.clientHeight, 0)
  viewport.scrollLeft = clamp(left, 0, maxLeft)
  viewport.scrollTop = clamp(top, 0, maxTop)
  session.requestRender()
}

function syncViewportCenter() {
  const viewport = viewportRef.value
  if (!viewport) return
  if (props.fitMode === 'contain') {
    viewport.scrollLeft = 0
    viewport.scrollTop = 0
    session.requestRender()
    return
  }

  setViewportScroll(
    Math.max((canvasWidth.value - viewportInnerWidth.value) / 2, 0),
    Math.max((canvasHeight.value - viewportInnerHeight.value) / 2, 0)
  )
}

function getRelativePoint(clientX: number, clientY: number): { relX: number; relY: number } {
  const viewport = viewportRef.value
  if (!viewport) return { relX: 0.5, relY: 0.5 }
  const rect = viewport.getBoundingClientRect()
  if (rect.width <= 0 || rect.height <= 0) return { relX: 0.5, relY: 0.5 }
  return {
    relX: clamp((clientX - rect.left) / rect.width, 0, 1),
    relY: clamp((clientY - rect.top) / rect.height, 0, 1),
  }
}

function computeAnchorFromRelative(relX: number, relY: number, currentScale: number) {
  const viewport = viewportRef.value
  const stage = stageRef.value
  if (!viewport || !stage || currentScale <= 0 || !hasImageDimensions.value) {
    return null
  }
  const viewportRect = viewport.getBoundingClientRect()
  const stageRect = stage.getBoundingClientRect()
  const pointerX = clamp(relX * viewportRect.width, 0, viewportRect.width)
  const pointerY = clamp(relY * viewportRect.height, 0, viewportRect.height)
  const stageOffsetLeft = viewport.scrollLeft + (stageRect.left - viewportRect.left)
  const stageOffsetTop = viewport.scrollTop + (stageRect.top - viewportRect.top)
  return {
    pointerX,
    pointerY,
    imageX: clamp(
      (viewport.scrollLeft + pointerX - stageOffsetLeft) / currentScale,
      0,
      visualImageWidth.value
    ),
    imageY: clamp(
      (viewport.scrollTop + pointerY - stageOffsetTop) / currentScale,
      0,
      visualImageHeight.value
    ),
  }
}

async function restoreAnchor(
  anchor: { pointerX: number; pointerY: number; imageX: number; imageY: number },
  targetScale: number,
  token: number
) {
  await nextTick()
  if (disposed || token !== zoomRenderToken) return
  const viewport = viewportRef.value
  const stage = stageRef.value
  if (!viewport || !stage) return
  const viewportRect = viewport.getBoundingClientRect()
  const stageRect = stage.getBoundingClientRect()
  const stageOffsetLeft = viewport.scrollLeft + (stageRect.left - viewportRect.left)
  const stageOffsetTop = viewport.scrollTop + (stageRect.top - viewportRect.top)
  setViewportScroll(
    stageOffsetLeft + anchor.imageX * targetScale - anchor.pointerX,
    stageOffsetTop + anchor.imageY * targetScale - anchor.pointerY
  )
}

async function applyFitMode() {
  zoomRenderToken += 1
  store.setLightboxComparePaneFitMode(props.side, 'contain')
  await nextTick()
  syncViewportCenter()
}

async function applyScaleAtRelativePoint(
  targetScale: number,
  relX: number,
  relY: number,
  options: { snapToFit?: boolean } = {}
): Promise<boolean> {
  if (!props.asset || imageError.value || !hasImageDimensions.value) {
    return false
  }

  const snapToFit = options.snapToFit ?? true
  const clampedScale = clampZoom(targetScale)

  if (snapToFit && clampedScale <= fitScale.value * FIT_MODE_SNAP_RATIO) {
    await applyFitMode()
    return true
  }

  const anchor = computeAnchorFromRelative(relX, relY, displayScale.value)
  const token = ++zoomRenderToken
  store.setLightboxComparePaneFitMode(props.side, 'actual')
  store.setLightboxComparePaneZoom(props.side, clampedScale)

  if (!anchor) {
    await nextTick()
    if (!disposed && token === zoomRenderToken) {
      syncViewportCenter()
    }
    return false
  }

  await restoreAnchor(anchor, clampedScale, token)
  return false
}

async function applyActualSizeAtRelativePoint(relX: number, relY: number) {
  await applyScaleAtRelativePoint(1, relX, relY, { snapToFit: false })
}

function applyPanDelta(deltaScrollX: number, deltaScrollY: number) {
  const viewport = viewportRef.value
  if (!viewport || !isPannable.value) return
  setViewportScroll(viewport.scrollLeft + deltaScrollX, viewport.scrollTop + deltaScrollY)
}

function scheduleClickSuppression() {
  suppressStageClick = true
  if (suppressStageClickTimer !== null) {
    window.clearTimeout(suppressStageClickTimer)
  }
  suppressStageClickTimer = window.setTimeout(() => {
    suppressStageClick = false
    suppressStageClickTimer = null
  }, 300)
}

function clearClickSuppression() {
  suppressStageClick = false
  if (suppressStageClickTimer !== null) {
    window.clearTimeout(suppressStageClickTimer)
    suppressStageClickTimer = null
  }
}

function resetPointerState(pointerId?: number) {
  const id = pointerId ?? activePointerId.value
  if (id !== null && stageRef.value?.hasPointerCapture(id)) {
    stageRef.value.releasePointerCapture(id)
  }
  activePointerId.value = null
  dragMoved = false
}

function handlePanePointerDown(event: PointerEvent) {
  activatedOnCurrentPointerDown = false
  if (event.button === 0 && !props.isActive) {
    activatedOnCurrentPointerDown = true
    emit('activate', props.side)
  }
}

function handleStagePointerDown(event: PointerEvent) {
  if (event.button !== 0 || !isPannable.value || !viewportRef.value || !stageRef.value) {
    return
  }

  if (!props.isActive) {
    emit('activate', props.side)
  }

  activePointerId.value = event.pointerId
  dragStartX = event.clientX
  dragStartY = event.clientY
  lastPointerX = event.clientX
  lastPointerY = event.clientY
  dragMoved = false
  clearClickSuppression()
  stageRef.value.setPointerCapture(event.pointerId)
  event.preventDefault()
}

function handleStagePointerMove(event: PointerEvent) {
  if (activePointerId.value !== event.pointerId || !viewportRef.value) {
    return
  }

  const totalDx = event.clientX - dragStartX
  const totalDy = event.clientY - dragStartY
  if (!dragMoved && Math.hypot(totalDx, totalDy) >= DRAG_THRESHOLD) {
    dragMoved = true
  }

  const stepDx = event.clientX - lastPointerX
  const stepDy = event.clientY - lastPointerY
  lastPointerX = event.clientX
  lastPointerY = event.clientY

  const viewport = viewportRef.value
  const prevScrollLeft = viewport.scrollLeft
  const prevScrollTop = viewport.scrollTop
  setViewportScroll(prevScrollLeft - stepDx, prevScrollTop - stepDy)

  const actualDeltaX = viewport.scrollLeft - prevScrollLeft
  const actualDeltaY = viewport.scrollTop - prevScrollTop
  if (actualDeltaX !== 0 || actualDeltaY !== 0) {
    emit('pan-delta', {
      side: props.side,
      deltaScrollX: actualDeltaX,
      deltaScrollY: actualDeltaY,
      independent: event.altKey || event.shiftKey,
    })
  }
}

function handleStagePointerUp(event: PointerEvent) {
  if (activePointerId.value !== event.pointerId) return
  if (dragMoved) {
    scheduleClickSuppression()
  }
  resetPointerState(event.pointerId)
}

function handleStagePointerCancel(event: PointerEvent) {
  if (activePointerId.value !== event.pointerId) return
  if (dragMoved) {
    scheduleClickSuppression()
  }
  resetPointerState(event.pointerId)
}

function handleStageLostPointerCapture(event: PointerEvent) {
  if (activePointerId.value === event.pointerId) {
    resetPointerState()
  }
}

function handleStageClick(event: MouseEvent) {
  if (suppressStageClick) {
    clearClickSuppression()
    activatedOnCurrentPointerDown = false
    return
  }
  if (!props.asset || imageError.value) return

  // 此次点击刚把焦点切到本侧时只完成聚焦，避免用户想看另一侧详情或打星时意外放大画面。
  if (activatedOnCurrentPointerDown || !props.isActive) {
    activatedOnCurrentPointerDown = false
    if (!props.isActive) {
      emit('activate', props.side)
    }
    return
  }

  const { relX, relY } = getRelativePoint(event.clientX, event.clientY)
  emit('toggle-actual-click', { side: props.side, relX, relY })
}

function handleViewportWheel(event: WheelEvent) {
  if (!props.asset || imageError.value) return
  if (!event.ctrlKey && props.fitMode !== 'actual') {
    return
  }

  event.preventDefault()
  event.stopPropagation()

  if (event.deltaY === 0 || !hasImageDimensions.value || fitScale.value <= 0) {
    return
  }

  const factor = event.deltaY < 0 ? ZOOM_STEP : 1 / ZOOM_STEP
  const { relX, relY } = getRelativePoint(event.clientX, event.clientY)
  emit('zoom-request', { side: props.side, factor, relX, relY })
}

function handlePaneContextMenu(event: MouseEvent) {
  emit('context-menu-trigger', props.side, event)
}

function handleDragEnter(event: DragEvent) {
  if (!hasCompareAssetDrag(event)) return
  event.preventDefault()
  if (event.dataTransfer) {
    event.dataTransfer.dropEffect = 'move'
  }
  dragOverDepth.value += 1
}

function handleDragOver(event: DragEvent) {
  if (!hasCompareAssetDrag(event)) return
  event.preventDefault()
  if (event.dataTransfer) {
    event.dataTransfer.dropEffect = 'move'
  }
}

function handleDragLeave(event: DragEvent) {
  if (dragOverDepth.value <= 0) return
  if (!hasCompareAssetDrag(event)) {
    dragOverDepth.value = 0
    return
  }
  dragOverDepth.value = Math.max(0, dragOverDepth.value - 1)
}

function handleDrop(event: DragEvent) {
  dragOverDepth.value = 0
  if (!hasCompareAssetDrag(event)) return
  event.preventDefault()
  event.stopPropagation()

  const droppedAssetId = readCompareAssetDragId(event)
  endCompareAssetDrag()
  if (droppedAssetId !== null) {
    emit('drop-asset', props.side, droppedAssetId)
  }
}

watch(draggingCompareAssetId, (draggingAssetId) => {
  if (draggingAssetId === null) {
    dragOverDepth.value = 0
  }
})

function handleViewportScroll() {
  session.requestRender()
}

// 通知会话层当前槽位的缩放状态，驱动双图独立的 L2 满分辨率瓦片加载；
// 监听 assetUrl 以覆盖“同路径覆写（ID 不变、hash 变化）”场景。
watch(
  [() => props.asset?.id, assetUrl, () => props.fitMode, displayScale],
  () => {
    session.setCompareZoomState(
      props.side,
      props.asset,
      props.fitMode === 'actual',
      displayScale.value
    )
    session.requestRender()
  },
  { immediate: true }
)

watch(normalizedRotation, async () => {
  resetPointerState()
  await nextTick()
  syncViewportCenter()
  session.requestRender()
})

watch(
  [viewportWidth, viewportHeight],
  async () => {
    await nextTick()
    if (props.fitMode === 'contain') {
      syncViewportCenter()
    } else if (viewportRef.value) {
      setViewportScroll(viewportRef.value.scrollLeft, viewportRef.value.scrollTop)
    }
    session.requestRender()
  },
  { flush: 'post' }
)

let pendingCustomScroll: { assetId: number; left: number; top: number } | null = null
let frameReadyEmittedAssetId: number | null = null

function emitFrameReadyOnce(assetId: number) {
  if (frameReadyEmittedAssetId === assetId) return
  frameReadyEmittedAssetId = assetId
  emit('frame-ready', assetId)
}

function getScrollPosition(): { left: number; top: number } {
  const viewport = viewportRef.value
  return {
    left: viewport?.scrollLeft ?? 0,
    top: viewport?.scrollTop ?? 0,
  }
}

function setPendingScrollForAsset(assetId: number, left: number, top: number) {
  pendingCustomScroll = { assetId, left, top }
}

function alignViewportForAsset(assetId: number) {
  if (pendingCustomScroll && pendingCustomScroll.assetId === assetId) {
    const { left, top } = pendingCustomScroll
    pendingCustomScroll = null
    setViewportScroll(left, top)
    return
  }
  pendingCustomScroll = null
  syncViewportCenter()
}

// 切换槽位图片时对齐视口位置，并在缩略图、WebGL 原图、降级图或最终错误页任一先就绪时交接首帧。
watch(
  () => props.asset?.id,
  async (assetId) => {
    fallbackImgLoaded.value = false
    fallbackImgFailed.value = false
    thumbnailError.value = false
    frameReadyEmittedAssetId = null
    resetPointerState()

    if (!assetId) {
      pendingCustomScroll = null
      session.requestRender()
      return
    }

    await nextTick()
    if (disposed || props.asset?.id !== assetId) return

    alignViewportForAsset(assetId)

    if (hasWebglEntry.value) {
      session.surface.renderNow()
    }
    if (originalLoaded.value || imageError.value) {
      emitFrameReadyOnce(assetId)
      return
    }

    const thumb = thumbnailImageRef.value
    const ready = thumb ? await waitForLightboxImageReady(thumb) : false
    if (disposed || props.asset?.id !== assetId) return
    thumbnailError.value = !ready
    if (ready || originalLoaded.value || imageError.value) {
      emitFrameReadyOnce(assetId)
    }
  },
  { immediate: true, flush: 'post' }
)

watch([originalLoaded, imageError], ([loaded, failed]) => {
  const assetId = props.asset?.id
  if (!assetId || (!loaded && !failed)) return
  emitFrameReadyOnce(assetId)
})

watch(
  [useFallbackImg, assetUrl],
  async ([active, url]) => {
    fallbackImgLoaded.value = false
    fallbackImgFailed.value = false
    const assetId = props.asset?.id
    if (!active || !url || !assetId) return

    await nextTick()
    if (disposed || props.asset?.id !== assetId) return

    const ready = await waitForLightboxImageReady(fallbackImageRef.value)
    if (disposed || props.asset?.id !== assetId) return
    fallbackImgLoaded.value = ready
    fallbackImgFailed.value = !ready
  },
  { immediate: true, flush: 'post' }
)

function getWebglSlot(canvasRect: DOMRect): WebglRenderSlot | null {
  const asset = props.asset
  const stage = stageRef.value
  const viewport = viewportRef.value
  if (!asset || !stage || !viewport || imageError.value || useFallbackImg.value) {
    return null
  }

  const entry = session.getRenderEntryForAsset(asset)
  if (!entry) return null

  const stageRect = stage.getBoundingClientRect()
  const vpRect = viewport.getBoundingClientRect()

  return {
    id: slotId.value,
    entry,
    offsetX: stageRect.left - canvasRect.left,
    offsetY: stageRect.top - canvasRect.top,
    scale: displayScale.value,
    rotationDegrees: normalizedRotation.value,
    clipRect: {
      x: vpRect.left - canvasRect.left,
      y: vpRect.top - canvasRect.top,
      width: vpRect.width,
      height: vpRect.height,
    },
  }
}

onMounted(() => {
  viewportRef.value?.addEventListener('scroll', handleViewportScroll, { passive: true })
})

onUnmounted(() => {
  disposed = true
  clearClickSuppression()
  resetPointerState()
  viewportRef.value?.removeEventListener('scroll', handleViewportScroll)
  session.setCompareZoomState(props.side, null, false, 1)
})

defineExpose({
  getWebglSlot,
  getFitScale: () => fitScale.value,
  getDisplayScale: () => displayScale.value,
  getScrollPosition,
  setPendingScrollForAsset,
  syncViewportCenter,
  applyFitMode,
  applyScaleAtRelativePoint,
  applyActualSizeAtRelativePoint,
  applyPanDelta,
})
</script>

<template>
  <div
    ref="paneRootRef"
    class="relative h-full min-w-0 flex-1 overflow-hidden select-none"
    @pointerdown="handlePanePointerDown"
    @contextmenu.capture="handlePaneContextMenu"
    @dragenter="handleDragEnter"
    @dragover="handleDragOver"
    @dragleave="handleDragLeave"
    @drop="handleDrop"
  >
    <!-- 底层交互视口位于共享 WebGL2 画布（z-[15]）下方 -->
    <div
      ref="viewportRef"
      class="lightbox-compare-viewport absolute inset-0 z-10 h-full w-full overflow-auto"
      @wheel="handleViewportWheel"
    >
      <div class="box-border grid min-h-full min-w-full" :style="canvasStyle">
        <div
          v-if="asset"
          ref="stageRef"
          class="relative col-start-1 row-start-1 self-center justify-self-center select-none"
          :style="[stageStyle, imageError ? { visibility: 'hidden' } : undefined]"
          @click="handleStageClick"
          @pointerdown="handleStagePointerDown"
          @pointermove="handleStagePointerMove"
          @pointerup="handleStagePointerUp"
          @pointercancel="handleStagePointerCancel"
          @lostpointercapture="handleStageLostPointerCapture"
        >
          <img
            v-if="useFallbackImg && assetUrl"
            :key="`${asset.id}:${assetUrl}`"
            ref="fallbackImageRef"
            :src="assetUrl"
            :alt="asset.name"
            :style="[imageLayerStyle, { opacity: fallbackImgLoaded ? 1 : 0 }]"
            class="absolute top-1/2 left-1/2 max-w-none object-fill select-none"
            draggable="false"
            @dragstart.prevent
          />

          <img
            v-if="thumbnailUrl && !imageError"
            :key="asset.id"
            ref="thumbnailImageRef"
            :src="thumbnailUrl"
            :alt="asset.name"
            :style="[imageLayerStyle, originalLoaded ? { visibility: 'hidden' } : undefined]"
            class="absolute top-1/2 left-1/2 max-w-none object-fill select-none"
            draggable="false"
            @dragstart.prevent
          />
        </div>

        <div
          v-if="imageError"
          class="col-start-1 row-start-1 flex min-h-full min-w-full flex-col items-center justify-center text-muted-foreground"
        >
          <p class="text-sm">{{ t('gallery.lightbox.image.loadFailed') }}</p>
        </div>
      </div>
    </div>

    <!-- 底片栏拖拽落点高亮：平时隐藏，拖入时呈现内缩圆角虚线岛 -->
    <div
      v-if="isDropTarget"
      class="pointer-events-none absolute inset-3 z-20 rounded-md border-2 border-dashed border-primary/80 bg-primary/10 backdrop-blur-[2px] transition-all duration-150"
    />

    <!-- 焦点游标指示器：去外框化，以底部居中磨砂微胶囊 + 药丸滑条表达当前焦点 -->
    <div
      class="pointer-events-none absolute left-1/2 z-20 -translate-x-1/2 transition-all duration-300"
      :class="[
        isImmersiveFilmstripVisible ? 'bottom-28' : 'bottom-3',
        isImmersiveChromeHidden ? (isActive ? 'opacity-55' : 'opacity-0') : 'opacity-100',
      ]"
      aria-hidden="true"
    >
      <div
        class="flex items-center justify-center rounded-sm bg-background/80 px-1 py-1 shadow-sm transition-all duration-200"
      >
        <span
          class="h-1 rounded-sm transition-all duration-200"
          :class="isActive ? 'w-12 bg-primary' : 'w-3 bg-foreground/25'"
        />
      </div>
    </div>
  </div>
</template>

<style scoped>
.lightbox-compare-viewport {
  scrollbar-width: none;
  -ms-overflow-style: none;
}

.lightbox-compare-viewport::-webkit-scrollbar {
  display: none;
}
</style>
