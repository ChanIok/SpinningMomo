<script setup lang="ts">
import { computed } from 'vue'
import { useI18n } from '@/composables/useI18n'
import { useGalleryStore } from '../../store'
import { keysFor } from '../../input/shortcuts'
import { isEditableTarget } from '../../composables/useGalleryKeyboardContext'
import { useButtonActivation } from '../../composables/useButtonActivation'
import { cn } from '@/lib/utils'
import {
  ArrowLeftRight,
  ChevronLeft,
  Columns2,
  Flag,
  Film,
  Link2,
  RotateCw,
  Minimize,
  Maximize,
  Unlink2,
  ZoomOut,
  ZoomIn,
  Info,
} from '@lucide/vue'
import { Button } from '@/components/ui/button'
import { Popover, PopoverContent, PopoverTrigger } from '@/components/ui/popover'
import { Tooltip, TooltipContent, TooltipProvider, TooltipTrigger } from '@/components/ui/tooltip'
import GalleryShortcutHint from '../shortcuts/GalleryShortcutHint.vue'
import ReviewFilterPopover from '../tags/ReviewFilterPopover.vue'

const ACTUAL_SIZE_EPSILON = 0.001

const props = defineProps<{
  compressed?: boolean
  detailsOpen: boolean
  canCompare?: boolean
}>()

const emit = defineEmits<{
  back: []
  fit: []
  actual: []
  zoomIn: []
  zoomOut: []
  rotate: [deltaDegrees: number]
  toggleCompare: []
  toggleCompareSync: []
  swapCompare: []
  toggleFilmstrip: []
  toggleImmersive: []
  toggleDetails: []
}>()

const { t } = useI18n()
const store = useGalleryStore()
const activation = useButtonActivation()

const isCompareMode = computed(() => store.lightbox.mode === 'compare')
const compareState = computed(() => store.lightbox.compare)
const activeComparePane = computed(() => compareState.value[compareState.value.activeSide])
const compareSyncViewport = computed(() => compareState.value.syncViewport)
const compareLeftLabel = computed(() => {
  const leftIdx = compareState.value.left.index
  return leftIdx !== undefined ? `#${leftIdx + 1}` : '-'
})
const compareRightLabel = computed(() => {
  const rightIdx = compareState.value.right.index
  return rightIdx !== undefined ? `#${rightIdx + 1}` : '-'
})

const currentIndex = computed(() => store.selection.activeIndex ?? 0)
const totalCount = computed(() => store.totalCount)
const selectedCount = computed(() => store.selection.selectedIds.size)
const showFilmstrip = computed(() => store.lightbox.showFilmstrip)
const isImmersive = computed(() => store.lightbox.isImmersive)
const currentAsset = computed(() => {
  const currentIndex = store.selection.activeIndex
  if (currentIndex === undefined) {
    return null
  }

  return store.getAssetAt(currentIndex)
})
// 视频使用原生 controls，不适用灯箱图片的适屏/缩放语义；对比模式仅承载静态图。
const supportsZoom = computed(() => isCompareMode.value || currentAsset.value?.type !== 'video')
const supportsRotate = computed(
  () => isCompareMode.value || (currentAsset.value !== null && currentAsset.value.type !== 'video')
)
const hasRotateLeftShortcut = computed(
  () => keysFor('rotateLeft', store.gallerySettings.input.shortcuts).length > 0
)
const activeFitMode = computed(() =>
  isCompareMode.value ? activeComparePane.value.fitMode : store.lightbox.fitMode
)
const activeZoom = computed(() =>
  isCompareMode.value ? activeComparePane.value.zoom : store.lightbox.zoom
)
const isFitMode = computed(() => activeFitMode.value === 'contain')
const isActualSize = computed(
  () => activeFitMode.value === 'actual' && Math.abs(activeZoom.value - 1) <= ACTUAL_SIZE_EPSILON
)
const toolbarBackgroundClass = computed(() => {
  if (isImmersive.value) {
    // 黑底沉浸模式只保留轻量渐变，提升亮色图片上的控件可读性，不形成实色工具栏。
    return props.compressed
      ? 'h-16 bg-gradient-to-b from-black/35 via-black/10 to-transparent'
      : 'h-12 bg-gradient-to-b from-black/25 via-black/10 to-transparent'
  }

  if (props.compressed) {
    return 'h-16 bg-gradient-to-b from-background/55 via-background/35 to-transparent'
  }

  return 'h-12 bg-transparent'
})
const lightboxMode = computed(() => {
  if (!isCompareMode.value && currentAsset.value?.type === 'video') {
    return t('gallery.toolbar.filter.type.video')
  }

  if (isFitMode.value) {
    return t('gallery.lightbox.toolbar.fit')
  }

  return `${Math.round(activeZoom.value * 100)}%`
})

const hasReviewFilter = computed(
  () => (store.filter.ratings?.length ?? 0) > 0 || store.filter.reviewFlag !== undefined
)

/**
 * 工具条横跨两种形态：非紧凑且非沉浸时它是页内 chrome，和侧栏、图库工具栏落在同一片底上，
 * 交互态必须沿用 sidebar token；紧凑或沉浸时它压在媒体上，薄遮罩读不出来，只能用中性色。
 */
const isOverlayChrome = computed(() => props.compressed || isImmersive.value)
const toolbarVariant = computed(() =>
  isOverlayChrome.value ? ('ghost' as const) : ('sidebarGhost' as const)
)
/** 页内形态的悬停与焦点态由 sidebarGhost 自带，不需要额外类名。 */
const toolbarButtonClass = computed(() =>
  isOverlayChrome.value
    ? 'text-foreground transition-colors hover:bg-black/10 active:bg-black/15 dark:hover:bg-white/10 dark:active:bg-white/15'
    : ''
)
/**
 * 页内选中态与侧栏文件夹树同源。hover:bg-sidebar-accent 用来压住 sidebarGhost 自带的更浅悬停背景，
 * 否则悬停已选中的按钮时底色会从 8% 掉回 4%。
 */
const TOGGLE_ACTIVE_CHROME_CLASS =
  'bg-sidebar-accent font-medium text-primary hover:bg-sidebar-accent hover:text-primary [&_svg]:text-primary'
/** 浮层形态压在画面上，中性遮罩必须明显重于页内档位才读得出来。 */
const TOGGLE_ACTIVE_OVERLAY_CLASS =
  'bg-black/20 font-medium text-primary hover:bg-black/20 hover:text-primary active:bg-black/25 dark:bg-white/20 dark:hover:bg-white/20 dark:active:bg-white/25 [&_svg]:text-primary'
const toggleActiveClass = computed(() =>
  isOverlayChrome.value ? TOGGLE_ACTIVE_OVERLAY_CLASS : TOGGLE_ACTIVE_CHROME_CLASS
)
// 返回按钮两种模式共用：紧凑档保留 40×40 触屏热区与 20px 图标，桌面档与工具条其余控件同为 32×32 / 16px。
const backButtonSize = computed(() => (props.compressed ? ('icon' as const) : ('icon-sm' as const)))
const backButtonBoxClass = computed(() => props.compressed && 'h-10 w-10')
const backButtonIconClass = computed(() => (props.compressed ? 'size-5' : 'size-4'))

function handleRotate() {
  emit('rotate', 90)
}

function handleToolbarContextMenu(event: MouseEvent) {
  if (isEditableTarget(event.target)) {
    return
  }

  event.preventDefault()
}
</script>

<template>
  <div
    class="@container flex w-full items-start justify-between pr-[max(0.625rem,var(--app-safe-right))] pl-[max(0.625rem,var(--app-safe-left))] text-foreground transition-colors"
    :class="toolbarBackgroundClass"
    @contextmenu="handleToolbarContextMenu"
  >
    <!-- 触摸在抬起时激活；鼠标和键盘保留 click 语义。 -->
    <TooltipProvider :delay-duration="300">
      <!-- 左侧区域 -->
      <div class="flex h-12 min-w-0 items-center gap-3">
        <Tooltip>
          <TooltipTrigger as-child>
            <Button
              :variant="toolbarVariant"
              :size="backButtonSize"
              class="shrink-0"
              :class="cn(toolbarButtonClass, backButtonBoxClass)"
              :aria-label="t('gallery.lightbox.toolbar.backTitle')"
              @pointerdown="activation.onPointerDown"
              @pointermove="activation.onPointerMove"
              @pointerup="activation.onPointerUp($event, () => emit('back'), true)"
              @pointercancel="activation.onPointerCancel"
              @click="activation.onClick($event, () => emit('back'))"
            >
              <ChevronLeft :class="backButtonIconClass" :stroke-width="1.5" />
            </Button>
          </TooltipTrigger>
          <TooltipContent side="bottom" class="flex items-center gap-2">
            <span>{{ t('gallery.lightbox.toolbar.backTitle') }}</span>
            <GalleryShortcutHint action="escape" />
          </TooltipContent>
        </Tooltip>

        <!-- 宽屏模式下保留计数与模式信息 -->
        <div v-if="!props.compressed" class="flex min-w-0 items-center gap-3">
          <span v-if="isCompareMode" class="flex shrink-0 items-center gap-1.5 text-xs">
            <span
              :class="
                compareState.activeSide === 'left'
                  ? 'font-semibold text-primary'
                  : 'font-medium text-muted-foreground'
              "
            >
              {{ compareLeftLabel }}
            </span>
            <span class="text-muted-foreground/50">|</span>
            <span
              :class="
                compareState.activeSide === 'right'
                  ? 'font-semibold text-primary'
                  : 'font-medium text-muted-foreground'
              "
            >
              {{ compareRightLabel }}
            </span>
            <span class="font-medium text-muted-foreground">/ {{ totalCount }}</span>
          </span>
          <span v-else class="shrink-0 text-xs font-medium">{{
            `${currentIndex + 1} / ${totalCount}`
          }}</span>
          <span class="hidden truncate text-xs text-muted-foreground @min-[600px]:inline">{{
            lightboxMode
          }}</span>
          <span v-if="!isCompareMode && selectedCount > 0" class="shrink-0 text-xs text-primary">
            {{ t('gallery.lightbox.toolbar.selected') }} {{ selectedCount }}
          </span>
        </div>
      </div>

      <!-- 右侧控制区 -->
      <!-- 紧凑模式右侧：保持原本 h-10 w-10 按钮与 hover 外观，通过几何间距精准对齐中心 -->
      <div v-if="props.compressed" class="flex h-12 items-center gap-1.5 pr-1">
        <Tooltip>
          <TooltipTrigger as-child>
            <Button
              :variant="toolbarVariant"
              size="icon"
              class="h-10 w-10"
              :class="
                cn(toolbarButtonClass, props.detailsOpen && 'text-primary hover:text-primary')
              "
              :aria-label="t('gallery.lightbox.toolbar.detailsTitle')"
              @pointerdown="activation.onPointerDown"
              @pointermove="activation.onPointerMove"
              @pointerup="activation.onPointerUp($event, () => emit('toggleDetails'), true)"
              @pointercancel="activation.onPointerCancel"
              @click="activation.onClick($event, () => emit('toggleDetails'))"
            >
              <Info class="size-5" :stroke-width="1.5" />
            </Button>
          </TooltipTrigger>
          <TooltipContent side="bottom">
            {{ t('gallery.lightbox.toolbar.detailsTitle') }}
          </TooltipContent>
        </Tooltip>

        <Tooltip>
          <TooltipTrigger as-child>
            <Button
              :variant="toolbarVariant"
              size="icon"
              class="h-10 w-10"
              :class="toolbarButtonClass"
              :aria-label="
                isImmersive
                  ? t('gallery.lightbox.toolbar.exitImmersiveTitle')
                  : t('gallery.lightbox.toolbar.immersiveTitle')
              "
              @pointerdown="activation.onPointerDown"
              @pointermove="activation.onPointerMove"
              @pointerup="activation.onPointerUp($event, () => emit('toggleImmersive'), true)"
              @pointercancel="activation.onPointerCancel"
              @click="activation.onClick($event, () => emit('toggleImmersive'))"
            >
              <Minimize v-if="isImmersive" class="size-5" :stroke-width="1.5" />
              <Maximize v-else class="size-5" :stroke-width="1.5" />
            </Button>
          </TooltipTrigger>
          <TooltipContent side="bottom" class="flex items-center gap-2">
            <span>
              {{
                isImmersive
                  ? t('gallery.lightbox.toolbar.exitImmersiveTitle')
                  : t('gallery.lightbox.toolbar.immersiveTitle')
              }}
            </span>
            <GalleryShortcutHint action="toggleImmersive" />
          </TooltipContent>
        </Tooltip>
      </div>

      <!-- 桌面模式右侧：三阶渐进响应（>=600px 完整、420px~599px 图标、<420px 仅底片栏与沉浸） -->
      <!-- 外层是 items-start，三块区域必须各自声明同一行高，否则右侧会按最高的子按钮收缩并顶对齐 -->
      <!-- 全行只用 gap-2 一档间距，不再用 mr-2 表达分组：gap 与 margin 会叠加，组间距会变成 16px 的意外值 -->
      <div v-else class="flex h-12 items-center gap-2">
        <div class="hidden items-center gap-2 @min-[420px]:flex">
          <!-- 适屏与 1:1 文字按钮：>= 600px 显示 -->
          <div class="hidden items-center gap-2 @min-[600px]:flex">
            <Tooltip>
              <TooltipTrigger as-child>
                <Button
                  :variant="toolbarVariant"
                  class="h-8 px-2.5 text-xs"
                  :disabled="!supportsZoom"
                  :class="
                    cn(
                      toolbarButtonClass,
                      !supportsZoom && 'cursor-not-allowed',
                      supportsZoom && isFitMode && toggleActiveClass
                    )
                  "
                  @pointerdown="activation.onPointerDown"
                  @pointermove="activation.onPointerMove"
                  @pointerup="activation.onPointerUp($event, () => emit('fit'))"
                  @pointercancel="activation.onPointerCancel"
                  @click="activation.onClick($event, () => emit('fit'))"
                >
                  {{ t('gallery.lightbox.toolbar.fit') }}
                </Button>
              </TooltipTrigger>
              <TooltipContent side="bottom" class="flex items-center gap-2">
                <span>{{ t('gallery.lightbox.toolbar.fitTitle') }}</span>
                <GalleryShortcutHint action="toggleFitActual" />
              </TooltipContent>
            </Tooltip>

            <Tooltip>
              <TooltipTrigger as-child>
                <Button
                  :variant="toolbarVariant"
                  class="h-8 px-2.5 text-xs"
                  :disabled="!supportsZoom"
                  :class="
                    cn(
                      toolbarButtonClass,
                      !supportsZoom && 'cursor-not-allowed',
                      supportsZoom && isActualSize && toggleActiveClass
                    )
                  "
                  @pointerdown="activation.onPointerDown"
                  @pointermove="activation.onPointerMove"
                  @pointerup="activation.onPointerUp($event, () => emit('actual'))"
                  @pointercancel="activation.onPointerCancel"
                  @click="activation.onClick($event, () => emit('actual'))"
                >
                  {{ t('gallery.lightbox.toolbar.actual') }}
                </Button>
              </TooltipTrigger>
              <TooltipContent side="bottom" class="flex items-center gap-2">
                <span>{{ t('gallery.lightbox.toolbar.actualTitle') }}</span>
                <GalleryShortcutHint action="toggleFitActual" />
              </TooltipContent>
            </Tooltip>
          </div>

          <!-- 缩小与放大按钮：>= 420px 显示 -->
          <Tooltip>
            <TooltipTrigger as-child>
              <Button
                :variant="toolbarVariant"
                size="icon-sm"
                :disabled="!supportsZoom"
                :class="cn(toolbarButtonClass, !supportsZoom && 'cursor-not-allowed')"
                @pointerdown="activation.onPointerDown"
                @pointermove="activation.onPointerMove"
                @pointerup="activation.onPointerUp($event, () => emit('zoomOut'))"
                @pointercancel="activation.onPointerCancel"
                @click="activation.onClick($event, () => emit('zoomOut'))"
              >
                <ZoomOut class="size-4" :stroke-width="1.5" />
              </Button>
            </TooltipTrigger>
            <TooltipContent side="bottom" class="flex items-center gap-2">
              <span>{{ t('gallery.lightbox.toolbar.zoomOutTitle') }}</span>
              <GalleryShortcutHint action="zoomOut" />
            </TooltipContent>
          </Tooltip>

          <Tooltip>
            <TooltipTrigger as-child>
              <Button
                :variant="toolbarVariant"
                size="icon-sm"
                :disabled="!supportsZoom"
                :class="cn(toolbarButtonClass, !supportsZoom && 'cursor-not-allowed')"
                @pointerdown="activation.onPointerDown"
                @pointermove="activation.onPointerMove"
                @pointerup="activation.onPointerUp($event, () => emit('zoomIn'))"
                @pointercancel="activation.onPointerCancel"
                @click="activation.onClick($event, () => emit('zoomIn'))"
              >
                <ZoomIn class="size-4" :stroke-width="1.5" />
              </Button>
            </TooltipTrigger>
            <TooltipContent side="bottom" class="flex items-center gap-2">
              <span>{{ t('gallery.lightbox.toolbar.zoomInTitle') }}</span>
              <GalleryShortcutHint action="zoomIn" />
            </TooltipContent>
          </Tooltip>
        </div>

        <!-- 旋转按钮：>= 420px 显示 -->
        <Tooltip v-if="supportsRotate">
          <TooltipTrigger as-child>
            <Button
              :variant="toolbarVariant"
              size="icon-sm"
              class="hidden @min-[420px]:inline-flex"
              :class="toolbarButtonClass"
              @pointerdown="activation.onPointerDown"
              @pointermove="activation.onPointerMove"
              @pointerup="activation.onPointerUp($event, handleRotate)"
              @pointercancel="activation.onPointerCancel"
              @click="activation.onClick($event, handleRotate)"
            >
              <RotateCw class="size-4" :stroke-width="1.5" />
            </Button>
          </TooltipTrigger>
          <TooltipContent side="bottom" class="grid gap-1.5">
            <div class="flex items-center gap-2">
              {{ t('gallery.input.actions.rotateRight') }}
              <GalleryShortcutHint action="rotateRight" />
            </div>
            <div v-if="hasRotateLeftShortcut" class="flex items-center gap-2">
              {{ t('gallery.input.actions.rotateLeft') }}
              <GalleryShortcutHint action="rotateLeft" />
            </div>
          </TooltipContent>
        </Tooltip>

        <!-- 双图对比专属控制：同步缩放平移与左右互换 -->
        <template v-if="isCompareMode">
          <Tooltip>
            <TooltipTrigger as-child>
              <Button
                :variant="toolbarVariant"
                size="icon-sm"
                class="hidden @min-[420px]:inline-flex"
                :class="cn(toolbarButtonClass, compareSyncViewport && toggleActiveClass)"
                :aria-label="
                  compareSyncViewport
                    ? t('gallery.lightbox.toolbar.compareSyncOnTitle')
                    : t('gallery.lightbox.toolbar.compareSyncOffTitle')
                "
                :aria-pressed="compareSyncViewport"
                @pointerdown="activation.onPointerDown"
                @pointermove="activation.onPointerMove"
                @pointerup="activation.onPointerUp($event, () => emit('toggleCompareSync'))"
                @pointercancel="activation.onPointerCancel"
                @click="activation.onClick($event, () => emit('toggleCompareSync'))"
              >
                <Link2 v-if="compareSyncViewport" class="size-4" :stroke-width="1.5" />
                <Unlink2 v-else class="size-4" :stroke-width="1.5" />
              </Button>
            </TooltipTrigger>
            <TooltipContent side="bottom" class="flex items-center gap-2">
              {{
                compareSyncViewport
                  ? t('gallery.lightbox.toolbar.compareSyncOnTitle')
                  : t('gallery.lightbox.toolbar.compareSyncOffTitle')
              }}
              <GalleryShortcutHint action="toggleCompareSync" />
            </TooltipContent>
          </Tooltip>

          <Tooltip>
            <TooltipTrigger as-child>
              <Button
                :variant="toolbarVariant"
                size="icon-sm"
                class="hidden @min-[420px]:inline-flex"
                :class="toolbarButtonClass"
                :aria-label="t('gallery.lightbox.toolbar.compareSwapTitle')"
                @pointerdown="activation.onPointerDown"
                @pointermove="activation.onPointerMove"
                @pointerup="activation.onPointerUp($event, () => emit('swapCompare'))"
                @pointercancel="activation.onPointerCancel"
                @click="activation.onClick($event, () => emit('swapCompare'))"
              >
                <ArrowLeftRight class="size-4" :stroke-width="1.5" />
              </Button>
            </TooltipTrigger>
            <TooltipContent side="bottom" class="flex items-center gap-2">
              <span>{{ t('gallery.lightbox.toolbar.compareSwapTitle') }}</span>
              <GalleryShortcutHint action="swapCompare" />
            </TooltipContent>
          </Tooltip>
        </template>

        <!-- 双图对比模式开关：仅宽屏可用 -->
        <Tooltip>
          <TooltipTrigger as-child>
            <Button
              :variant="toolbarVariant"
              size="icon-sm"
              :disabled="!isCompareMode && !props.canCompare"
              :aria-label="
                isCompareMode
                  ? t('gallery.lightbox.toolbar.compareExitTitle')
                  : t('gallery.lightbox.toolbar.compareEnterTitle')
              "
              :aria-pressed="isCompareMode"
              :class="
                cn(
                  toolbarButtonClass,
                  !isCompareMode && !props.canCompare && 'cursor-not-allowed',
                  isCompareMode && toggleActiveClass
                )
              "
              @pointerdown="activation.onPointerDown"
              @pointermove="activation.onPointerMove"
              @pointerup="activation.onPointerUp($event, () => emit('toggleCompare'))"
              @pointercancel="activation.onPointerCancel"
              @click="activation.onClick($event, () => emit('toggleCompare'))"
            >
              <Columns2 class="size-4" :stroke-width="1.5" />
            </Button>
          </TooltipTrigger>
          <TooltipContent side="bottom" class="flex items-center gap-2">
            <span>
              {{
                isCompareMode
                  ? t('gallery.lightbox.toolbar.compareExitTitle')
                  : t('gallery.lightbox.toolbar.compareEnterTitle')
              }}
            </span>
            <GalleryShortcutHint action="toggleCompare" />
          </TooltipContent>
        </Tooltip>

        <!-- 评分与标记筛选：>= 420px 显示 -->
        <Tooltip>
          <TooltipTrigger as-child>
            <span class="hidden @min-[420px]:inline-flex">
              <Popover>
                <PopoverTrigger as-child>
                  <Button
                    :variant="toolbarVariant"
                    size="icon-sm"
                    :class="cn(toolbarButtonClass, hasReviewFilter && toggleActiveClass)"
                  >
                    <Flag class="size-4" :stroke-width="1.5" />
                  </Button>
                </PopoverTrigger>
                <PopoverContent align="end" class="w-56 p-3">
                  <ReviewFilterPopover
                    :ratings="store.filter.ratings"
                    :review-flag="store.filter.reviewFlag"
                    @update:ratings="(v) => store.setFilter({ ratings: v })"
                    @update:review-flag="(v) => store.setFilter({ reviewFlag: v })"
                  />
                </PopoverContent>
              </Popover>
            </span>
          </TooltipTrigger>
          <TooltipContent side="bottom">
            {{ t('gallery.toolbar.filter.review.tooltip') }}
          </TooltipContent>
        </Tooltip>

        <!-- 底片栏开关：按钮随工具栏保留，底片栏本身可单独隐藏 -->
        <Tooltip>
          <TooltipTrigger as-child>
            <Button
              :variant="toolbarVariant"
              size="icon-sm"
              :class="cn(toolbarButtonClass, showFilmstrip && toggleActiveClass)"
              @pointerdown="activation.onPointerDown"
              @pointermove="activation.onPointerMove"
              @pointerup="activation.onPointerUp($event, () => emit('toggleFilmstrip'))"
              @pointercancel="activation.onPointerCancel"
              @click="activation.onClick($event, () => emit('toggleFilmstrip'))"
            >
              <Film class="size-4 rotate-90" :stroke-width="1.5" />
            </Button>
          </TooltipTrigger>
          <TooltipContent side="bottom" class="flex items-center gap-2">
            <span>
              {{
                showFilmstrip
                  ? t('gallery.lightbox.toolbar.filmstripHideTitle')
                  : t('gallery.lightbox.toolbar.filmstripShowTitle')
              }}
            </span>
          </TooltipContent>
        </Tooltip>

        <!-- 沉浸模式开关：按钮随工具栏保留 -->
        <Tooltip>
          <TooltipTrigger as-child>
            <Button
              :variant="toolbarVariant"
              size="icon-sm"
              :class="toolbarButtonClass"
              @pointerdown="activation.onPointerDown"
              @pointermove="activation.onPointerMove"
              @pointerup="activation.onPointerUp($event, () => emit('toggleImmersive'))"
              @pointercancel="activation.onPointerCancel"
              @click="activation.onClick($event, () => emit('toggleImmersive'))"
            >
              <Minimize v-if="isImmersive" class="size-4" :stroke-width="1.5" />
              <Maximize v-else class="size-4" :stroke-width="1.5" />
            </Button>
          </TooltipTrigger>
          <TooltipContent side="bottom" class="flex items-center gap-2">
            <span>
              {{
                isImmersive
                  ? t('gallery.lightbox.toolbar.exitImmersiveTitle')
                  : t('gallery.lightbox.toolbar.immersiveTitle')
              }}
            </span>
            <GalleryShortcutHint action="toggleImmersive" />
          </TooltipContent>
        </Tooltip>
      </div>
    </TooltipProvider>
  </div>
</template>
