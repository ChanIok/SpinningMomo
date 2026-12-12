<script setup lang="ts">
import { computed, nextTick, onMounted, onUnmounted, ref, watch } from 'vue'
import { galleryApi } from '../../api'
import { useGalleryLightbox, useLightboxImageViewport } from '../../composables'
import { waitForLightboxImageReady } from '../../composables/lightboxDom'
import type { WebglRenderSlot } from '../../composables/lightboxWebglSurface'
import {
  useLightboxPhotoSession,
  type PhotoSelection,
} from '../../composables/useLightboxPhotoSession'
import { useGalleryStore } from '../../store'
import { useI18n } from '@/composables/useI18n'

const { t } = useI18n()
const store = useGalleryStore()
const lightbox = useGalleryLightbox()
const session = useLightboxPhotoSession()

const emit = defineEmits<{
  'frame-ready': [assetId: number, previewReady: boolean]
  'pannable-change': [pannable: boolean]
  'restore-hidden-change': [hidden: boolean]
}>()

const lightboxRootRef = ref<HTMLElement | null>(null)
const viewportRef = ref<HTMLElement | null>(null)
const stageRef = ref<HTMLElement | null>(null)
const thumbnailImageRef = ref<HTMLImageElement | null>(null)
const fallbackImageRef = ref<HTMLImageElement | null>(null)
const restoreThumbnailRef = ref<HTMLImageElement | null>(null)

const autoRecovering = ref(false)
const thumbnailOpacityTransition = ref(false)
let disposed = false
let frameReadyEmittedEpoch = 0

const currentSelection = session.currentSelection
const currentFrame = session.currentFrame

const displayAsset = computed(() => {
  const sel = currentSelection.value
  if (!sel) return null
  // 资产元数据持续跟随 Store 的就地更新与分页刷新。
  for (const assets of store.paginatedAssets.values()) {
    const asset = assets.find((item) => item.id === sel.asset.id)
    if (asset) return asset
  }
  return sel.asset
})

const thumbnailUrl = computed(() => currentSelection.value?.thumbnailUrl ?? '')
const fitMode = computed(() => store.lightbox.fitMode)
const actualZoom = computed(() => store.lightbox.zoom)
const rotationDegrees = computed(() => store.lightbox.rotationDegrees)

const hasWebglAssetReady = computed(
  () =>
    !currentFrame.value.useFallbackImg &&
    (currentFrame.value.tier === 'l1' || currentFrame.value.tier === 'l2')
)
const isCurrentWebglPainted = computed(
  () =>
    currentSelection.value !== null &&
    session.paintedVisitEpoch.value === currentSelection.value.visitEpoch
)
// 只有当前照片确实已在 WebGL 画布提交有效绘制后，才允许隐藏下层缩略图，避免揭盖瞬间露出空画布。
const hasWebglFrame = computed(() => hasWebglAssetReady.value && isCurrentWebglPainted.value)
const showFallbackImg = computed(
  () => currentFrame.value.useFallbackImg && Boolean(currentSelection.value?.url)
)
const fallbackUrl = computed(() =>
  showFallbackImg.value ? (currentSelection.value?.url ?? '') : ''
)
const originalLoaded = computed(() => hasWebglFrame.value || currentFrame.value.fallbackReady)
const thumbnailCoverVisible = computed(() => !originalLoaded.value)
const imageError = computed(() => currentFrame.value.error)

const {
  restoreThumbnailActive,
  restoreContentHidden,
  fitScale,
  displayScale,
  isPannable,
  canvasStyle,
  stageStyle,
  thumbnailLayerStyle,
  originalLayerStyle,
  resetImageInteraction,
  syncViewportPosition,
  handleStageClick,
  handleStagePointerDown,
  handleStagePointerMove,
  handleStagePointerUp,
  handleStagePointerCancel,
  handleStageLostPointerCapture,
  handleViewportWheel,
  showFitMode,
  showActualSize,
  animateTouchZoomAtPoint,
  zoomIn,
  zoomOut,
  beginPan,
  movePan,
  endPan,
  cancelPan,
  beginPinch,
  updatePinch,
  endPinch,
} = useLightboxImageViewport({
  lightboxRootRef,
  viewportRef,
  stageRef,
  restoreThumbnailRef,
  waitForContentPainted: () =>
    hasWebglAssetReady.value
      ? session.surface.waitForNextPaint()
      : new Promise((resolve) => requestAnimationFrame(() => resolve(true))),
  displayAsset,
  imageError,
  fitMode,
  actualZoom,
  rotationDegrees,
  originalLoaded,
  thumbnailCoverVisible,
  thumbnailOpacityTransition,
  lightbox,
})

const zoomIndicator = computed(() => {
  if (fitMode.value === 'contain') {
    return t('gallery.lightbox.image.fitIndicator', { percent: Math.round(fitScale.value * 100) })
  }
  return `${Math.round(actualZoom.value * 100)}%`
})

// 每个 visitEpoch 只执行一次首帧交接；缩略图、L1/L2 或降级原图谁先就绪就由谁立即完成交接。
function emitFrameReadyOnce(sel: PhotoSelection, previewReady: boolean) {
  if (disposed || currentSelection.value?.visitEpoch !== sel.visitEpoch) return
  if (frameReadyEmittedEpoch === sel.visitEpoch) return
  frameReadyEmittedEpoch = sel.visitEpoch
  emit('frame-ready', sel.asset.id, previewReady)
}

watch(
  isPannable,
  (pannable) => {
    emit('pannable-change', pannable)
  },
  { immediate: true }
)

watch(
  restoreContentHidden,
  (hidden) => {
    emit('restore-hidden-change', hidden)
  },
  { immediate: true }
)

watch(
  [displayScale, fitMode],
  () => {
    const sel = currentSelection.value
    if (sel) {
      session.setZoomState(sel.visitEpoch, fitMode.value === 'actual', displayScale.value)
    }
    session.requestRender()
  },
  { immediate: true }
)

watch(rotationDegrees, () => {
  session.requestRender()
})

// 若 WebGL L1/L2 或降级原图先于慢缩略图画好，立刻完成首帧交接；thumbnailReady 为 false 以免启动无图 Hero。
watch(
  [originalLoaded, imageError],
  ([ready, failed]) => {
    const sel = currentSelection.value
    if (!sel) return
    if (ready) {
      emitFrameReadyOnce(sel, false)
    } else if (failed) {
      emitFrameReadyOnce(sel, false)
    }
  },
  { flush: 'post' }
)

// 进入新照片选择时重置交互并启动首帧交接：热 L1 同步直切，冷切与缩略图竞速。
watch(
  () => currentSelection.value,
  async (sel) => {
    autoRecovering.value = false
    thumbnailOpacityTransition.value = false
    resetImageInteraction()

    if (!sel) {
      session.requestRender()
      return
    }

    const epoch = sel.visitEpoch
    await nextTick()
    if (disposed || currentSelection.value?.visitEpoch !== epoch) return

    syncViewportPosition()

    if (hasWebglAssetReady.value) {
      session.surface.renderNow()
      if (isCurrentWebglPainted.value) {
        emitFrameReadyOnce(sel, false)
        return
      }
    }

    const thumb = thumbnailImageRef.value
    const thumbReady = thumb ? await waitForLightboxImageReady(thumb) : false
    if (disposed || currentSelection.value?.visitEpoch !== epoch) return

    if (thumbReady) {
      session.notifyThumbnailReady(epoch)
      emitFrameReadyOnce(sel, true)
    } else {
      session.notifyThumbnailError(epoch)
      // 缩略图失败时若已有高清画面或最终全失败才交接，不提前打断仍在解码的 L1。
      if (originalLoaded.value) {
        emitFrameReadyOnce(sel, false)
      } else if (imageError.value) {
        emitFrameReadyOnce(sel, false)
      }
    }
  },
  { immediate: true, flush: 'post' }
)

// WebGL 不可用或单图降级到普通 <img> 时监听其真实解码结果（含挂载时已处于降级态的情况）。
watch(
  [showFallbackImg, fallbackUrl, () => currentSelection.value?.visitEpoch],
  async ([active, url, epoch]) => {
    const sel = currentSelection.value
    if (!active || !url || !sel || epoch !== sel.visitEpoch) return

    await nextTick()
    if (disposed || currentSelection.value?.visitEpoch !== epoch) return

    const ready = await waitForLightboxImageReady(fallbackImageRef.value)
    if (disposed || currentSelection.value?.visitEpoch !== epoch) return

    if (ready) {
      session.notifyFallbackImgReady(epoch)
    } else {
      session.notifyFallbackImgError(epoch)
    }
  },
  { immediate: true, flush: 'post' }
)

// 仅对根映射 URL 做一次可达性确认，避免普通资源错误触发无限刷新。
async function tryAutoRecoverByReload(sel: PhotoSelection) {
  if (autoRecovering.value || !/^https:\/\/r-\d+\.test\//i.test(sel.url)) return
  const currentUrl = new URL(window.location.href)
  if (currentUrl.searchParams.get('lbRetry') === '1') return

  const reachability = await galleryApi.checkAssetReachable(sel.asset.id)
  if (
    disposed ||
    currentSelection.value?.visitEpoch !== sel.visitEpoch ||
    !reachability.exists ||
    !reachability.readable
  ) {
    return
  }

  autoRecovering.value = true
  currentUrl.searchParams.set('lbAssetId', String(sel.asset.id))
  currentUrl.searchParams.set('lbFolderId', store.filter.folderId ?? 'all')
  currentUrl.searchParams.set('lbRetry', '1')
  window.location.replace(currentUrl.toString())
}

// 由“当前原图最终失败”或整体错误触发根映射恢复，即使缩略图正常也能恢复失效的 r-*.test。
watch(
  () => currentFrame.value.originalFailed || currentFrame.value.error,
  (failed) => {
    const sel = currentSelection.value
    if (failed && sel) {
      void tryAutoRecoverByReload(sel).catch((error: unknown) => {
        console.warn('[gallery:lightbox] Failed to recover lightbox image:', error)
      })
    }
  }
)

function handleViewportScroll() {
  session.requestRender()
}

onMounted(() => {
  viewportRef.value?.addEventListener('scroll', handleViewportScroll, { passive: true })
})

onUnmounted(() => {
  disposed = true
  viewportRef.value?.removeEventListener('scroll', handleViewportScroll)
})

// 为外层共享 WebGL 画布提供当前照片的精确绘制槽位（天然包含滚动、缩放、旋转与轨道偏移）。
function getCurrentWebglSlot(canvasRect: DOMRect): WebglRenderSlot | null {
  const sel = currentSelection.value
  const stage = stageRef.value
  if (!sel || !stage || imageError.value || showFallbackImg.value) return null

  const entry = session.getRenderEntryForAsset(sel.asset)
  if (!entry) return null

  const stageRect = stage.getBoundingClientRect()
  return {
    id: `current:${sel.visitEpoch}`,
    entry,
    offsetX: stageRect.left - canvasRect.left,
    offsetY: stageRect.top - canvasRect.top,
    scale: displayScale.value,
    rotationDegrees: rotationDegrees.value,
  }
}

defineExpose({
  getCurrentWebglSlot,
  showFitMode,
  showActualSize,
  animateTouchZoomAtPoint,
  zoomIn,
  zoomOut,
  beginPan,
  movePan,
  endPan,
  cancelPan,
  beginPinch,
  updatePinch,
  endPinch,
})
</script>

<template>
  <div ref="lightboxRootRef" class="relative h-full w-full overflow-hidden">
    <!-- Pager 仲裁触摸手势；viewport 只负责承载交互舞台、滚动、缩略图托底与降级 img。 -->
    <div
      ref="viewportRef"
      class="lightbox-viewport absolute inset-0 z-10 h-full w-full overflow-auto"
      @wheel="handleViewportWheel"
    >
      <div class="box-border grid min-h-full min-w-full" :style="canvasStyle">
        <div
          v-if="displayAsset"
          ref="stageRef"
          class="relative col-start-1 row-start-1 self-center justify-self-center select-none"
          :style="[stageStyle, imageError ? { visibility: 'hidden' } : undefined]"
          :title="zoomIndicator"
          @click="handleStageClick"
          @pointerdown="handleStagePointerDown"
          @pointermove="handleStagePointerMove"
          @pointerup="handleStagePointerUp"
          @pointercancel="handleStagePointerCancel"
          @lostpointercapture="handleStageLostPointerCapture"
        >
          <!-- WebGL 不可用或单图解码失败时的当前图单节点兜底。 -->
          <img
            v-if="fallbackUrl"
            :key="`${displayAsset.id}:${fallbackUrl}`"
            ref="fallbackImageRef"
            :src="fallbackUrl"
            :alt="displayAsset.name"
            :style="originalLayerStyle"
            class="absolute top-1/2 left-1/2 max-w-none object-fill select-none"
            draggable="false"
            @dragstart.prevent
          />

          <img
            v-if="thumbnailUrl && !imageError"
            :key="displayAsset.id"
            ref="thumbnailImageRef"
            :src="thumbnailUrl"
            :alt="displayAsset.name"
            :style="thumbnailLayerStyle"
            class="absolute top-1/2 left-1/2 max-w-none object-fill select-none"
            draggable="false"
            @dragstart.prevent
          />
        </div>

        <div
          v-if="imageError"
          class="col-start-1 row-start-1 flex min-h-full min-w-full flex-col items-center justify-center text-muted-foreground"
        >
          <svg class="mb-4 h-16 w-16" fill="none" stroke="currentColor" viewBox="0 0 24 24">
            <path
              stroke-linecap="round"
              stroke-linejoin="round"
              stroke-width="2"
              d="M12 8v4m0 4h.01M21 12a9 9 0 11-18 0 9 9 0 0118 0z"
            />
          </svg>
          <p class="text-lg">{{ t('gallery.lightbox.image.loadFailed') }}</p>
          <p class="mt-2 text-sm text-muted-foreground/70">{{ displayAsset?.name }}</p>
        </div>
      </div>
    </div>

    <!-- 触摸双击缩放使用缩略图代理执行平滑位移动画，动画结束前由外层隐藏 WebGL 画布。 -->
    <img
      v-if="restoreThumbnailActive && displayAsset && !imageError"
      ref="restoreThumbnailRef"
      :src="thumbnailUrl"
      :alt="displayAsset.name"
      class="pointer-events-none absolute top-0 left-0 z-20 max-w-none object-fill select-none"
      style="opacity: 0"
      draggable="false"
      @dragstart.prevent
    />
  </div>
</template>

<style scoped>
.lightbox-viewport {
  /* 触摸手势由外层 Pager 仲裁，图片平移通过代码修改滚动位置。 */
  touch-action: none;
  scrollbar-width: none;
  -ms-overflow-style: none;
}

.lightbox-viewport::-webkit-scrollbar {
  display: none;
}
</style>
