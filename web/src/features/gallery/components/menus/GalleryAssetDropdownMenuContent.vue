<script setup lang="ts">
import { computed } from 'vue'
import { useI18n } from '@/composables/useI18n'
import { isLocalAccess } from '@/core/access'
import { Columns2, Copy, Eraser, ExternalLink, FolderOpen, Star, Trash2, X } from '@lucide/vue'
import {
  DropdownMenuItem,
  DropdownMenuSeparator,
  DropdownMenuShortcut,
  DropdownMenuSub,
  DropdownMenuSubContent,
  DropdownMenuSubTrigger,
} from '@/components/ui/dropdown-menu'
import { Kbd } from '@/components/ui/kbd'
import GalleryShortcutHint from '../shortcuts/GalleryShortcutHint.vue'
import { useGalleryAssetActions, useGalleryLightbox } from '../../composables'
import { useGalleryStore } from '../../store'
import GalleryPasteDropdownMenuItem from './GalleryPasteDropdownMenuItem.vue'
import GallerySelectionDropdownMenu from './GallerySelectionDropdownMenu.vue'

const { t } = useI18n()
const store = useGalleryStore()
const assetActions = useGalleryAssetActions()
const lightbox = useGalleryLightbox()
// 下拉菜单与右键菜单共享同一套宿主机能力边界。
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
  <template v-if="!isInCompareMode">
    <GallerySelectionDropdownMenu />
    <DropdownMenuSeparator />
  </template>
  <template v-if="showCompareMenuItem">
    <DropdownMenuItem :disabled="!canTriggerCompare" @click="handleCompareAction">
      <Columns2 />
      {{
        isInCompareMode
          ? t('gallery.contextMenu.compare.exitLabel')
          : t('gallery.contextMenu.compare.label')
      }}
      <DropdownMenuShortcut>
        <GalleryShortcutHint action="toggleCompare" />
      </DropdownMenuShortcut>
    </DropdownMenuItem>
    <DropdownMenuSeparator />
  </template>
  <!-- 远端隐藏文件打开、资源管理器和系统剪贴板入口。 -->
  <template v-if="canUseLocalFileSystem">
    <DropdownMenuItem
      :disabled="!assetActions.isSingleSelection"
      @click="assetActions.handleOpenAssetDefault"
    >
      <ExternalLink />
      {{ t('gallery.contextMenu.openDefaultApp.label') }}
    </DropdownMenuItem>
    <DropdownMenuItem
      :disabled="!assetActions.isSingleSelection"
      @click="assetActions.handleRevealAssetInExplorer"
    >
      <FolderOpen />
      {{ t('gallery.contextMenu.revealInExplorer.label') }}
    </DropdownMenuItem>
    <DropdownMenuSeparator />
    <DropdownMenuItem
      :disabled="!assetActions.hasSelection"
      @click="assetActions.handleCopyAssetsToClipboard"
    >
      <Copy />
      {{ t('gallery.contextMenu.copyFiles.label') }}
      <DropdownMenuShortcut>
        <GalleryShortcutHint action="copyAssets" />
      </DropdownMenuShortcut>
    </DropdownMenuItem>
  </template>
  <GalleryPasteDropdownMenuItem />
  <DropdownMenuItem
    inset
    :disabled="!assetActions.hasSelection"
    @click="assetActions.openMoveToFolderDialog"
  >
    {{ t('gallery.contextMenu.moveToFolder.label') }}
  </DropdownMenuItem>
  <DropdownMenuSeparator />
  <DropdownMenuItem
    inset
    :disabled="!assetActions.canCopyTags"
    @click="assetActions.copySelectedAssetTags"
  >
    {{ t('gallery.contextMenu.copyTags.label') }}
    <DropdownMenuShortcut>
      <GalleryShortcutHint action="copyTags" />
    </DropdownMenuShortcut>
  </DropdownMenuItem>
  <DropdownMenuItem
    inset
    :disabled="!assetActions.canPasteTags"
    @click="assetActions.pasteCopiedTagsToSelection"
  >
    {{ t('gallery.contextMenu.pasteTags.label') }}
    <DropdownMenuShortcut>
      <GalleryShortcutHint action="pasteTags" />
    </DropdownMenuShortcut>
  </DropdownMenuItem>
  <DropdownMenuSeparator />
  <DropdownMenuSub>
    <DropdownMenuSubTrigger inset>
      {{ t('gallery.contextMenu.review.rating.label') }}
    </DropdownMenuSubTrigger>
    <DropdownMenuSubContent class="w-40">
      <DropdownMenuItem
        v-for="rating in ratingOptions"
        :key="rating"
        @click="assetActions.setSelectedAssetsRating(rating)"
      >
        <span class="flex items-center gap-0.5 text-muted-foreground">
          <Star v-for="index in rating" :key="`${rating}-${index}`" class="fill-current" />
        </span>
        <DropdownMenuShortcut>
          <Kbd>{{ rating }}</Kbd>
        </DropdownMenuShortcut>
      </DropdownMenuItem>
      <DropdownMenuSeparator />
      <DropdownMenuItem @click="assetActions.clearSelectedAssetsRating">
        <Eraser />
        {{ t('gallery.contextMenu.review.rating.clear') }}
        <DropdownMenuShortcut>
          <Kbd>0</Kbd>
        </DropdownMenuShortcut>
      </DropdownMenuItem>
    </DropdownMenuSubContent>
  </DropdownMenuSub>
  <DropdownMenuSub>
    <DropdownMenuSubTrigger inset>
      {{ t('gallery.contextMenu.review.flag.label') }}
    </DropdownMenuSubTrigger>
    <DropdownMenuSubContent class="min-w-40">
      <DropdownMenuItem @click="assetActions.setSelectedAssetsRejected()">
        <X />
        {{ t('gallery.review.flag.rejected') }}
        <DropdownMenuShortcut v-if="!assetActions.activeRejected.value">
          <GalleryShortcutHint action="toggleRejected" />
        </DropdownMenuShortcut>
      </DropdownMenuItem>
      <DropdownMenuSeparator />
      <DropdownMenuItem @click="assetActions.clearSelectedAssetsRejected">
        <Eraser />
        {{ t('gallery.contextMenu.review.flag.clear') }}
        <DropdownMenuShortcut v-if="assetActions.activeRejected.value">
          <GalleryShortcutHint action="toggleRejected" />
        </DropdownMenuShortcut>
      </DropdownMenuItem>
    </DropdownMenuSubContent>
  </DropdownMenuSub>
  <DropdownMenuSeparator />
  <DropdownMenuItem variant="destructive" @click="assetActions.requestDeleteAssets()">
    <Trash2 />
    {{ assetActions.deleteMenuLabel }}
    <DropdownMenuShortcut
      v-if="
        !store.lightbox.isOpen ||
        assetActions.selectedAssetId.value === store.selection.activeAssetId
      "
    >
      <GalleryShortcutHint action="deleteAssets" />
    </DropdownMenuShortcut>
  </DropdownMenuItem>
</template>
