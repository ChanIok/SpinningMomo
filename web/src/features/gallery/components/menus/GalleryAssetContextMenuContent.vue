<script setup lang="ts">
import { computed } from 'vue'
import { useI18n } from '@/composables/useI18n'
import { isLocalAccess } from '@/core/access'
import { Columns2, Copy, Eraser, ExternalLink, FolderOpen, Star, Trash2, X } from '@lucide/vue'
import {
  ContextMenuItem,
  ContextMenuSeparator,
  ContextMenuShortcut,
  ContextMenuSub,
  ContextMenuSubContent,
  ContextMenuSubTrigger,
} from '@/components/ui/context-menu'
import { Kbd } from '@/components/ui/kbd'
import GalleryShortcutHint from '../shortcuts/GalleryShortcutHint.vue'
import { useGalleryAssetActions, useGalleryLightbox } from '../../composables'
import { useGalleryStore } from '../../store'

const { t } = useI18n()
const store = useGalleryStore()
const assetActions = useGalleryAssetActions()
const lightbox = useGalleryLightbox()
// 打开默认程序、资源管理器和系统剪贴板都属于 local 能力。
const canUseLocalFileSystem = computed(() => isLocalAccess())
const showCompareMenuItem = computed(() => !store.isCompactWindow)
const isInCompareMode = computed(() => store.lightbox.isOpen && lightbox.isCompareMode.value)
const canTriggerCompare = computed(() => {
  if (isInCompareMode.value) return true
  if (store.lightbox.isOpen) return lightbox.canEnterCompareInLightbox.value
  return lightbox.canOpenCompareFromSelection.value
})
const ratingOptions = [1, 2, 3, 4, 5] as const

function handleCompareAction() {
  if (store.lightbox.isOpen) {
    void lightbox.toggleCompareMode()
    return
  }
  void lightbox.openCompareFromSelection('mouse')
}
</script>

<template>
  <template v-if="showCompareMenuItem">
    <ContextMenuItem :disabled="!canTriggerCompare" @click="handleCompareAction">
      <Columns2 />
      {{
        isInCompareMode
          ? t('gallery.contextMenu.compare.exitLabel')
          : t('gallery.contextMenu.compare.label')
      }}
      <ContextMenuShortcut>
        <GalleryShortcutHint action="toggleCompare" />
      </ContextMenuShortcut>
    </ContextMenuItem>
    <ContextMenuSeparator />
  </template>
  <!-- LAN 仍可管理图库标签，但不展示宿主机文件操作。 -->
  <template v-if="canUseLocalFileSystem">
    <ContextMenuItem
      :disabled="!assetActions.isSingleSelection"
      @click="assetActions.handleOpenAssetDefault"
    >
      <ExternalLink />
      {{ t('gallery.contextMenu.openDefaultApp.label') }}
    </ContextMenuItem>
    <ContextMenuItem
      :disabled="!assetActions.isSingleSelection"
      @click="assetActions.handleRevealAssetInExplorer"
    >
      <FolderOpen />
      {{ t('gallery.contextMenu.revealInExplorer.label') }}
    </ContextMenuItem>
    <ContextMenuSeparator />
    <ContextMenuItem
      :disabled="!assetActions.hasSelection"
      @click="assetActions.handleCopyAssetsToClipboard"
    >
      <Copy />
      {{ t('gallery.contextMenu.copyFiles.label') }}
      <ContextMenuShortcut>
        <GalleryShortcutHint action="copyAssets" />
      </ContextMenuShortcut>
    </ContextMenuItem>
  </template>
  <ContextMenuItem
    inset
    :disabled="!assetActions.hasSelection"
    @click="assetActions.openMoveToFolderDialog"
  >
    {{ t('gallery.contextMenu.moveToFolder.label') }}
  </ContextMenuItem>
  <ContextMenuSeparator />
  <ContextMenuItem
    inset
    :disabled="!assetActions.canCopyTags"
    @click="assetActions.copySelectedAssetTags"
  >
    {{ t('gallery.contextMenu.copyTags.label') }}
    <ContextMenuShortcut>
      <GalleryShortcutHint action="copyTags" />
    </ContextMenuShortcut>
  </ContextMenuItem>
  <ContextMenuItem
    inset
    :disabled="!assetActions.canPasteTags"
    @click="assetActions.pasteCopiedTagsToSelection"
  >
    {{ t('gallery.contextMenu.pasteTags.label') }}
    <ContextMenuShortcut>
      <GalleryShortcutHint action="pasteTags" />
    </ContextMenuShortcut>
  </ContextMenuItem>
  <ContextMenuSeparator />
  <ContextMenuSub>
    <ContextMenuSubTrigger inset>
      {{ t('gallery.contextMenu.review.rating.label') }}
    </ContextMenuSubTrigger>
    <ContextMenuSubContent class="w-40">
      <ContextMenuItem
        v-for="rating in ratingOptions"
        :key="rating"
        @click="assetActions.setSelectedAssetsRating(rating)"
      >
        <span class="flex items-center gap-0.5">
          <Star v-for="index in rating" :key="`${rating}-${index}`" class="fill-current" />
        </span>
        <ContextMenuShortcut>
          <Kbd>{{ rating }}</Kbd>
        </ContextMenuShortcut>
      </ContextMenuItem>
      <ContextMenuSeparator />
      <ContextMenuItem @click="assetActions.clearSelectedAssetsRating">
        <Eraser />
        {{ t('gallery.contextMenu.review.rating.clear') }}
        <ContextMenuShortcut>
          <Kbd>0</Kbd>
        </ContextMenuShortcut>
      </ContextMenuItem>
    </ContextMenuSubContent>
  </ContextMenuSub>
  <ContextMenuSub>
    <ContextMenuSubTrigger inset>
      {{ t('gallery.contextMenu.review.flag.label') }}
    </ContextMenuSubTrigger>
    <ContextMenuSubContent class="min-w-40">
      <ContextMenuItem @click="assetActions.setSelectedAssetsRejected()">
        <X />
        {{ t('gallery.review.flag.rejected') }}
        <ContextMenuShortcut v-if="!assetActions.activeRejected.value">
          <GalleryShortcutHint action="toggleRejected" />
        </ContextMenuShortcut>
      </ContextMenuItem>
      <ContextMenuSeparator />
      <ContextMenuItem @click="assetActions.clearSelectedAssetsRejected">
        <Eraser />
        {{ t('gallery.contextMenu.review.flag.clear') }}
        <ContextMenuShortcut v-if="assetActions.activeRejected.value">
          <GalleryShortcutHint action="toggleRejected" />
        </ContextMenuShortcut>
      </ContextMenuItem>
    </ContextMenuSubContent>
  </ContextMenuSub>
  <ContextMenuSeparator />
  <ContextMenuItem variant="destructive" @click="assetActions.requestDeleteAssets()">
    <Trash2 />
    {{ assetActions.deleteMenuLabel }}
    <ContextMenuShortcut
      v-if="
        !store.lightbox.isOpen ||
        assetActions.selectedAssetId.value === store.selection.activeAssetId
      "
    >
      <GalleryShortcutHint action="deleteAssets" />
    </ContextMenuShortcut>
  </ContextMenuItem>
</template>
