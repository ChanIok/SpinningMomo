<script setup lang="ts">
import { ref, computed, watch, nextTick, onMounted } from 'vue'
import { useVirtualizer } from '@tanstack/vue-virtual'
import { Play } from '@lucide/vue'
import { galleryApi } from '../../api'
import { useGalleryData, useGalleryLightbox, useGallerySelection } from '../../composables'
import { isComparableAsset } from '../../composables/useGalleryLightbox'
import {
  endCompareAssetDrag,
  prepareCompareAssetDrag,
} from '../../composables/useGalleryDragPayload'
import { useGalleryStore } from '../../store'
import ScrollArea from '@/components/ui/scroll-area/ScrollArea.vue'
import ScrollBar from '@/components/ui/scroll-area/ScrollBar.vue'
import MediaStatusChips from '../asset/MediaStatusChips.vue'

const store = useGalleryStore()
const gallerySelection = useGallerySelection()
const galleryData = useGalleryData()
const lightbox = useGalleryLightbox()

const scrollAreaRef = ref<InstanceType<typeof ScrollArea> | null>(null)
const filmstripRef = ref<HTMLElement | null>(null)

const THUMBNAIL_SIZE = 64
const THUMBNAIL_GAP = 12

const totalCount = computed(() => store.totalCount)
const isCompareMode = computed(() => store.lightbox.mode === 'compare')
const compareLeftAssetId = computed(() => store.lightbox.compare.left.assetId)
const compareRightAssetId = computed(() => store.lightbox.compare.right.assetId)
const compareActiveSide = computed(() => store.lightbox.compare.activeSide)
const currentIndex = computed(() => store.selection.activeIndex ?? 0)
const selectedIds = computed(() => store.selection.selectedIds)

// 胶片条使用横向虚拟列表，只渲染可见缩略图，避免灯箱场景下全量节点开销。
const virtualizer = useVirtualizer({
  get count() {
    return totalCount.value
  },
  getScrollElement: () => filmstripRef.value,
  estimateSize: () => THUMBNAIL_SIZE + THUMBNAIL_GAP,
  horizontal: true,
  scrollPaddingEnd: 24,
  scrollPaddingStart: 6,
  overscan: 5,
})

watch(scrollAreaRef, (newRef) => {
  if (newRef) {
    // ScrollArea 的真实横向滚动容器在挂载后才可用。
    filmstripRef.value = newRef.viewportElement
  }
})

function getAssetAtIndex(index: number) {
  return store.getAssetAt(index)
}

const virtualItems = computed(() => virtualizer.value.getVirtualItems())

const filmstripItems = computed(() => {
  const comparing = isCompareMode.value
  const leftId = compareLeftAssetId.value
  const rightId = compareRightAssetId.value
  const activeSide = compareActiveSide.value

  // 把模板里重复读取的派生字段前置到 computed，降低渲染阶段重复计算。
  return virtualItems.value.map((item) => {
    const asset = getAssetAtIndex(item.index)
    const isVideo = asset?.type === 'video'
    const isComparable = isComparableAsset(asset)
    const isCompareLeft = comparing && asset !== null && asset.id === leftId
    const isCompareRight = comparing && asset !== null && asset.id === rightId
    const isCompareActive =
      comparing &&
      ((activeSide === 'left' && isCompareLeft) || (activeSide === 'right' && isCompareRight))
    const isCompareSecondary = comparing && (isCompareLeft || isCompareRight) && !isCompareActive
    const isSelected = !comparing && asset ? selectedIds.value.has(asset.id) : false
    return {
      ...item,
      asset,
      thumbnailUrl: asset ? galleryApi.getThumbnailUrl(asset.hash) : '',
      isSelected,
      isVideo,
      isCurrent: comparing ? isCompareActive : item.index === currentIndex.value,
      isCompareSecondary,
      isCompareDisabled: comparing && !isComparable,
      rating: asset?.rating ?? 0,
      reviewFlag: asset?.reviewFlag ?? 'none',
    }
  })
})

async function loadMissingData(
  items: ReturnType<typeof virtualizer.value.getVirtualItems>
): Promise<void> {
  if (items.length === 0) {
    return
  }

  await galleryData.ensureIndexesLoaded(items.map((item) => item.index))
}

watch(
  () => ({
    items: virtualizer.value.getVirtualItems(),
    totalCount: totalCount.value,
  }),
  async ({ items }) => {
    await loadMissingData(items)
  }
)

onMounted(() => {
  // 首次进入灯箱时让当前 active 资产尽量位于胶片条可视区域中心。
  nextTick(() => {
    virtualizer.value.scrollToIndex(currentIndex.value, {
      align: 'center',
    })
  })
})

watch(currentIndex, (newIndex) => {
  // 灯箱切图时保持胶片条跟随当前索引。
  nextTick(() => {
    virtualizer.value.scrollToIndex(newIndex, {
      align: 'auto',
    })
  })
})

function handleThumbnailClick(index: number, event: MouseEvent) {
  const asset = getAssetAtIndex(index)
  if (!asset) {
    return
  }

  if (isCompareMode.value) {
    if (!isComparableAsset(asset)) {
      return
    }
    void lightbox.setCompareSlotIndex(compareActiveSide.value, index, {
      swapIfInOtherSlot: false,
    })
    return
  }

  void gallerySelection.handleAssetClick(asset, event, index)
}

function handleThumbnailDragStart(index: number, event: DragEvent) {
  const asset = getAssetAtIndex(index)
  if (!isCompareMode.value || !asset || !isComparableAsset(asset)) {
    event.preventDefault()
    return
  }
  prepareCompareAssetDrag(event, asset.id)
}

function handleThumbnailDragEnd() {
  endCompareAssetDrag()
}

function handleThumbnailContextMenu(index: number, event: MouseEvent) {
  const asset = getAssetAtIndex(index)
  if (!asset) {
    return
  }

  event.preventDefault()
  event.stopPropagation()

  if (isCompareMode.value) {
    // 对比模式下右键底片与单击走同一套槽位语义，确保选区与激活槽始终一致，视频/不可对比项不响应。
    if (!isComparableAsset(asset)) {
      return
    }
    void lightbox
      .setCompareSlotIndex(compareActiveSide.value, index, { swapIfInOtherSlot: false })
      .then((ok) => {
        if (ok) {
          store.openContextMenuForAsset(event)
        }
      })
    return
  }

  // 先同步 selection 语义，再打开共享右键菜单，和主视图保持一致。
  void gallerySelection.handleAssetContextMenu(asset, event, index).then(() => {
    store.openContextMenuForAsset(event)
  })
}

function handleWheel(event: WheelEvent) {
  if (filmstripRef.value) {
    // 统一把纵向滚轮映射为横向滚动，提升鼠标滚轮浏览胶片条的效率。
    filmstripRef.value.scrollLeft += event.deltaY
  }
}
</script>

<template>
  <div class="flex flex-col">
    <ScrollArea ref="scrollAreaRef" class="filmstrip-scroller" @wheel.prevent="handleWheel">
      <div class="px-4 py-3">
        <div
          :style="{
            width: `${virtualizer.getTotalSize()}px`,
            position: 'relative',
          }"
        >
          <div
            v-for="item in filmstripItems"
            :key="item.index"
            :data-index="item.index"
            :style="{
              position: 'absolute',
              top: 0,
              left: 0,
              width: `${THUMBNAIL_SIZE}px`,
              height: `${THUMBNAIL_SIZE}px`,
              transform: `translateX(${item.start}px)`,
            }"
          >
            <div
              v-if="item.asset"
              class="filmstrip-thumbnail group relative h-full w-full overflow-hidden rounded-sm transition-all duration-200 select-none"
              :class="{
                'cursor-not-allowed opacity-35': item.isCompareDisabled,
                'scale-110 ring-2 ring-primary': item.isCurrent,
                'ring-2 ring-foreground/55': item.isCompareSecondary,
                'bg-foreground/20': item.isSelected,
              }"
              :draggable="isCompareMode && !item.isCompareDisabled"
              @click="handleThumbnailClick(item.index, $event)"
              @dragstart="handleThumbnailDragStart(item.index, $event)"
              @dragend="handleThumbnailDragEnd"
              @contextmenu="handleThumbnailContextMenu(item.index, $event)"
            >
              <img
                :src="item.thumbnailUrl"
                :alt="item.asset.name"
                class="pointer-events-none h-full w-full object-contain object-center"
                draggable="false"
              />

              <div
                class="absolute inset-0 bg-transparent transition-all"
                :class="{
                  'group-hover:bg-foreground/10': !item.isCompareDisabled,
                  'bg-foreground/12': item.isSelected,
                  'bg-foreground/18': item.isCurrent,
                }"
              />

              <div
                v-if="item.isVideo"
                class="absolute inset-x-0 bottom-0 flex items-end justify-start bg-gradient-to-t from-black/55 via-black/10 to-transparent p-1.5"
              >
                <div
                  class="flex h-5 w-5 items-center justify-center rounded-full border border-white/20 bg-black/60 text-white shadow-sm"
                >
                  <Play class="ml-px h-2.5 w-2.5 fill-current" />
                </div>
              </div>

              <MediaStatusChips :rating="item.rating" :review-flag="item.reviewFlag" dense />

              <div
                v-if="item.isSelected"
                class="absolute top-1 right-1 rounded-full bg-primary p-0.5 text-primary-foreground"
              >
                <svg class="h-3 w-3" fill="currentColor" viewBox="0 0 20 20">
                  <path
                    fill-rule="evenodd"
                    d="M16.707 5.293a1 1 0 010 1.414l-8 8a1 1 0 01-1.414 0l-4-4a1 1 0 011.414-1.414L8 12.586l7.293-7.293a1 1 0 011.414 0z"
                    clip-rule="evenodd"
                  />
                </svg>
              </div>
            </div>

            <div v-else class="h-full w-full animate-pulse rounded-sm bg-muted" />
          </div>
        </div>
      </div>
      <ScrollBar orientation="horizontal" />
    </ScrollArea>
  </div>
</template>

<style scoped>
.filmstrip-scroller {
  height: 100px;
}

.filmstrip-thumbnail {
  user-select: none;
  -webkit-user-select: none;
  transition:
    transform 0.2s ease,
    box-shadow 0.2s ease;
}
</style>
