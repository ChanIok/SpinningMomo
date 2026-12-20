<script setup lang="ts">
import { computed, nextTick, onMounted, onUnmounted, ref, watch } from 'vue'
import { useElementSize } from '@vueuse/core'
import { useGalleryLightbox } from '../../composables'
import type { WebglRenderSlot } from '../../composables/lightboxWebglSurface'
import { useLightboxPhotoSession } from '../../composables/useLightboxPhotoSession'
import { useGalleryStore } from '../../store'
import type { LightboxCompareSide } from '../../types'
import LightboxComparePane from './LightboxComparePane.vue'

const ZOOM_STEP = 1.1
const ACTUAL_SIZE_EPSILON = 0.001

interface ComparePaneExposed {
  getWebglSlot: (canvasRect: DOMRect) => WebglRenderSlot | null
  getFitScale: () => number
  getDisplayScale: () => number
  getScrollPosition: () => { left: number; top: number }
  setPendingScrollForAsset: (assetId: number, left: number, top: number) => void
  syncViewportCenter: () => void
  applyFitMode: () => Promise<void>
  applyScaleAtRelativePoint: (
    targetScale: number,
    relX: number,
    relY: number,
    options?: { snapToFit?: boolean }
  ) => Promise<boolean>
  applyActualSizeAtRelativePoint: (relX: number, relY: number) => Promise<void>
  applyPanDelta: (deltaScrollX: number, deltaScrollY: number) => void
}

const props = defineProps<{
  immersive: boolean
}>()

const emit = defineEmits<{
  'preview-ready': [assetId: number]
  'pane-context-menu': [side: LightboxCompareSide, event: MouseEvent]
}>()

const store = useGalleryStore()
const lightbox = useGalleryLightbox()
const photoSession = useLightboxPhotoSession()

const rootRef = ref<HTMLElement | null>(null)
const leftPaneRef = ref<ComparePaneExposed | null>(null)
const rightPaneRef = ref<ComparePaneExposed | null>(null)
const { width, height } = useElementSize(rootRef)

const compareState = computed(() => store.lightbox.compare)
const syncViewport = computed(() => compareState.value.syncViewport)
const activeSide = computed(() => compareState.value.activeSide)

const leftAsset = computed(() => {
  void store.paginatedAssetsVersion
  return lightbox.getComparePaneAsset('left')
})

const rightAsset = computed(() => {
  void store.paginatedAssetsVersion
  return lightbox.getComparePaneAsset('right')
})

function getPaneRef(side: LightboxCompareSide): ComparePaneExposed | null {
  return side === 'left' ? leftPaneRef.value : rightPaneRef.value
}

function getOtherSide(side: LightboxCompareSide): LightboxCompareSide {
  return side === 'left' ? 'right' : 'left'
}

function handleActivateSide(side: LightboxCompareSide) {
  void lightbox.setCompareActiveSide(side)
}

function handleDropAsset(side: LightboxCompareSide, assetId: number) {
  void lightbox.setCompareSlotAssetId(side, assetId, { swapIfInOtherSlot: true })
}

function handlePaneContextMenu(side: LightboxCompareSide, event: MouseEvent) {
  emit('pane-context-menu', side, event)
}

function handleFrameReady(assetId: number) {
  emit('preview-ready', assetId)
}

async function handleZoomRequest(payload: {
  side: LightboxCompareSide
  factor: number
  relX: number
  relY: number
}) {
  const sourcePane = getPaneRef(payload.side)
  if (!sourcePane) return

  const sourceNextScale = sourcePane.getDisplayScale() * payload.factor
  const snappedToFit = await sourcePane.applyScaleAtRelativePoint(
    sourceNextScale,
    payload.relX,
    payload.relY,
    { snapToFit: true }
  )

  if (!syncViewport.value) return

  const otherPane = getPaneRef(getOtherSide(payload.side))
  if (!otherPane) return

  if (snappedToFit) {
    await otherPane.applyFitMode()
    return
  }

  const otherNextScale = otherPane.getDisplayScale() * payload.factor
  await otherPane.applyScaleAtRelativePoint(otherNextScale, payload.relX, payload.relY, {
    snapToFit: false,
  })
}

async function handleToggleActualClick(payload: {
  side: LightboxCompareSide
  relX: number
  relY: number
}) {
  const sourceState = compareState.value[payload.side]
  const enteringActual = sourceState.fitMode === 'contain'

  if (!syncViewport.value) {
    const pane = getPaneRef(payload.side)
    if (!pane) return
    if (enteringActual) {
      await pane.applyActualSizeAtRelativePoint(payload.relX, payload.relY)
    } else {
      await pane.applyFitMode()
    }
    return
  }

  const panes = [leftPaneRef.value, rightPaneRef.value].filter(
    (pane): pane is ComparePaneExposed => pane !== null
  )
  await Promise.all(
    panes.map((pane) =>
      enteringActual
        ? pane.applyActualSizeAtRelativePoint(payload.relX, payload.relY)
        : pane.applyFitMode()
    )
  )
}

function handlePanDelta(payload: {
  side: LightboxCompareSide
  deltaScrollX: number
  deltaScrollY: number
  independent: boolean
}) {
  if (payload.independent || !syncViewport.value) return
  const otherPane = getPaneRef(getOtherSide(payload.side))
  otherPane?.applyPanDelta(payload.deltaScrollX, payload.deltaScrollY)
}

async function showFitMode() {
  if (!syncViewport.value) {
    await getPaneRef(activeSide.value)?.applyFitMode()
    return
  }

  await Promise.all([leftPaneRef.value?.applyFitMode(), rightPaneRef.value?.applyFitMode()])
}

async function showActualSize() {
  if (!syncViewport.value) {
    await getPaneRef(activeSide.value)?.applyActualSizeAtRelativePoint(0.5, 0.5)
    return
  }

  await Promise.all([
    leftPaneRef.value?.applyActualSizeAtRelativePoint(0.5, 0.5),
    rightPaneRef.value?.applyActualSizeAtRelativePoint(0.5, 0.5),
  ])
}

async function zoomByFactor(factor: number) {
  await handleZoomRequest({
    side: activeSide.value,
    factor,
    relX: 0.5,
    relY: 0.5,
  })
}

async function zoomIn() {
  await zoomByFactor(ZOOM_STEP)
}

async function zoomOut() {
  await zoomByFactor(1 / ZOOM_STEP)
}

// 左右互换前先捕获两侧当前平移滚动位置，让放大精比时的局部观察位置随照片一起移动，不回弹居中。
watch(
  [() => compareState.value.left.assetId, () => compareState.value.right.assetId],
  ([nextLeft, nextRight], [prevLeft, prevRight]) => {
    if (!nextLeft || !nextRight || nextLeft !== prevRight || nextRight !== prevLeft) return
    const leftPane = leftPaneRef.value
    const rightPane = rightPaneRef.value
    if (!leftPane || !rightPane) return

    const leftScroll = leftPane.getScrollPosition()
    const rightScroll = rightPane.getScrollPosition()
    leftPane.setPendingScrollForAsset(nextLeft, rightScroll.left, rightScroll.top)
    rightPane.setPendingScrollForAsset(nextRight, leftScroll.left, leftScroll.top)
  },
  { flush: 'pre' }
)

// 同步放大状态下任意单侧切图时，按另一侧当前缩放语义（1:1 或相对适屏倍率）对称对齐新图缩放并居中；
// 双侧同时变更（如左右交换）则保留各自已交换的缩放态。
watch(
  [() => compareState.value.left.assetId, () => compareState.value.right.assetId],
  async ([nextLeft, nextRight], [prevLeft, prevRight]) => {
    if (!syncViewport.value) return
    const leftChanged = Boolean(nextLeft && nextLeft !== prevLeft)
    const rightChanged = Boolean(nextRight && nextRight !== prevRight)
    if (leftChanged === rightChanged) return

    const targetSide: LightboxCompareSide = leftChanged ? 'left' : 'right'
    const sourceSide: LightboxCompareSide = leftChanged ? 'right' : 'left'
    const sourceState = compareState.value[sourceSide]
    if (sourceState.fitMode !== 'actual') return

    await nextTick()
    const sourcePane = getPaneRef(sourceSide)
    const targetPane = getPaneRef(targetSide)
    if (!sourcePane || !targetPane) return

    if (Math.abs(sourceState.zoom - 1) <= ACTUAL_SIZE_EPSILON) {
      store.setLightboxComparePaneFitMode(targetSide, 'actual')
      store.setLightboxComparePaneZoom(targetSide, 1)
    } else {
      const sourceFit = Math.max(sourcePane.getFitScale(), Number.EPSILON)
      const relativeRatio = sourcePane.getDisplayScale() / sourceFit
      const targetFit = Math.max(targetPane.getFitScale(), Number.EPSILON)
      store.setLightboxComparePaneFitMode(targetSide, 'actual')
      store.setLightboxComparePaneZoom(targetSide, targetFit * relativeRatio)
    }

    await nextTick()
    targetPane.syncViewportCenter()
    photoSession.requestRender()
  },
  { flush: 'post' }
)

function collectCompareWebglSlots(): WebglRenderSlot[] {
  if (!photoSession.webglAvailable.value) return []
  const canvas = photoSession.surface.getCanvas()
  if (!canvas) return []
  const canvasRect = canvas.getBoundingClientRect()
  if (canvasRect.width <= 0 || canvasRect.height <= 0) return []

  const slots: WebglRenderSlot[] = []
  const leftSlot = leftPaneRef.value?.getWebglSlot(canvasRect)
  if (leftSlot) slots.push(leftSlot)
  const rightSlot = rightPaneRef.value?.getWebglSlot(canvasRect)
  if (rightSlot) slots.push(rightSlot)
  return slots
}

// 视口尺寸变化时在同帧 DOM 更新后立即同步重绘 WebGL，避免画布滞后一帧拉伸。
watch(
  [width, height],
  ([w, h]) => {
    if (w > 0 && h > 0) {
      // 对比模式下每个槽位宽为总宽一半，按实际单槽宽度通知调度层选择 L1 纹理档位。
      photoSession.setViewportMetrics(
        Math.max(1, Math.round(w / 2)),
        h,
        window.devicePixelRatio || 1
      )
      photoSession.surface.renderNow()
    }
  },
  { immediate: true, flush: 'post' }
)

watch(
  () => photoSession.cacheVersion.value,
  () => {
    photoSession.requestRender()
  }
)

onMounted(() => {
  photoSession.surface.setSlotProvider(collectCompareWebglSlots)
  photoSession.requestRender()
})

onUnmounted(() => {
  photoSession.surface.setSlotProvider(null)
})

defineExpose({
  showFitMode,
  showActualSize,
  zoomIn,
  zoomOut,
})
</script>

<template>
  <div ref="rootRef" class="relative flex h-full w-full overflow-hidden">
    <LightboxComparePane
      ref="leftPaneRef"
      side="left"
      :asset="leftAsset"
      :is-active="activeSide === 'left'"
      :fit-mode="compareState.left.fitMode"
      :actual-zoom="compareState.left.zoom"
      :rotation-degrees="compareState.left.rotationDegrees"
      :sync-viewport="syncViewport"
      @activate="handleActivateSide"
      @drop-asset="handleDropAsset"
      @zoom-request="handleZoomRequest"
      @toggle-actual-click="handleToggleActualClick"
      @pan-delta="handlePanDelta"
      @frame-ready="handleFrameReady"
      @context-menu-trigger="handlePaneContextMenu"
    />

    <div
      v-if="!props.immersive"
      class="z-20 my-3 w-px shrink-0 bg-gradient-to-b from-transparent via-border/80 to-transparent"
    />

    <LightboxComparePane
      ref="rightPaneRef"
      side="right"
      :asset="rightAsset"
      :is-active="activeSide === 'right'"
      :fit-mode="compareState.right.fitMode"
      :actual-zoom="compareState.right.zoom"
      :rotation-degrees="compareState.right.rotationDegrees"
      :sync-viewport="syncViewport"
      @activate="handleActivateSide"
      @drop-asset="handleDropAsset"
      @zoom-request="handleZoomRequest"
      @toggle-actual-click="handleToggleActualClick"
      @pan-delta="handlePanDelta"
      @frame-ready="handleFrameReady"
      @context-menu-trigger="handlePaneContextMenu"
    />
  </div>
</template>
