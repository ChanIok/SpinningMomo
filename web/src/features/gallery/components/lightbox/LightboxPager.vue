<script setup lang="ts">
import { computed, onMounted, onUnmounted, ref, shallowRef, watch } from 'vue'
import { useElementSize } from '@vueuse/core'
import { galleryApi } from '../../api'
import { useGalleryLightbox, useLightboxSwipeNavigation } from '../../composables'
import type { LightboxVerticalGestureAction } from '../../composables/useLightboxSwipeNavigation'
import { useGalleryStore } from '../../store'
import { heroAnimating } from '../../composables/useHeroTransition'
import { computeLightboxFitSize, getLightboxFitImageStyle } from '../../composables/lightboxFit'
import type { WebglRenderSlot } from '../../composables/lightboxWebglSurface'
import { useLightboxPhotoSession } from '../../composables/useLightboxPhotoSession'
import type { Asset } from '../../types'
import LightboxImage from './LightboxImage.vue'
import LightboxVideo from './LightboxVideo.vue'

interface PanMoveResult {
  residualX: number
}

interface LightboxImageExposed {
  getCurrentWebglSlot: (canvasRect: DOMRect) => WebglRenderSlot | null
  showFitMode: () => void
  showActualSize: () => void
  animateTouchZoomAtPoint: (clientX: number, clientY: number) => Promise<void>
  zoomIn: () => void
  zoomOut: () => void
  beginPan: (event: PointerEvent) => void
  movePan: (event: PointerEvent) => PanMoveResult
  endPan: (event: PointerEvent) => void
  cancelPan: () => void
  beginPinch: (pointers: readonly [TouchPointer, TouchPointer]) => void
  updatePinch: (pointers: readonly [TouchPointer, TouchPointer]) => void
  endPinch: () => void
}

interface LightboxVideoExposed {
  isInNativeControlZone: (clientX: number, clientY: number) => boolean
}

type TouchPointer = Pick<PointerEvent, 'pointerId' | 'clientX' | 'clientY'>

const TOUCH_DOUBLE_TAP_WINDOW_MS = 300

const props = defineProps<{
  verticalGestureEnabled: boolean
  touchChromeEnabled: boolean
}>()

const store = useGalleryStore()
const photoSession = useLightboxPhotoSession()
const lightbox = useGalleryLightbox()
const pagerRef = ref<HTMLElement | null>(null)
const webglCanvasRef = ref<HTMLCanvasElement | null>(null)
const imageRef = ref<LightboxImageExposed | null>(null)
const videoRef = ref<LightboxVideoExposed | null>(null)
const imagePannable = ref(false)
const imageRestoreHidden = ref(false)
const { width, height } = useElementSize(pagerRef)

const emit = defineEmits<{
  'preview-ready': [assetId: number, thumbnailReady: boolean]
  'touch-tap': [isDoubleTap: boolean]
  'vertical-gesture-move': [offsetY: number]
  'vertical-gesture-cancel': [offsetY: number]
  'vertical-gesture-commit': [action: LightboxVerticalGestureAction, offsetY: number]
}>()

let lastTouchTapAt = Number.NEGATIVE_INFINITY
let lastTouchTapAssetId: number | null = null

// Pager 只读取 Pinia 当前索引，具体媒体由下面的 Image/Video 渲染器决定。
const currentAsset = computed(() => {
  const activeIndex = store.selection.activeIndex
  if (activeIndex === undefined) {
    return null
  }

  return store.getAssetAt(activeIndex)
})

const isVideo = computed(() => currentAsset.value?.type === 'video')
const isStillImage = computed(
  () => currentAsset.value?.type === 'photo' || currentAsset.value?.type === 'live_photo'
)
// 视频始终允许切图；放大图片时先由 Image 消费平移，触及水平边界后再交给 Pager 切图。
const canSwipeGesture = computed(
  () => !heroAnimating.value && (isVideo.value || (isStillImage.value && !imagePannable.value))
)
const canUseVerticalGesture = computed(
  () => props.verticalGestureEnabled && !heroAnimating.value && !imagePannable.value
)

function canStartVerticalGesture(target: EventTarget | null): boolean {
  if (!(target instanceof HTMLElement)) {
    return true
  }

  // 明确的控件必须保留原生点击/拖动语义；媒体画面本身参与暗房纵向导航。
  return !target.closest('button, a, input, textarea, select, [role="button"], [role="slider"]')
}

function isInNativeVideoControlZone(event: PointerEvent): boolean {
  return (
    isVideo.value && videoRef.value?.isInNativeControlZone(event.clientX, event.clientY) === true
  )
}

// 原生视频控制条所在的安全带不应被 Pager 接管，否则播放/进度拖动会变成切图或暗房手势。
function canStartPagerGesture(event: PointerEvent): boolean {
  return !isInNativeVideoControlZone(event)
}

function resetTouchTapTracking() {
  lastTouchTapAt = Number.NEGATIVE_INFINITY
  lastTouchTapAssetId = null
}

function handleTouchTap(event: PointerEvent, _startTarget: EventTarget | null): boolean {
  if (isVideo.value) {
    resetTouchTapTracking()
    if (!isInNativeVideoControlZone(event)) {
      // 视频画面单击切换图库 chrome，但不抑制原生 click，让正中播放按钮仍可工作。
      emit('touch-tap', false)
    }
    return false
  }

  const assetId = currentAsset.value?.id ?? null
  const now = performance.now()
  const isDoubleTap =
    isStillImage.value &&
    assetId !== null &&
    lastTouchTapAssetId === assetId &&
    now - lastTouchTapAt <= TOUCH_DOUBLE_TAP_WINDOW_MS

  if (isDoubleTap) {
    resetTouchTapTracking()
    void imageRef.value?.animateTouchZoomAtPoint(event.clientX, event.clientY)
  } else if (isStillImage.value && assetId !== null) {
    lastTouchTapAt = now
    lastTouchTapAssetId = assetId
  } else {
    resetTouchTapTracking()
  }

  emit('touch-tap', isDoubleTap)
  return true
}

const {
  baseIndex,
  swipeOffset,
  currentViewportOffset,
  swipePhase,
  multiTouchActive,
  swipePreviewPages,
  swipeViewportStyle,
  swipeGestureSurfaceStyle,
  pendingNavigationIndex,
  consumeSuppressedClick,
  completeNavigation,
  handleSwipePointerDown,
  handleSwipePointerMove,
  handleSwipePointerUp,
  handleSwipePointerCancel,
} = useLightboxSwipeNavigation({
  gestureSurfaceRef: pagerRef,
  availableWidth: width,
  availableHeight: height,
  enabled: canSwipeGesture,
  pannable: computed(() => !heroAnimating.value && imagePannable.value),
  verticalGestureEnabled: canUseVerticalGesture,
  navigateToIndex: (index) => lightbox.goToIndex(index),
  canStartGesture: canStartPagerGesture,
  canStartVerticalGesture,
  onTouchTap: handleTouchTap,
  onPanStart: (event) => {
    resetTouchTapTracking()
    imageRef.value?.beginPan(event)
  },
  onPanMove: (event) => imageRef.value?.movePan(event),
  onPanEnd: (event) => {
    imageRef.value?.endPan(event)
  },
  onPanCancel: () => {
    imageRef.value?.cancelPan()
  },
  onVerticalGestureMove: (offsetY) => {
    emit('vertical-gesture-move', offsetY)
  },
  onVerticalGestureCancel: (offsetY) => {
    emit('vertical-gesture-cancel', offsetY)
  },
  onVerticalGestureCommit: (action, offsetY) => {
    emit('vertical-gesture-commit', action, offsetY)
  },
  onPinchStart: (pointers) => {
    resetTouchTapTracking()
    imageRef.value?.beginPinch(pointers)
  },
  onPinchMove: (pointers) => {
    imageRef.value?.updatePinch(pointers)
  },
  onPinchEnd: () => {
    imageRef.value?.endPinch()
  },
})

const pendingPreview = shallowRef<{
  assetId: number
  thumbnailReady: boolean
} | null>(null)

function handleImageFrameReady(assetId: number, previewReady: boolean) {
  pendingPreview.value = { assetId, thumbnailReady: previewReady }
  completeNavigation(assetId)
}

// 视频继续沿用挂载通知，不改变播放器的加载流程。
function handleVideoReady(assetId: number) {
  pendingPreview.value = { assetId, thumbnailReady: true }
  completeNavigation(assetId)
}

// 预览就绪还不等于轨道已接管；连续手势期间等 Pager 稳定后再交给外层呈现。
watch(
  [pendingPreview, swipePhase, multiTouchActive, pendingNavigationIndex],
  () => {
    const preview = pendingPreview.value
    if (
      !preview ||
      swipePhase.value !== 'idle' ||
      multiTouchActive.value ||
      pendingNavigationIndex.value !== null
    ) {
      return
    }
    pendingPreview.value = null
    if (preview.assetId !== currentAsset.value?.id) return
    emit('preview-ready', preview.assetId, preview.thumbnailReady)
  },
  { flush: 'post' }
)

// 图片放大到需要拖拽时，Pager 先转发平移；水平边界转交由手势状态机继续处理。
function handleImagePannableChange(pannable: boolean) {
  imagePannable.value = pannable
}

function handleRestoreHiddenChange(hidden: boolean) {
  imageRestoreHidden.value = hidden
}

// 只吞掉手势本身产生的合成 click；settling 会一直持续到新图媒体就绪，不能再拿它封锁整段交互。
function handlePagerClickCapture(event: MouseEvent) {
  const suppressedClick = consumeSuppressedClick()
  if (multiTouchActive.value || suppressedClick) {
    event.preventDefault()
    event.stopPropagation()
  }
}

// 相邻预览页与正式图片/视频视图共用同一套适屏尺寸规则，避免切图交接时尺寸跳变。
function getSwipePreviewImageStyle(asset: Asset) {
  return getLightboxFitImageStyle(
    width.value,
    height.value,
    asset.width ?? 0,
    asset.height ?? 0,
    asset.type === 'video' ? 'contain' : 'fill'
  )
}

// 只有当 WebGL 画布本帧确实画出了该邻页槽（或该资产已由当前正式槽画在同一位置）时才隐藏缩略图，避免缓存刚命中但画布未绘制时的空白闪烁。
function isSwipePagePaintedInWebgl(asset: Asset): boolean {
  const painted = photoSession.paintedSlotIds.value
  if (painted.has(`page:${asset.id}`)) return true
  const sel = photoSession.currentSelection.value
  return Boolean(sel && sel.asset.id === asset.id && painted.has(`current:${sel.visitEpoch}`))
}

// 共享画布可见性只取决于全局 WebGL 可用态，当前单图降级时仅跳过当前槽，不遮挡已预热的邻页。
const webglCanvasVisible = computed(
  () => !heroAnimating.value && !imageRestoreHidden.value && photoSession.webglAvailable.value
)

// 收集本帧需要绘制的所有 WebGL 照片槽位：不拦截 heroAnimating，允许 Hero 飞入期间在隐藏画布中提前画好接手帧。
function collectWebglSlots(): WebglRenderSlot[] {
  if (!photoSession.webglAvailable.value) return []
  const canvas = webglCanvasRef.value
  if (!canvas) return []
  const canvasRect = canvas.getBoundingClientRect()
  if (canvasRect.width <= 0 || canvasRect.height <= 0) return []

  const slots: WebglRenderSlot[] = []
  const pageWidth = Math.max(width.value, 1)
  const pageHeight = Math.max(height.value, 1)

  const currentBaseIndex = baseIndex.value
  const isTrackOffset =
    swipePhase.value !== 'idle' || swipeOffset.value !== 0 || currentViewportOffset.value !== 0

  const currentSlot = !isVideo.value
    ? (imageRef.value?.getCurrentWebglSlot(canvasRect) ?? null)
    : null
  const currentDrawnAssetId = currentSlot
    ? (photoSession.currentSelection.value?.asset.id ?? null)
    : null

  if (isTrackOffset && currentBaseIndex !== null) {
    for (const page of swipePreviewPages.value) {
      if (page.asset.type === 'video') continue
      // 目标页已晋升为当前正式槽并有可用纹理时，由正式槽在同一页坐标负责绘制，避免重复绘制同一资产。
      if (currentDrawnAssetId !== null && page.asset.id === currentDrawnAssetId) continue
      const entry = photoSession.getRenderEntryForAsset(page.asset)
      if (!entry) continue
      const fitSize = computeLightboxFitSize(
        pageWidth,
        pageHeight,
        entry.sourceWidth,
        entry.sourceHeight
      )
      if (!fitSize) continue
      const scale = fitSize.width / Math.max(entry.sourceWidth, 1)
      const pageLeft = (page.index - currentBaseIndex) * pageWidth + swipeOffset.value
      slots.push({
        id: `page:${page.asset.id}`,
        entry,
        offsetX: pageLeft + (pageWidth - fitSize.width) / 2,
        offsetY: (pageHeight - fitSize.height) / 2,
        scale,
        rotationDegrees: 0,
        clipRect: { x: pageLeft, y: 0, width: pageWidth, height: pageHeight },
      })
    }
  }

  if (currentSlot) {
    slots.push({
      ...currentSlot,
      clipRect: isTrackOffset
        ? { x: currentViewportOffset.value, y: 0, width: pageWidth, height: pageHeight }
        : undefined,
    })
  }

  return slots
}

watch(
  [width, height],
  ([w, h]) => {
    if (w > 0 && h > 0) {
      photoSession.setViewportMetrics(w, h, window.devicePixelRatio || 1)
      photoSession.requestRender()
    }
  },
  { immediate: true }
)

watch([swipeOffset, currentViewportOffset, swipePhase, swipePreviewPages, isVideo], () => {
  photoSession.requestRender()
})

// Hero 动画结束的同一同步回合里确保画布已按最新布局完成绘制，消除揭盖瞬间的空白闪烁。
watch(
  heroAnimating,
  (animating) => {
    if (!animating) {
      photoSession.surface.renderNow()
    }
  },
  { flush: 'sync' }
)

watch(
  () => photoSession.cacheVersion.value,
  () => {
    // 只有当前存在滑页偏移时，邻图 L1 就绪才需要立即触发重绘；静止浏览时后台预热绝不引发无效重绘。
    if (swipePhase.value !== 'idle' || swipeOffset.value !== 0) {
      photoSession.requestRender()
    }
  }
)

onMounted(() => {
  photoSession.surface.setSlotProvider(collectWebglSlots)
  photoSession.surface.attachCanvas(webglCanvasRef.value)
})

onUnmounted(() => {
  photoSession.surface.setSlotProvider(null)
  photoSession.surface.attachCanvas(null)
})

// 对外保持原有灯箱工具栏的缩放接口，实际调用转发给图片渲染器。
defineExpose({
  showFitMode: async () => {
    await imageRef.value?.showFitMode()
  },
  showActualSize: async () => {
    await imageRef.value?.showActualSize()
  },
  zoomIn: async () => {
    await imageRef.value?.zoomIn()
  },
  zoomOut: async () => {
    await imageRef.value?.zoomOut()
  },
})
</script>

<template>
  <div
    ref="pagerRef"
    class="relative h-full w-full overflow-hidden"
    :style="swipeGestureSurfaceStyle"
    @click.capture="handlePagerClickCapture"
    @pointerdown.capture="handleSwipePointerDown"
    @pointermove.capture="handleSwipePointerMove"
    @pointerup.capture="handleSwipePointerUp"
    @pointercancel.capture="handleSwipePointerCancel"
  >
    <!-- 相邻页托底：保持缩略图挂载，仅当 WebGL 本帧确实已画出该页槽时才隐藏，杜绝缓存命中与首帧绘制之间的闪烁。 -->
    <div
      v-for="page in swipePreviewPages"
      :key="page.asset.id"
      class="pointer-events-none absolute inset-0 z-0 flex items-center justify-center overflow-hidden bg-transparent"
      :style="page.style"
    >
      <img
        :src="galleryApi.getThumbnailUrl(page.asset.hash)"
        :alt="page.asset.name"
        class="max-w-none shrink-0 select-none"
        :style="[
          getSwipePreviewImageStyle(page.asset),
          isSwipePagePaintedInWebgl(page.asset) ? { visibility: 'hidden' } : undefined,
        ]"
        draggable="false"
      />
    </div>

    <!-- 当前媒体页使用轨道偏移移动，预览就绪后才会被重新放回中心。 -->
    <div
      class="absolute inset-0 z-10"
      :style="[swipeViewportStyle, heroAnimating ? { visibility: 'hidden' } : {}]"
    >
      <LightboxImage
        v-if="!isVideo"
        ref="imageRef"
        @frame-ready="handleImageFrameReady"
        @pannable-change="handleImagePannableChange"
        @restore-hidden-change="handleRestoreHiddenChange"
      />
      <LightboxVideo
        v-else
        ref="videoRef"
        :touch-chrome-enabled="props.touchChromeEnabled"
        @ready="handleVideoReady"
      />
    </div>

    <!-- 全视口静止 WebGL2 画布：统一渲染桌面当前照片与移动端滑页中的相邻照片。 -->
    <canvas
      ref="webglCanvasRef"
      class="pointer-events-none absolute inset-0 z-[15] h-full w-full"
      :style="{ visibility: webglCanvasVisible ? 'visible' : 'hidden' }"
    />
  </div>
</template>
