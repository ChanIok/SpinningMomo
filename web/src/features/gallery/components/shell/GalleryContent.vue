<script setup lang="ts">
import { computed, ref, watch } from 'vue'
import { useGalleryStore } from '../../store'
import type { ViewMode } from '../../types'
import type { GalleryCanvasMode } from '../../composables/galleryLayout'
import GalleryCanvas from '../viewer/GalleryCanvas.vue'
import ListView from '../viewer/ListView.vue'
import GallerySharedContextMenu from '../menus/GallerySharedContextMenu.vue'
import GalleryMoveToFolderDialog from '../dialogs/GalleryMoveToFolderDialog.vue'
import GalleryDeleteAssetsDialog from '../dialogs/GalleryDeleteAssetsDialog.vue'
import GalleryEmptyState from './GalleryEmptyState.vue'

const props = withDefaults(
  defineProps<{
    toolbarHeight?: number
  }>(),
  {
    toolbarHeight: 0,
  }
)

const store = useGalleryStore()

const isAllMediaSelected = computed(
  () => !store.filter.folderId && (!store.filter.tagIds || store.filter.tagIds.length === 0)
)

const showEmptyState = computed(
  () =>
    isAllMediaSelected.value &&
    store.hasInitialQueried &&
    store.totalCount === 0 &&
    store.queryStatus !== 'loading'
)

const viewMode = computed<ViewMode>(() =>
  store.isCompactWindow && store.view.mode === 'list' ? 'grid' : store.view.mode
)

const canvasMode = computed<GalleryCanvasMode>(() =>
  viewMode.value === 'grid' || viewMode.value === 'masonry' ? viewMode.value : 'adaptive'
)

interface GalleryViewExposed {
  scrollToIndex: (index: number, align?: 'auto' | 'start') => void
  getCardRect: (index: number) => DOMRect | null
  getTopVisibleAssetIndex?: () => number
}

const canvasViewRef = ref<GalleryViewExposed | null>(null)
const listViewRef = ref<GalleryViewExposed | null>(null)

// 仅在 list 与画布视图间切换卸载/挂载时保留锚点；画布内部模式切换由 GalleryCanvas 自行处理。
const activeAnchorIndex = ref<number | undefined>(undefined)

function getTopAssetIndex(mode: ViewMode): number {
  if (mode === 'list') {
    return listViewRef.value?.getTopVisibleAssetIndex?.() ?? 0
  }
  return canvasViewRef.value?.getTopVisibleAssetIndex?.() ?? 0
}

watch(viewMode, (nextMode, previousMode) => {
  if ((nextMode === 'list') !== (previousMode === 'list')) {
    const topIndex = getTopAssetIndex(previousMode)
    activeAnchorIndex.value = topIndex >= 0 && topIndex < store.totalCount ? topIndex : undefined
  }
})

function scrollToIndex(index: number, align: 'auto' | 'start' = 'auto') {
  if (viewMode.value === 'list') {
    listViewRef.value?.scrollToIndex(index, align)
    return
  }
  canvasViewRef.value?.scrollToIndex(index, align)
}

function getCardRect(index: number): DOMRect | null {
  if (viewMode.value === 'list') {
    return listViewRef.value?.getCardRect(index) ?? null
  }
  return canvasViewRef.value?.getCardRect(index) ?? null
}

defineExpose({ scrollToIndex, getCardRect })
</script>

<template>
  <div class="h-full w-full">
    <GalleryEmptyState v-if="showEmptyState" />
    <ListView
      v-else-if="viewMode === 'list'"
      ref="listViewRef"
      :initial-anchor-index="activeAnchorIndex"
    />
    <GalleryCanvas
      v-else
      ref="canvasViewRef"
      :mode="canvasMode"
      :toolbar-height="props.toolbarHeight"
      :initial-anchor-index="activeAnchorIndex"
    />
    <GallerySharedContextMenu />
    <GalleryMoveToFolderDialog />
    <GalleryDeleteAssetsDialog />
  </div>
</template>
