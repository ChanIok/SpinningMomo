<script setup lang="ts">
import { computed, nextTick, onUnmounted, ref, watch } from 'vue'
import { useEventListener, useThrottleFn } from '@vueuse/core'
import { useGalleryAssetActions, useGalleryLightbox, useGallerySelection } from '../../composables'
import type { LightboxVerticalGestureAction } from '../../composables/useLightboxSwipeNavigation'
import { provideLightboxPhotoSession } from '../../composables/useLightboxPhotoSession'
import { endCompareAssetDrag, hasCompareAssetDrag } from '../../composables/useGalleryDragPayload'
import {
  isEditableTarget,
  isSelectAllShortcut,
  useGalleryKeyboardContext,
} from '../../composables/useGalleryKeyboardContext'
import {
  isGalleryLightboxOverlay,
  useGalleryOverlayHistory,
} from '../../composables/useGalleryOverlayHistory'
import { useGalleryStore } from '../../store'
import {
  computeLightboxHeroRect,
  consumeHero,
  endHeroAnimation,
  heroAnimating,
  LIGHTBOX_VIEWPORT_PADDING,
  rectToFixedStyle,
} from '../../composables/useHeroTransition'
import { galleryApi } from '../../api'
import GalleryAssetContextMenuContent from '../menus/GalleryAssetContextMenuContent.vue'
import GalleryDetails from '../shell/GalleryDetails.vue'
import LightboxCompareView from './LightboxCompareView.vue'
import LightboxFilmstrip from './LightboxFilmstrip.vue'
import LightboxNavigationButtons from './LightboxNavigationButtons.vue'
import LightboxPager from './LightboxPager.vue'
import LightboxToolbar from './LightboxToolbar.vue'
import GalleryMobileActionBar from '../mobile/GalleryMobileActionBar.vue'
import { ContextMenu, ContextMenuContent, ContextMenuTrigger } from '@/components/ui/context-menu'
import { MobileDrawer } from '@/components/ui/mobile-drawer'
import { isLocalAccess } from '@/core/access'
import { useI18n } from '@/composables/useI18n'
import { useAnimationsEnabled } from '@/features/settings/motion'
import {
  isGalleryTouchContextMenu,
  isGalleryTouchInput,
  normalizeGalleryInputType,
} from '../../input'
import type { GalleryInputType } from '../../input'
import type { LightboxCompareSide } from '../../types'

/** 与反向 hero、surface 淡出时长（约 220ms）对齐，并留出双 rAF 余量 */
const CLOSE_AFTER_REVERSE_HERO_MS = 260
/** 无飞回动画时，与工具栏/内容区 leave ~180ms 对齐 */
const CLOSE_AFTER_NO_HERO_MS = 180
/** 静态图单击先等待双击窗口，避免双击时 chrome 先闪一次。 */
const TOUCH_SINGLE_TAP_DELAY_MS = 300
/** 桌面沉浸模式中，靠近窗口边缘时唤出临时 chrome。 */
const IMMERSIVE_CHROME_EDGE_ZONE_PX = 56
/** 桌面沉浸模式中，鼠标离开临时 chrome 后自动隐藏。 */
const IMMERSIVE_CHROME_HIDE_DELAY_MS = 1800
/** 下拉未提交时让媒体表面回到原位的动画时长。 */
const VERTICAL_GESTURE_SNAPBACK_MS = 220

type LightboxPagerExposed = {
  showFitMode: () => Promise<void>
  showActualSize: () => Promise<void>
  zoomIn: () => Promise<void>
  zoomOut: () => Promise<void>
}

type GalleryContentRef = {
  getCardRect: (index: number) => DOMRect | null
} | null

type HeroViewport = {
  rect: DOMRect
  padding: number
}

type VerticalGesturePhase = 'idle' | 'dragging' | 'settling'

const props = defineProps<{
  galleryContentRef: GalleryContentRef
}>()
const emit = defineEmits<{
  'preview-visible': []
}>()
const firstFrameReady = ref(false)

const store = useGalleryStore()
const animationsEnabled = useAnimationsEnabled()
const keyboardContext = useGalleryKeyboardContext()
const photoSession = provideLightboxPhotoSession()
const lightbox = useGalleryLightbox()
const gallerySelection = useGallerySelection()
const overlayHistory = useGalleryOverlayHistory()
const assetActions = useGalleryAssetActions()
const lightboxPagerRef = ref<LightboxPagerExposed | null>(null)
const lightboxCompareRef = ref<LightboxPagerExposed | null>(null)
const webglCanvasRef = ref<HTMLCanvasElement | null>(null)
const pagerRestoreHidden = ref(false)
const lightboxRootRef = ref<HTMLElement | null>(null)
const mediaViewportRef = ref<HTMLElement | null>(null)
// 纵向拖拽只直接更新媒体表面，避免每个 pointermove 触发整个 GalleryLightbox 重渲染。
const mediaGestureSurfaceRef = ref<HTMLElement | null>(null)
const isCompareMode = computed(() => lightbox.isCompareMode.value)
const activeViewportRef = computed(() =>
  isCompareMode.value ? lightboxCompareRef.value : lightboxPagerRef.value
)
const webglCanvasVisible = computed(
  () =>
    !heroAnimating.value &&
    !(pagerRestoreHidden.value && !isCompareMode.value) &&
    photoSession.webglAvailable.value
)

watch(
  webglCanvasRef,
  (canvas) => {
    photoSession.surface.attachCanvas(canvas)
  },
  { flush: 'post' }
)
// 详情抽屉是否打开由历史快照决定，浏览器返回和界面按钮都能驱动同一个状态。
const mobileDetailsOpen = computed(
  () => overlayHistory.snapshot.value.overlay === 'lightbox-details'
)
let verticalGestureOffset = 0
let verticalGesturePhase: VerticalGesturePhase = 'idle'
let verticalGestureRafId: number | null = null
let pendingVerticalGestureOffset: number | null = null
let verticalGestureResetTimer: number | null = null
// 下拉关闭会先消费暗房历史，再异步启动退场动画；这里暂存松手时的视觉偏移。
let pendingExitGestureOffset: number | null = null
// chrome 显隐与沉浸模式分离；共享状态让紧凑窗口的 App Header 与暗房控件同步。
const isLightboxChromeVisible = computed(() => store.lightbox.chromeVisible)
let pendingTouchTapTimer: number | null = null
let immersiveChromeHideTimer: number | null = null
// inputType 记录打开来源；这里单独记录会话内最近一次指针模态，支持混合触控设备切换。
const activeInputType = ref<GalleryInputType>('mouse')
// 暗房工具栏紧凑模式与窗口级紧凑状态保持一致。
const isToolbarCompressed = computed(() => store.isCompactWindow)
const { t } = useI18n()

watch(isToolbarCompressed, (compressed) => {
  if (!compressed) {
    // 详情抽屉只属于紧凑工具栏，窗口变宽时同步消费其历史层。
    closeMobileDetails()
  } else if (isCompareMode.value) {
    // 双图对比仅面向桌面宽屏；窗口缩窄时平滑回到单图暗房。
    void lightbox.exitCompareMode()
  }
})

// 删除、筛选或排序变化导致列表变动时，校准双图对比槽位索引或自动补位；普通翻页加载与评分 patch 不触发补位。
watch(
  () => [store.queryVersion, store.totalCount],
  () => {
    if (store.lightbox.isOpen && isCompareMode.value && !store.lightbox.isClosing) {
      void lightbox.reconcileCompareState()
    }
  }
)

// 切图时重置交互；图片准备和预加载由会话服务统一协调。
watch(
  () => store.selection.activeIndex,
  (newIndex, oldIndex) => {
    if (!store.lightbox.isOpen || newIndex === undefined || isCompareMode.value) {
      return
    }

    if (newIndex !== oldIndex) {
      clearPendingTouchTap()
      store.resetLightboxView()
    }
  },
  { immediate: true }
)

const isImmersive = computed(() => store.lightbox.isImmersive)
const isClosing = computed(() => store.lightbox.isClosing)
const mediaSurfaceClass = computed(() => [
  animationsEnabled.value ? 'transition-opacity duration-[180ms]' : '',
  isClosing.value ? 'opacity-0' : 'opacity-100',
])
// 普通桌面模式给工具栏和底片栏留出真实布局空间；紧凑/沉浸模式继续覆盖媒体。
const isReservedDesktopLayout = computed(() => !store.isCompactWindow && !isImmersive.value)
const isTouchInput = computed(() => isGalleryTouchInput(activeInputType.value))
// 只有窄屏触摸采用相册式“轻点切换界面”的沉浸交互；宽屏触摸保留工作区控件。
const canToggleChromeByTap = computed(() => store.isCompactWindow && isTouchInput.value)
// 纵向相册手势只在紧凑触摸暗房且详情层未覆盖媒体时启用。
const canUseVerticalGesture = computed(
  () =>
    store.isCompactWindow &&
    isTouchInput.value &&
    !isClosing.value &&
    !mobileDetailsOpen.value &&
    store.lightbox.isOpen
)
// 底片栏属于窗口级布局；它必须跟随整个应用窗口，而不是暗房中间内容区。
const showFilmstrip = computed(() => !store.isCompactWindow && store.lightbox.showFilmstrip)
const fitMode = computed(() =>
  isCompareMode.value
    ? store.lightbox.compare[store.lightbox.compare.activeSide].fitMode
    : store.lightbox.fitMode
)
const currentAsset = computed(() => {
  const currentIndex = store.selection.activeIndex
  if (currentIndex === undefined) {
    return null
  }

  return store.getAssetAt(currentIndex)
})
const canGoToPrevious = computed(() => (store.selection.activeIndex ?? 0) > 0)
const canGoToNext = computed(() => (store.selection.activeIndex ?? 0) < store.totalCount - 1)
// 缩放、适屏、1:1 都是静态图查看语义；视频在灯箱里保持原生播放器行为；对比模式仅承载静态图。
const isZoomableAsset = computed(() => isCompareMode.value || currentAsset.value?.type !== 'video')
const lightboxRootClass = computed(() => {
  const immersive = isImmersive.value
  const closing = store.lightbox.isClosing
  let cls = immersive
    ? 'lightbox-immersive-surface dark fixed inset-0 z-40 flex overflow-hidden shadow-2xl'
    : 'absolute inset-0 z-10 flex h-full w-full overflow-hidden'
  if (!store.isCompactWindow) {
    cls += ' px-[1px]'
  }
  if (immersive && closing) {
    cls += ' pointer-events-none opacity-0'
    if (animationsEnabled.value) {
      cls += ' transition-opacity duration-[280ms] ease-out'
    }
  }
  return cls
})

watch(
  () => store.lightbox.isOpen,
  (isOpen) => {
    clearPendingTouchTap()
    if (!isOpen) {
      clearImmersiveChromeHideTimer()
      resetVerticalGestureSurface()
      return
    }

    activeInputType.value = store.lightbox.inputType
  },
  { immediate: true }
)

watch(canToggleChromeByTap, (canToggle) => {
  if (!canToggle && !store.lightbox.chromeVisible) {
    // 离开窄屏触摸环境后恢复工作区控件，避免 Header 被永久留在隐藏状态。
    store.setLightboxChromeVisible(true)
  }
})

watch(
  () => overlayHistory.snapshot.value.overlay,
  (overlay, previousOverlay) => {
    // 路由先完成历史回退，动画只在真正离开暗房层时启动，避免详情关闭误触发退场。
    if (
      isGalleryLightboxOverlay(previousOverlay) &&
      !isGalleryLightboxOverlay(overlay) &&
      store.lightbox.isOpen
    ) {
      animateClose()
    }
  }
)

function handleLightboxPointerDown(event: PointerEvent) {
  activeInputType.value = normalizeGalleryInputType(event.pointerType)
}

// 底片栏拖拽期间让整个暗房区域保持“可移动”手势，避免起手离开缩略图时系统闪出禁用图标。
function handleLightboxDragOver(event: DragEvent) {
  if (!isCompareMode.value || !hasCompareAssetDrag(event)) {
    return
  }
  event.preventDefault()
  if (event.dataTransfer) {
    event.dataTransfer.dropEffect = 'move'
  }
}

// 落在左右画布之外（如底片栏或工具栏）时只拦截默认行为并收尾拖拽态。
function handleLightboxDrop(event: DragEvent) {
  if (!isCompareMode.value || !hasCompareAssetDrag(event)) {
    return
  }
  event.preventDefault()
  endCompareAssetDrag()
}

const throttledPrevious = useThrottleFn(() => {
  if (store.lightbox.isOpen) {
    lightbox.goToPrevious()
  }
}, 200)

const throttledNext = useThrottleFn(() => {
  if (store.lightbox.isOpen) {
    lightbox.goToNext()
  }
}, 200)

const throttledZoomIn = useThrottleFn(() => {
  if (store.lightbox.isOpen) {
    void activeViewportRef.value?.zoomIn()
  }
}, 60)

const throttledZoomOut = useThrottleFn(() => {
  if (store.lightbox.isOpen) {
    void activeViewportRef.value?.zoomOut()
  }
}, 60)

function enterImmersive() {
  if (isImmersive.value) {
    return
  }

  clearImmersiveChromeHideTimer()
  if (mobileDetailsOpen.value) {
    closeMobileDetails()
  }
  lightbox.setImmersive(true)
}

function exitImmersive() {
  if (!isImmersive.value) {
    return
  }

  clearImmersiveChromeHideTimer()
  lightbox.setImmersive(false)
}

// 无动效时立即关闭；有动效时延后清理焦点，避免反向 hero 动画失去来源卡片。
function animateClose() {
  clearPendingTouchTap()

  if (store.lightbox.isClosing) {
    pendingExitGestureOffset = null
    return
  }

  const exitGestureOffset = pendingExitGestureOffset
  pendingExitGestureOffset = null

  // 暗房关闭后保留当前选择；没有选择时才清理临时焦点，两种关闭路径使用同一规则。
  const shouldClearBrowseFocus = store.selectedCount === 0
  const finishClose = () => {
    lightbox.closeLightbox()
    if (shouldClearBrowseFocus) {
      store.clearActiveAsset()
    }
  }

  if (!firstFrameReady.value || !animationsEnabled.value) {
    finishClose()
    return
  }

  store.setLightboxClosing(true)

  let didReverseHero = false
  // 对比模式直接走平滑淡出退场；单图模式由 gallery 同步读取 cardRect 启动反向 Hero。
  const activeIndex = store.selection.activeIndex
  if (!isCompareMode.value && activeIndex !== undefined) {
    const galleryContent = props.galleryContentRef
    if (galleryContent) {
      const cardRect = galleryContent.getCardRect(activeIndex)
      const asset = store.getAssetAt(activeIndex)
      const heroViewport = getHeroViewport()
      if (cardRect && asset && heroViewport) {
        let fromRect = computeLightboxHeroRect(
          heroViewport.rect,
          asset.width ?? 1,
          asset.height ?? 1,
          heroViewport.padding
        )
        if (exitGestureOffset !== null) {
          fromRect = transformHeroRectForVerticalGesture(fromRect, exitGestureOffset)
        }
        startExitReverseHero(fromRect, cardRect, galleryApi.getThumbnailUrl(asset.hash))
        didReverseHero = true
      }
    }
  }

  const delay = didReverseHero ? CLOSE_AFTER_REVERSE_HERO_MS : CLOSE_AFTER_NO_HERO_MS
  window.setTimeout(finishClose, delay)
}

// Hero 的目标区域必须和图片实际可见的 viewport 一致，避免普通桌面模式落到上下 chrome 下方。
function getHeroViewport(): HeroViewport | null {
  const mediaViewport = mediaViewportRef.value
  const root = lightboxRootRef.value
  const element = isReservedDesktopLayout.value ? (mediaViewport ?? root) : root
  if (!element) {
    return null
  }

  const rootViewportPadding = store.isCompactWindow ? 0 : LIGHTBOX_VIEWPORT_PADDING

  return {
    rect: element.getBoundingClientRect(),
    padding: element === mediaViewport ? 0 : rootViewportPadding,
  }
}

function getVerticalGestureViewportHeight(): number {
  return Math.max(
    mediaViewportRef.value?.clientHeight ??
      (typeof window !== 'undefined' ? window.innerHeight : 1),
    1
  )
}

function getVerticalGestureFadeProgress(offsetY: number): number {
  const positiveOffset = Math.max(offsetY, 0)
  return Math.min(positiveOffset / Math.max(getVerticalGestureViewportHeight() * 0.65, 240), 1)
}

function getVerticalGestureScale(offsetY: number): number {
  return 1 - getVerticalGestureFadeProgress(offsetY) * 0.04
}

function transformHeroRectForVerticalGesture(rect: DOMRect, offsetY: number): DOMRect {
  const positiveOffset = Math.max(offsetY, 0)
  const scale = getVerticalGestureScale(positiveOffset)
  const width = rect.width * scale
  const height = rect.height * scale

  // mediaGestureSurface 的 transform-origin 是中心点；Hero 起点同步应用同一组缩放和下移。
  return new DOMRect(
    rect.left + (rect.width - width) / 2,
    rect.top + positiveOffset + (rect.height - height) / 2,
    width,
    height
  )
}

function clearVerticalGestureFrame() {
  if (verticalGestureRafId !== null) {
    cancelAnimationFrame(verticalGestureRafId)
    verticalGestureRafId = null
  }
  pendingVerticalGestureOffset = null
}

function applyVerticalGestureSurfaceStyle(offsetY: number, phase: VerticalGesturePhase) {
  const surface = mediaGestureSurfaceRef.value
  if (!surface) {
    return
  }

  const positiveOffset = Math.max(offsetY, 0)
  const scale = getVerticalGestureScale(positiveOffset)
  const fadeProgress = getVerticalGestureFadeProgress(positiveOffset)

  surface.style.transform = `translate3d(0, ${positiveOffset}px, 0) scale(${scale})`
  surface.style.opacity = isClosing.value ? '0' : String(1 - fadeProgress * 0.28)
  surface.style.transition = isClosing.value
    ? 'none'
    : phase === 'dragging'
      ? 'none'
      : `transform ${VERTICAL_GESTURE_SNAPBACK_MS}ms cubic-bezier(0.16, 1, 0.3, 1), opacity ${VERTICAL_GESTURE_SNAPBACK_MS}ms ease-out`
  surface.style.willChange = phase === 'idle' ? 'auto' : 'transform, opacity'
}

function clearVerticalGestureSurfaceStyles() {
  const surface = mediaGestureSurfaceRef.value
  if (!surface) {
    return
  }

  surface.style.removeProperty('transform')
  surface.style.removeProperty('opacity')
  surface.style.removeProperty('transition')
  surface.style.removeProperty('will-change')
}

function queueVerticalGestureSurfaceUpdate(offsetY: number) {
  pendingVerticalGestureOffset = offsetY
  if (verticalGestureRafId !== null) {
    return
  }

  verticalGestureRafId = requestAnimationFrame(() => {
    verticalGestureRafId = null
    const pendingOffset = pendingVerticalGestureOffset
    pendingVerticalGestureOffset = null
    if (pendingOffset !== null && verticalGesturePhase === 'dragging') {
      applyVerticalGestureSurfaceStyle(pendingOffset, 'dragging')
    }
  })
}

function clearVerticalGestureResetTimer() {
  if (verticalGestureResetTimer !== null) {
    window.clearTimeout(verticalGestureResetTimer)
    verticalGestureResetTimer = null
  }
}

function resetVerticalGestureSurface() {
  clearVerticalGestureResetTimer()
  clearVerticalGestureFrame()
  pendingExitGestureOffset = null
  verticalGestureOffset = 0
  verticalGesturePhase = 'idle'
  clearVerticalGestureSurfaceStyles()
}

function settleVerticalGestureBack(offsetY: number) {
  clearVerticalGestureResetTimer()
  clearVerticalGestureFrame()
  verticalGestureOffset = offsetY
  verticalGesturePhase = 'settling'
  applyVerticalGestureSurfaceStyle(offsetY, 'settling')

  verticalGestureRafId = requestAnimationFrame(() => {
    verticalGestureRafId = null
    if (verticalGesturePhase !== 'settling') {
      return
    }

    verticalGestureOffset = 0
    applyVerticalGestureSurfaceStyle(0, 'settling')
    verticalGestureResetTimer = window.setTimeout(() => {
      verticalGestureResetTimer = null
      if (verticalGestureOffset === 0 && verticalGesturePhase === 'settling') {
        verticalGesturePhase = 'idle'
        clearVerticalGestureSurfaceStyles()
      }
    }, VERTICAL_GESTURE_SNAPBACK_MS)
  })
}

function handleVerticalGestureMove(offsetY: number) {
  clearVerticalGestureResetTimer()
  verticalGestureOffset = offsetY
  verticalGesturePhase = 'dragging'
  queueVerticalGestureSurfaceUpdate(offsetY)
}

function handleVerticalGestureCancel(offsetY: number) {
  settleVerticalGestureBack(offsetY)
}

function handleVerticalGestureCommit(action: LightboxVerticalGestureAction, offsetY: number) {
  clearVerticalGestureResetTimer()

  if (action === 'details') {
    // 上滑打开详情时先让媒体回到原位，抽屉由 MobileDrawer 自己执行进入动画。
    settleVerticalGestureBack(offsetY)
    handleToolbarToggleDetails()
    return
  }

  pendingExitGestureOffset = Math.max(offsetY, 0)
  // 保留松手时的媒体位置，等退场 Hero 以同一个几何状态接管，避免中间再发生一次位移。
  clearVerticalGestureFrame()
  verticalGesturePhase = 'settling'
  verticalGestureOffset = Math.max(offsetY, 0)
  applyVerticalGestureSurfaceStyle(verticalGestureOffset, 'settling')
  requestClose()
}

watch(isClosing, (closing) => {
  if (!closing || (verticalGesturePhase === 'idle' && verticalGestureOffset === 0)) {
    return
  }

  // 只有垂直手势触发的关闭才需要用内联透明度覆盖媒体容器的 opacity-0 class。
  applyVerticalGestureSurfaceStyle(verticalGestureOffset, 'settling')
})

// 工具栏、背景点击和 Escape 共用“退出暗房”入口，不改变跨页面来源。
function requestClose() {
  clearImmersiveChromeHideTimer()
  if (isGalleryLightboxOverlay(overlayHistory.snapshot.value.overlay)) {
    void overlayHistory.closeLightboxOverlay()
    return
  }

  animateClose()
}

function handleToolbarFit() {
  if (!isZoomableAsset.value) {
    return
  }
  void activeViewportRef.value?.showFitMode()
}

function handleToolbarActual() {
  if (!isZoomableAsset.value) {
    return
  }
  void activeViewportRef.value?.showActualSize()
}

function handleToolbarZoomIn() {
  if (!isZoomableAsset.value) {
    return
  }
  void activeViewportRef.value?.zoomIn()
}

function handleToolbarZoomOut() {
  if (!isZoomableAsset.value) {
    return
  }
  void activeViewportRef.value?.zoomOut()
}

function handleToolbarRotate(deltaDegrees: number) {
  if (!isZoomableAsset.value) {
    return
  }
  lightbox.rotateView(deltaDegrees)
}

function handleToolbarToggleCompare() {
  if (!isCompareMode.value && !lightbox.canEnterCompareInLightbox.value) {
    return
  }
  void lightbox.toggleCompareMode()
}

function handleToolbarToggleCompareSync() {
  lightbox.toggleCompareSyncViewport()
}

function handleToolbarSwapCompare() {
  void lightbox.swapComparePanes()
}

function handleToolbarToggleFilmstrip() {
  if (isImmersive.value && !isLightboxChromeVisible.value) {
    // Tab 在纯图片状态下承担“召回底片栏”的职责；不改变用户退出沉浸后的偏好。
    store.setLightboxChromeVisible(true)
    if (!store.lightbox.showFilmstrip) {
      lightbox.toggleFilmstrip()
    }
    scheduleImmersiveChromeHide()
    return
  }

  lightbox.toggleFilmstrip()
}

// 紧凑工具栏的详情按钮使用独立历史层，不影响暗房本身的返回层级。
function handleToolbarToggleDetails() {
  if (!isToolbarCompressed.value) {
    return
  }

  if (mobileDetailsOpen.value) {
    // 已打开时回退一层，保留暗房本身的历史项。
    closeMobileDetails()
    return
  }

  // 未打开时新增详情层，让系统返回手势只关闭详情抽屉。
  const assetId = currentAsset.value?.id ?? store.selection.activeAssetId
  void overlayHistory.openLightboxDetails(assetId)
}

// 详情关闭只消费详情层，不直接关闭暗房。
function closeMobileDetails() {
  void overlayHistory.closeLightboxDetails()
}

function clearPendingTouchTap() {
  if (pendingTouchTapTimer !== null) {
    window.clearTimeout(pendingTouchTapTimer)
    pendingTouchTapTimer = null
  }
}

function clearImmersiveChromeHideTimer() {
  if (immersiveChromeHideTimer !== null) {
    window.clearTimeout(immersiveChromeHideTimer)
    immersiveChromeHideTimer = null
  }
}

function hideLightboxChrome() {
  clearImmersiveChromeHideTimer()
  store.setLightboxChromeVisible(false)
  closeMobileDetails()
}

function scheduleImmersiveChromeHide() {
  if (
    !isImmersive.value ||
    isClosing.value ||
    !store.lightbox.isOpen ||
    !isLightboxChromeVisible.value
  ) {
    return
  }

  if (immersiveChromeHideTimer !== null) {
    return
  }

  immersiveChromeHideTimer = window.setTimeout(() => {
    immersiveChromeHideTimer = null
    if (
      isImmersive.value &&
      !isClosing.value &&
      store.lightbox.isOpen &&
      isLightboxChromeVisible.value
    ) {
      hideLightboxChrome()
    }
  }, IMMERSIVE_CHROME_HIDE_DELAY_MS)
}

function isLightboxChromeTarget(target: EventTarget | null): boolean {
  return target instanceof Element && target.closest('[data-lightbox-chrome]') !== null
}

function handleLightboxPointerMove(event: PointerEvent) {
  // 触摸和手写笔继续使用现有的点按/手势语义，不参与桌面边缘唤出。
  if (event.pointerType !== 'mouse' || !isImmersive.value || isClosing.value) {
    return
  }

  const nearVerticalEdge =
    event.clientY <= IMMERSIVE_CHROME_EDGE_ZONE_PX ||
    event.clientY >= window.innerHeight - IMMERSIVE_CHROME_EDGE_ZONE_PX

  if (nearVerticalEdge || isLightboxChromeTarget(event.target)) {
    clearImmersiveChromeHideTimer()
    if (!isLightboxChromeVisible.value) {
      store.setLightboxChromeVisible(true)
    }
    return
  }

  scheduleImmersiveChromeHide()
}

function toggleLightboxChrome() {
  const visible = !store.lightbox.chromeVisible
  if (visible) {
    clearImmersiveChromeHideTimer()
    store.setLightboxChromeVisible(true)
  } else {
    hideLightboxChrome()
  }
}

function scheduleSingleTouchTap() {
  clearPendingTouchTap()
  pendingTouchTapTimer = window.setTimeout(() => {
    pendingTouchTapTimer = null
    if (!store.lightbox.isOpen || isClosing.value || !canToggleChromeByTap.value) {
      return
    }

    toggleLightboxChrome()
  }, TOUCH_SINGLE_TAP_DELAY_MS)
}

// 视频画面单击仍需先让原生播放按钮完成 click，再切换图库 chrome，避免 controls 提前卸载。
function scheduleVideoChromeToggle() {
  clearPendingTouchTap()
  pendingTouchTapTimer = window.setTimeout(() => {
    pendingTouchTapTimer = null
    if (!store.lightbox.isOpen || isClosing.value || !canToggleChromeByTap.value) {
      return
    }

    toggleLightboxChrome()
  }, 0)
}

function handleTouchTap(isDoubleTap: boolean) {
  if (isClosing.value) {
    clearPendingTouchTap()
    return
  }

  if (!canToggleChromeByTap.value) {
    clearPendingTouchTap()
    return
  }

  // 视频不参与双击缩放；单击先让原生播放器处理，再切换图库 chrome。
  if (!isZoomableAsset.value) {
    scheduleVideoChromeToggle()
    return
  }

  if (isDoubleTap) {
    clearPendingTouchTap()
    // Pager 已经完成双击缩放；双击在窄屏触摸下同时进入纯图片状态。
    store.setLightboxChromeVisible(false)
    closeMobileDetails()
    return
  }

  scheduleSingleTouchTap()
}

function handleToolbarToggleImmersive() {
  if (isImmersive.value) {
    exitImmersive()
  } else {
    enterImmersive()
  }
}

function handleImageContextMenu(event: MouseEvent) {
  const asset = currentAsset.value
  const currentIndex = store.selection.activeIndex
  if (!asset || currentIndex === undefined) {
    return
  }

  void gallerySelection.handleAssetContextMenu(asset, event, currentIndex)
}

function handleMediaContextMenu(event: MouseEvent) {
  if (!currentAsset.value || isGalleryTouchContextMenu(event, activeInputType.value)) {
    // ContextMenuTrigger 仍保持挂载，但无资产或触摸长按不应打开桌面右键菜单。
    event.preventDefault()
    event.stopPropagation()
    return
  }

  // 对比模式下由各槽位在 contextmenu 阶段先切换焦点并同步单选，避免外层用旧焦点覆盖。
  if (isCompareMode.value) {
    return
  }

  handleImageContextMenu(event)
}

function handleComparePaneContextMenu(side: LightboxCompareSide, event: MouseEvent) {
  if (isGalleryTouchContextMenu(event, activeInputType.value)) {
    event.preventDefault()
    event.stopPropagation()
    return
  }
  void lightbox.setCompareActiveSide(side)
}

function handleMediaWheel(event: WheelEvent) {
  if (!store.lightbox.isOpen || !currentAsset.value || event.deltaY === 0) {
    return
  }

  if (
    isZoomableAsset.value &&
    (event.ctrlKey || (!isCompareMode.value && fitMode.value === 'actual'))
  ) {
    return
  }

  // 对比模式下需要缩放的滚轮（Ctrl+滚轮或悬停在放大槽上）已被 pane stopPropagation 拦截；
  // 落到这里说明当前处于适屏态，滚轮统一切换当前激活槽位的上一张/下一张。
  event.preventDefault()

  if (event.deltaY > 0) {
    lightbox.goToNext()
  } else {
    lightbox.goToPrevious()
  }
}

function handleKeydown(event: KeyboardEvent) {
  if (
    !store.lightbox.isOpen ||
    store.lightbox.isClosing ||
    event.defaultPrevented ||
    event.isComposing ||
    isEditableTarget(event.target)
  ) {
    return
  }

  if (event.key === 'Escape') {
    event.preventDefault()
    // Escape 按覆盖层层级退出：详情抽屉 -> 沉浸模式 -> 暗房。
    if (mobileDetailsOpen.value) {
      closeMobileDetails()
    } else if (isImmersive.value) {
      exitImmersive()
    } else {
      requestClose()
    }
    return
  }

  // 暗房打开期间阻止非输入态 Ctrl+A 选中背后的网页文字。
  if (isSelectAllShortcut(event)) {
    event.preventDefault()
    return
  }

  if (!firstFrameReady.value) return

  if (!keyboardContext.canHandleShortcut(event, 'lightbox')) return

  // 切换文件夹时，查询完成并重定位前仍可能保留旧选区；只暂停写操作，不阻断浏览。
  const canEditSelection =
    store.queryStatus === 'idle' &&
    store.selection.selectedIds.size > 0 &&
    currentAsset.value !== null &&
    currentAsset.value.id === store.selection.activeAssetId

  if ((event.ctrlKey || event.metaKey) && event.shiftKey) {
    const key = event.key.toLowerCase()
    if (key === 'c') {
      event.preventDefault()
      void assetActions.copySelectedAssetTags()
      return
    }
    if (key === 'v') {
      event.preventDefault()
      if (!canEditSelection) return
      void assetActions.pasteCopiedTagsToSelection()
      return
    }
  }

  if (
    (event.ctrlKey || event.metaKey) &&
    !event.shiftKey &&
    // 灯箱普通 Ctrl+C 会写入宿主机剪贴板，远端应保留浏览器默认行为。
    isLocalAccess() &&
    event.key.toLowerCase() === 'c' &&
    store.selection.selectedIds.size > 0
  ) {
    event.preventDefault()
    void assetActions.handleCopyAssetsToClipboard()
    return
  }

  if (event.ctrlKey || event.metaKey) return

  switch (event.key) {
    case 'ArrowLeft':
      event.preventDefault()
      throttledPrevious()
      return
    case 'ArrowRight':
      event.preventDefault()
      throttledNext()
      return
    case 'ArrowUp':
    case 'ArrowDown':
      if (isCompareMode.value) {
        event.preventDefault()
        void lightbox.toggleCompareActiveSide()
      }
      return
    case 'c':
    case 'C':
      if (!store.isCompactWindow) {
        event.preventDefault()
        handleToolbarToggleCompare()
      }
      return
    case 's':
    case 'S':
      if (isCompareMode.value) {
        event.preventDefault()
        handleToolbarSwapCompare()
      }
      return
    case 'f':
    case 'F':
      event.preventDefault()
      handleToolbarToggleImmersive()
      return
    case 'Tab':
      // 控件上的 Tab 和 Shift+Tab 保留原生焦点导航。
      if (event.shiftKey || event.target !== document.body) return
      event.preventDefault()
      handleToolbarToggleFilmstrip()
      return
    case '0':
      event.preventDefault()
      if (!canEditSelection) return
      // 让 0~5 与 Lightroom 的审片习惯保持一致；缩放切换改由 Z 负责。
      void assetActions.clearSelectedAssetsRating()
      return
    case '1':
    case '2':
    case '3':
    case '4':
    case '5':
      event.preventDefault()
      if (!canEditSelection) return
      void assetActions.setSelectedAssetsRating(Number(event.key))
      return
    case 'z':
    case 'Z':
      event.preventDefault()
      if (isZoomableAsset.value) {
        if (isCompareMode.value) {
          if (fitMode.value === 'contain') {
            void lightboxCompareRef.value?.showActualSize()
          } else {
            void lightboxCompareRef.value?.showFitMode()
          }
        } else {
          lightbox.toggleFitActual()
        }
      }
      return
    case 'x':
    case 'X':
      event.preventDefault()
      if (!canEditSelection) return
      if (currentAsset.value?.reviewFlag === 'rejected') {
        void assetActions.clearSelectedAssetsRejected()
      } else {
        void assetActions.setSelectedAssetsRejected()
      }
      return
    case 'Delete':
      if (event.repeat) {
        event.preventDefault()
        return
      }
      if (canEditSelection) {
        event.preventDefault()
        void assetActions.requestDeleteAssets()
      }
      return
    case '=':
    case '+':
      event.preventDefault()
      if (isZoomableAsset.value) {
        throttledZoomIn()
      }
      return
    case '-':
    case '_':
      event.preventDefault()
      if (isZoomableAsset.value) {
        throttledZoomOut()
      }
      return
    default:
      if (event.code === 'NumpadAdd' && isZoomableAsset.value) {
        event.preventDefault()
        throttledZoomIn()
      } else if (event.code === 'NumpadSubtract' && isZoomableAsset.value) {
        event.preventDefault()
        throttledZoomOut()
      }
  }
}

const heroOverlay = ref<{ thumbnailUrl: string } | null>(null)
const heroOverlayRef = ref<HTMLImageElement | null>(null)
const heroOverlayStyle = ref<Record<string, string>>({})
let heroRafId: number | null = null

const reverseHeroOverlay = ref<{ thumbnailUrl: string } | null>(null)
const reverseHeroOverlayStyle = ref<Record<string, string>>({})
let reverseHeroRafId: number | null = null

function startEnterHero(thumbnailReady: boolean) {
  const hero = consumeHero()
  if (!hero || !thumbnailReady) {
    endHeroAnimation()
    return
  }

  const heroViewport = getHeroViewport()
  if (!heroViewport) {
    endHeroAnimation()
    return
  }

  const toRect = computeLightboxHeroRect(
    heroViewport.rect,
    hero.width,
    hero.height,
    heroViewport.padding
  )

  heroOverlay.value = { thumbnailUrl: hero.thumbnailUrl }
  heroOverlayStyle.value = rectToFixedStyle(hero.rect, 'none')

  heroRafId = requestAnimationFrame(() => {
    heroRafId = requestAnimationFrame(async () => {
      heroRafId = null
      const overlay = heroOverlayRef.value
      if (!overlay) return
      heroOverlayStyle.value = rectToFixedStyle(toRect, 'enter')
      await nextTick()
      // 等实际过渡完成；起止位置相同或过渡被取消时也能正常完成交接。
      await Promise.all(
        overlay.getAnimations().map((animation) => animation.finished.catch(() => {}))
      )
      if (overlay === heroOverlayRef.value) finishEnterHero()
    })
  })
}

function finishEnterHero() {
  heroOverlay.value = null
  endHeroAnimation()
}

function startExitReverseHero(fromRect: DOMRect, toRect: DOMRect, thumbnailUrl: string) {
  reverseHeroOverlay.value = { thumbnailUrl }
  reverseHeroOverlayStyle.value = rectToFixedStyle(fromRect, 'none')

  reverseHeroRafId = requestAnimationFrame(() => {
    reverseHeroRafId = requestAnimationFrame(() => {
      reverseHeroOverlayStyle.value = rectToFixedStyle(toRect, 'exit')
    })
  })
}

function onReverseHeroTransitionEnd() {
  reverseHeroOverlay.value = null
}

async function handlePreviewReady(assetId: number, thumbnailReady: boolean) {
  if (assetId !== currentAsset.value?.id) return
  await nextTick()
  if (
    !lightboxRootRef.value ||
    !store.lightbox.isOpen ||
    store.lightbox.isClosing ||
    assetId !== currentAsset.value?.id
  ) {
    return
  }
  if (!firstFrameReady.value) {
    // 准备期间保留图库；首帧可用后立即显示暗房并启动入场 Hero。
    firstFrameReady.value = true
    startEnterHero(thumbnailReady)
    emit('preview-visible')
  }
}

async function handleComparePreviewReady(assetId: number) {
  if (
    assetId !== store.lightbox.compare.left.assetId &&
    assetId !== store.lightbox.compare.right.assetId
  ) {
    return
  }
  await nextTick()
  if (!lightboxRootRef.value || !store.lightbox.isOpen || store.lightbox.isClosing) {
    return
  }
  if (!firstFrameReady.value) {
    firstFrameReady.value = true
    endHeroAnimation()
    emit('preview-visible')
  }
}

function handlePagerRestoreHiddenChange(hidden: boolean) {
  pagerRestoreHidden.value = hidden
}

useEventListener(window, 'keydown', handleKeydown)
onUnmounted(() => {
  photoSession.surface.attachCanvas(null)
  clearPendingTouchTap()
  clearImmersiveChromeHideTimer()
  clearVerticalGestureResetTimer()
  clearVerticalGestureFrame()
  pendingExitGestureOffset = null
  clearVerticalGestureSurfaceStyles()
  endHeroAnimation()
  if (heroRafId !== null) cancelAnimationFrame(heroRafId)
  if (reverseHeroRafId !== null) cancelAnimationFrame(reverseHeroRafId)
})
</script>

<template>
  <Teleport to="body" :disabled="!isImmersive">
    <div
      ref="lightboxRootRef"
      data-gallery-keyboard-scope="lightbox"
      class="lightbox-container"
      :class="lightboxRootClass"
      :style="!firstFrameReady ? { visibility: 'hidden' } : undefined"
      :inert="!firstFrameReady"
      :aria-hidden="!firstFrameReady ? true : undefined"
      style="--surface-opacity-scale: 0.96"
      @click.self="requestClose"
      @pointerdown.capture="handleLightboxPointerDown"
      @pointermove="handleLightboxPointerMove"
      @dragover="handleLightboxDragOver"
      @drop="handleLightboxDrop"
    >
      <div
        class="relative h-full min-h-0 w-full"
        :class="isReservedDesktopLayout ? 'flex flex-col' : ''"
      >
        <Transition
          :css="animationsEnabled"
          appear
          enter-active-class="transition-opacity duration-[200ms] ease-out"
          enter-from-class="opacity-0"
          enter-to-class="opacity-100"
          leave-active-class="transition-opacity duration-[160ms] ease-in"
          leave-from-class="opacity-100"
          leave-to-class="opacity-0"
        >
          <div
            v-if="isLightboxChromeVisible && !isClosing"
            data-lightbox-chrome
            class="pointer-events-auto z-30"
            :class="isReservedDesktopLayout ? 'relative shrink-0' : 'absolute inset-x-0 top-0'"
            :style="!isReservedDesktopLayout ? { paddingTop: 'var(--app-safe-top)' } : undefined"
          >
            <LightboxToolbar
              :compressed="isToolbarCompressed"
              :details-open="mobileDetailsOpen"
              :can-compare="lightbox.canEnterCompareInLightbox.value"
              @back="requestClose"
              @fit="handleToolbarFit"
              @actual="handleToolbarActual"
              @zoom-in="handleToolbarZoomIn"
              @zoom-out="handleToolbarZoomOut"
              @rotate="handleToolbarRotate"
              @toggle-compare="handleToolbarToggleCompare"
              @toggle-compare-sync="handleToolbarToggleCompareSync"
              @swap-compare="handleToolbarSwapCompare"
              @toggle-filmstrip="handleToolbarToggleFilmstrip"
              @toggle-details="handleToolbarToggleDetails"
              @toggle-immersive="handleToolbarToggleImmersive"
            />
          </div>
        </Transition>

        <div
          ref="mediaViewportRef"
          class="min-h-0 min-w-0"
          :class="
            isReservedDesktopLayout
              ? 'relative flex-1 overflow-hidden'
              : 'absolute inset-0 overflow-hidden'
          "
        >
          <!-- Enter hero overlay 正在放大的图片处于媒体视口内 (z-10)，处于上下渐变栏下方 -->
          <img
            v-if="heroOverlay"
            ref="heroOverlayRef"
            :src="heroOverlay.thumbnailUrl"
            :style="heroOverlayStyle"
            class="pointer-events-none fixed z-10 rounded-[4px] object-cover"
            alt=""
          />

          <!-- Exit reverse hero overlay 正在飞回缩略图的图片也处于媒体视口内 (z-10)，处于上下渐变栏下方 -->
          <img
            v-if="reverseHeroOverlay"
            :src="reverseHeroOverlay.thumbnailUrl"
            :style="reverseHeroOverlayStyle"
            class="pointer-events-none fixed z-10 rounded-[4px] object-cover"
            alt=""
            @transitionend="onReverseHeroTransitionEnd"
          />

          <ContextMenu>
            <ContextMenuTrigger as-child :disabled="isTouchInput || !currentAsset">
              <div
                ref="mediaGestureSurfaceRef"
                class="absolute inset-0 z-0 overflow-hidden"
                :class="mediaSurfaceClass"
                @contextmenu.capture="handleMediaContextMenu"
                @wheel="handleMediaWheel"
              >
                <LightboxCompareView
                  v-if="isCompareMode"
                  ref="lightboxCompareRef"
                  :immersive="isImmersive"
                  @preview-ready="handleComparePreviewReady"
                  @pane-context-menu="handleComparePaneContextMenu"
                />
                <!-- Pager 负责媒体轨道，按钮保持在轨道外，避免随页面一起移动。 -->
                <LightboxPager
                  v-else
                  ref="lightboxPagerRef"
                  :vertical-gesture-enabled="canUseVerticalGesture"
                  :touch-chrome-enabled="canToggleChromeByTap"
                  @preview-ready="handlePreviewReady"
                  @restore-hidden-change="handlePagerRestoreHiddenChange"
                  @touch-tap="handleTouchTap"
                  @vertical-gesture-move="handleVerticalGestureMove"
                  @vertical-gesture-cancel="handleVerticalGestureCancel"
                  @vertical-gesture-commit="handleVerticalGestureCommit"
                />
                <!-- 共享 WebGL2 画布：单图与双图对比复用同一上下文，模式切换零闪烁、零纹理重建。 -->
                <canvas
                  ref="webglCanvasRef"
                  class="pointer-events-none absolute inset-0 z-[15] h-full w-full"
                  :style="{ visibility: webglCanvasVisible ? 'visible' : 'hidden' }"
                />
                <LightboxNavigationButtons
                  v-if="!isCompareMode"
                  :can-previous="canGoToPrevious"
                  :can-next="canGoToNext"
                  :immersive="isImmersive"
                  @previous="throttledPrevious"
                  @next="throttledNext"
                />
              </div>
            </ContextMenuTrigger>
            <ContextMenuContent v-if="currentAsset">
              <GalleryAssetContextMenuContent />
            </ContextMenuContent>
          </ContextMenu>
        </div>

        <!-- 普通桌面模式让底部 chrome 占据空间；紧凑/沉浸模式仍将其覆盖在媒体上。 -->
        <div
          class="pointer-events-none z-30 flex flex-col-reverse"
          :class="isReservedDesktopLayout ? 'relative shrink-0' : 'absolute inset-x-0 bottom-0'"
        >
          <Transition
            :css="animationsEnabled"
            appear
            enter-active-class="transition-opacity duration-[200ms] ease-out"
            enter-from-class="opacity-0"
            enter-to-class="opacity-100"
            leave-active-class="transition-opacity duration-[160ms] ease-in"
            leave-from-class="opacity-100"
            leave-to-class="opacity-0"
          >
            <div
              v-if="isLightboxChromeVisible && isToolbarCompressed && !isClosing"
              data-lightbox-chrome
              class="pointer-events-auto shrink-0"
            >
              <GalleryMobileActionBar variant="immersive" />
            </div>
          </Transition>

          <Transition
            :css="animationsEnabled"
            appear
            enter-active-class="transition-all duration-300"
            enter-from-class="translate-y-full opacity-0"
            enter-to-class="translate-y-0 opacity-100"
            leave-active-class="transition-all duration-300"
            leave-from-class="translate-y-0 opacity-100"
            leave-to-class="translate-y-full opacity-0"
          >
            <div
              v-if="isLightboxChromeVisible && showFilmstrip && !isClosing"
              data-lightbox-chrome
              class="pointer-events-auto shrink-0"
            >
              <LightboxFilmstrip />
            </div>
          </Transition>
        </div>

        <MobileDrawer
          :open="firstFrameReady && isToolbarCompressed && mobileDetailsOpen && !isClosing"
          side="bottom"
          :aria-label="t('gallery.details.title')"
          :close-on-escape="false"
          class="h-[82vh] max-h-[720px] rounded-t-2xl border-t border-border bg-background text-sidebar-foreground supports-[height:100dvh]:h-[82dvh]"
          @close="closeMobileDetails"
        >
          <div class="min-h-0 flex-1">
            <GalleryDetails />
          </div>
        </MobileDrawer>
      </div>
    </div>
  </Teleport>
</template>

<style scoped>
.lightbox-immersive-surface {
  background-color: #000;
  color-scheme: dark;
}
</style>
