<script setup lang="ts">
import { computed, ref, watch } from 'vue'
import { Images, LoaderCircle } from '@lucide/vue'
import { Button } from '@/components/ui/button'
import { Input } from '@/components/ui/input'
import { Separator } from '@/components/ui/separator'
import { Popover, PopoverContent, PopoverTrigger } from '@/components/ui/popover'
import { ScrollArea } from '@/components/ui/scroll-area'
import { Tooltip, TooltipContent, TooltipProvider, TooltipTrigger } from '@/components/ui/tooltip'
import { rgbToHex } from '@/components/ui/color-picker/colorUtils'
import { useI18n } from '@/composables/useI18n'
import { useToast } from '@/composables/useToast'
import { useSettingsStore } from '@/features/settings/store'
import { useGalleryStore } from '../../store'
import { useGalleryData } from '../../composables/useGalleryData'
import { useGalleryAssetActions } from '../../composables'
import {
  getAssetMainColors,
  getAssetTags,
  addTagsToAsset,
  getBatchSelectionSummary,
  removeTagsFromAsset,
  updateAssetDescription,
} from '../../api'
import { getInfinityNikkiDetails } from '@/extensions/infinity_nikki/api'
import AssetDetailsContent from '../asset/AssetDetailsContent.vue'
import AssetInfinityNikkiDetails from '../infinity_nikki/AssetInfinityNikkiDetails.vue'
import AssetHistogram from '../asset/AssetHistogram.vue'
import AssetReviewControls from '../asset/AssetReviewControls.vue'
import TagSelectorPopover from '../tags/TagSelectorPopover.vue'
import type { Asset, AssetMainColor, FolderTreeNode, TagTreeNode } from '../../types'
import type { InfinityNikkiDetails } from '@/extensions/infinity_nikki/types'

const store = useGalleryStore()
const settingsStore = useSettingsStore()
const { t } = useI18n()
const { toast } = useToast()
const assetActions = useGalleryAssetActions()

const ROOT_FOLDER_ID = -1
const ROOT_TAG_ID = -1

// 获取详情面板焦点
const detailsFocus = computed(() => store.detailsPanel)

function findFolderById(nodes: FolderTreeNode[], id: number): FolderTreeNode | null {
  for (const node of nodes) {
    if (node.id === id) {
      return node
    }
    const found = findFolderById(node.children, id)
    if (found) {
      return found
    }
  }
  return null
}

function findTagById(nodes: TagTreeNode[], id: number): TagTreeNode | null {
  for (const node of nodes) {
    if (node.id === id) {
      return node
    }
    const found = findTagById(node.children, id)
    if (found) {
      return found
    }
  }
  return null
}

// Store 只保存详情焦点身份，详情对象从当前树和查询缓存派生。
const currentFolder = computed(() => {
  const focus = detailsFocus.value
  if (focus.type !== 'folder') {
    return null
  }

  if (focus.folderId === ROOT_FOLDER_ID) {
    return {
      id: ROOT_FOLDER_ID,
      path: '',
      parentId: undefined,
      name: '__root__',
      displayName: '__root__',
      coverAssetId: undefined,
      sortOrder: 0,
      isHidden: false,
      createdAt: 0,
      updatedAt: 0,
      isNetwork: false,
      assetCount: store.foldersAssetTotalCount,
      children: [],
    } satisfies FolderTreeNode
  }

  return findFolderById(store.folders, focus.folderId)
})
const isRootFolderSummary = computed(() => currentFolder.value?.id === -1)
const rootFolderCount = computed(() => store.folders.length)
const rootFolderAssetTotalCount = computed(() => store.foldersAssetTotalCount)

const focusedAssetId = computed(() => {
  const focus = detailsFocus.value
  return focus.type === 'asset' ? focus.assetId : undefined
})

const activeAsset = computed<Asset | null>((previous) => {
  const id = focusedAssetId.value
  if (id === undefined) return null

  const asset = findLoadedAssetById(id)
  if (asset) return asset

  // 新布局先于完整分页就绪。只在刷新期间沿用同一焦点的展示对象，不跨资产复用。
  return store.queryStatus === 'refreshing' && previous?.id === id ? previous : null
})

let mainColorsRequestToken = 0
let infinityNikkiRequestToken = 0

// 使用gallery数据composable
const { getThumbnailUrl, getAssetUrl, loadTagTree } = useGalleryData()

const selectedCount = computed(() => store.selectedCount)
const batchSummary = computed(() => store.batchSummary)
const batchSummaryLoading = computed(() => store.batchSummaryLoading)
const batchCommonTags = computed(() => batchSummary.value?.commonTags ?? [])
const batchSelectedTagIds = computed(() => batchCommonTags.value.map((tag) => tag.id))
const batchReviewRating = computed(() => batchSummary.value?.rating ?? 0)
const batchRatingIndeterminate = computed(
  () =>
    batchSummaryLoading.value || batchSummary.value === null || batchSummary.value.rating === null
)
const batchReviewFlag = computed(() =>
  batchSummary.value?.rejectedState === true ? 'rejected' : 'none'
)
const batchFlagIndeterminate = computed(
  () =>
    batchSummaryLoading.value ||
    batchSummary.value === null ||
    batchSummary.value.rejectedState === null
)
const isSavingBatchDescription = ref(false)
const batchDescriptionDisabled = computed(
  () => batchSummaryLoading.value || batchSummary.value === null || isSavingBatchDescription.value
)

function findLoadedAssetById(id: number): Asset | null {
  for (const pageAssets of store.paginatedAssets.values()) {
    const found = pageAssets.find((asset) => asset.id === id)
    if (found) {
      return found
    }
  }
  return null
}

const batchActiveAsset = computed(() => {
  if (detailsFocus.value.type !== 'batch') return null
  if (store.selection.selectedIds.size === 0) return null

  // 批量详情分成两层：
  // 上半部分读选择集摘要；这里只负责给下半部分“当前焦点项预览”找一个可展示的资产。
  const activeIndex = store.selection.activeIndex
  if (activeIndex !== undefined) {
    const currentAsset = store.getAssetAt(activeIndex)
    if (currentAsset && store.selection.selectedIds.has(currentAsset.id)) {
      return currentAsset
    }
  }

  for (const id of store.selection.selectedIds) {
    const asset = findLoadedAssetById(id)
    if (asset) {
      return asset
    }
  }

  return null
})

// 计算缩略图URL
const thumbnailUrl = computed(() => {
  if (!activeAsset.value) return ''
  return getThumbnailUrl(activeAsset.value.hash)
})

const assetUrl = computed(() => {
  if (!activeAsset.value) return ''
  return getAssetUrl(activeAsset.value)
})

const batchThumbnailUrl = computed(() => {
  if (!batchActiveAsset.value) return ''
  return getThumbnailUrl(batchActiveAsset.value.hash)
})

const batchAssetUrl = computed(() => {
  if (!batchActiveAsset.value) return ''
  return getAssetUrl(batchActiveAsset.value)
})

const assetHistogramCacheKey = computed(() => {
  if (!activeAsset.value) return ''
  return activeAsset.value.hash ?? `${activeAsset.value.id}:${thumbnailUrl.value}`
})

const shouldShowAssetHistogram = computed(() => {
  if (!activeAsset.value) {
    return false
  }

  return (
    (activeAsset.value.type === 'photo' || activeAsset.value.type === 'live_photo') &&
    thumbnailUrl.value.length > 0
  )
})

const infinityNikkiEnabled = computed(
  () => settingsStore.appSettings.extensions.infinityNikki.enable
)

// 标签按资产 ID 缓存，生命周期与结果分页无关。
const assetTags = computed(() => {
  const id = focusedAssetId.value
  return id === undefined ? [] : (store.assetTagsById.get(id) ?? [])
})
const assetMainColors = ref<AssetMainColor[]>([])
const infinityNikkiDetailsSnapshot = ref<{
  assetId: number
  details: InfinityNikkiDetails
} | null>(null)
const hasMainColors = computed(() => assetMainColors.value.length > 0)

// 当前标签（详情面板焦点为 tag 时）
const currentTag = computed(() => {
  const focus = detailsFocus.value
  if (focus.type !== 'tag') {
    return null
  }

  if (focus.tagId === ROOT_TAG_ID) {
    return {
      id: ROOT_TAG_ID,
      name: '__root__',
      parentId: undefined,
      sortOrder: 0,
      createdAt: 0,
      updatedAt: 0,
      assetCount: store.tagsAssetTotalCount,
      children: [],
    } satisfies TagTreeNode
  }

  return findTagById(store.tags, focus.tagId)
})
const isRootTagSummary = computed(() => currentTag.value?.id === -1)
const rootTagCount = computed(() => store.tags.length)
const rootTagAssetTotalCount = computed(() => store.tagsAssetTotalCount)

const hasDetails = computed(() => {
  if (detailsFocus.value.type === 'folder') return Boolean(currentFolder.value)
  if (detailsFocus.value.type === 'asset') return Boolean(activeAsset.value)
  if (detailsFocus.value.type === 'tag') return Boolean(currentTag.value)
  if (detailsFocus.value.type === 'batch') return true
  return false
})

const assetDescriptionDraft = ref('')
const isSavingAssetDescription = ref(false)
const batchDescriptionDraft = ref('')
const batchDescriptionDirty = ref(false)

async function reloadBatchSummary() {
  if (detailsFocus.value.type !== 'batch') {
    store.resetBatchSummary()
    return
  }

  const assetIds = Array.from(new Set(store.selection.selectedIds)).filter((id) => id > 0)
  if (assetIds.length === 0) {
    store.resetBatchSummary()
    return
  }

  const requestVersion = store.beginBatchSummaryRefresh()

  try {
    const summary = await getBatchSelectionSummary(assetIds)
    // 选择集可能在请求返回前已变化；只接受最新那次请求的结果。
    if (!store.isBatchSummaryRequestCurrent(requestVersion)) {
      return
    }

    store.setBatchSummary(summary)
  } catch (error) {
    if (store.isBatchSummaryRequestCurrent(requestVersion)) {
      store.setBatchSummary(null)
    }
    console.error('[gallery] Failed to load batch selection summary:', error)
  } finally {
    store.finishBatchSummaryRefresh(requestVersion)
  }
}

watch(
  [focusedAssetId, () => store.assetTagsVersion],
  async ([assetId, version]) => {
    if (assetId === undefined || store.loadedAssetTagIds.has(assetId)) return

    try {
      const tags = await getAssetTags(assetId)
      if (focusedAssetId.value === assetId && store.assetTagsVersion === version) {
        store.setAssetTagsForAssets([assetId], { [assetId]: tags })
      }
    } catch (error) {
      console.error('[gallery] Failed to load asset tags:', error)
    }
  },
  { immediate: true }
)

// 区分分页未就绪（undefined）和已就绪但没有哈希（null）。
const assetHash = computed(() => {
  const asset = activeAsset.value
  return asset ? (asset.hash ?? null) : undefined
})

// 同一图片重新分页不影响异步详情；文件内容变化时仍需更新。
watch(
  [focusedAssetId, assetHash],
  async ([assetId, hash]) => {
    const requestToken = ++mainColorsRequestToken
    if (assetId === undefined || hash === undefined) {
      assetMainColors.value = []
      return
    }

    try {
      const mainColors = await getAssetMainColors(assetId)
      if (requestToken === mainColorsRequestToken && focusedAssetId.value === assetId) {
        assetMainColors.value = mainColors
      }
    } catch (error) {
      if (requestToken !== mainColorsRequestToken) return
      assetMainColors.value = []
      console.error('[gallery] Failed to load asset main colors:', error)
    }
  },
  { immediate: true }
)

watch(
  [focusedAssetId, infinityNikkiEnabled, assetHash],
  async ([assetId, nikkiEnabled, hash]) => {
    const requestToken = ++infinityNikkiRequestToken
    if (assetId === undefined || hash === undefined || !nikkiEnabled) {
      infinityNikkiDetailsSnapshot.value = null
      return
    }

    // 加载期间保留带资产身份的详情快照；新结果就绪后整体替换，避免先收起再展开。
    try {
      const details = await getInfinityNikkiDetails(assetId)
      if (
        requestToken !== infinityNikkiRequestToken ||
        focusedAssetId.value !== assetId ||
        !infinityNikkiEnabled.value
      ) {
        return
      }
      infinityNikkiDetailsSnapshot.value = { assetId, details }
    } catch (error) {
      if (requestToken === infinityNikkiRequestToken) {
        console.error('[gallery] Failed to load Infinity Nikki details:', error)
        infinityNikkiDetailsSnapshot.value = null
      }
    }
  },
  { immediate: true }
)

watch(
  [focusedAssetId, () => activeAsset.value?.description],
  ([id, description], [previousId, previousDescription]) => {
    // 同一图片只同步未修改的描述，后台刷新不能覆盖正在编辑的草稿。
    if (id !== previousId || assetDescriptionDraft.value === (previousDescription ?? '')) {
      assetDescriptionDraft.value = description ?? ''
    }
  },
  { immediate: true }
)

watch(
  () => ({
    type: detailsFocus.value.type,
    description: batchSummary.value?.description,
  }),
  ({ type, description }) => {
    if (type !== 'batch') {
      batchDescriptionDraft.value = ''
      batchDescriptionDirty.value = false
      return
    }

    batchDescriptionDraft.value = description ?? ''
    batchDescriptionDirty.value = false
  },
  { immediate: true }
)

watch(
  () => ({
    type: detailsFocus.value.type,
    selectedIds: Array.from(store.selection.selectedIds),
    tagsVersion: store.assetTagsVersion,
  }),
  async ({ type, selectedIds }) => {
    if (type !== 'batch' || selectedIds.length === 0) {
      store.resetBatchSummary()
      return
    }

    await reloadBatchSummary()
  },
  { immediate: true }
)

// Popover 状态
const showTagSelector = ref(false)

async function handleTagSelectorOpen(open: boolean) {
  showTagSelector.value = open

  if (!open || store.tags.length > 0) {
    return
  }

  try {
    await loadTagTree()
  } catch (error) {
    console.error('[gallery] Failed to load tag tree for details:', error)
  }
}

// 移除标签
async function handleRemoveTag(tagId: number) {
  if (!activeAsset.value) return

  try {
    const assetId = activeAsset.value.id
    await removeTagsFromAsset({
      assetId,
      tagIds: [tagId],
    })

    store.removeTagsFromAssetMap([assetId], [tagId])
    await assetActions.refreshTagViewsAfterMutation([tagId])
  } catch (error) {
    console.error('[gallery] Failed to remove tag:', error)
  }
}

// 切换标签
async function handleToggleTag(tagId: number) {
  if (!activeAsset.value) return

  const assetId = activeAsset.value.id
  const hasTag = assetTags.value.some((tag) => tag.id === tagId)

  try {
    if (hasTag) {
      await removeTagsFromAsset({
        assetId,
        tagIds: [tagId],
      })
      store.removeTagsFromAssetMap([assetId], [tagId])
    } else {
      await addTagsToAsset({
        assetId,
        tagIds: [tagId],
      })
      const tagNode = findTagById(store.tags, tagId)
      if (tagNode) {
        store.addTagsToAssetMap([assetId], [tagNode])
      }
    }

    await assetActions.refreshTagViewsAfterMutation([tagId])
  } catch (error) {
    console.error('[gallery] Failed to toggle tag:', error)
  }
}

async function handleRemoveBatchTag(tagId: number) {
  try {
    await assetActions.removeTagFromSelectedAssets(tagId)
    await reloadBatchSummary()
  } catch (error) {
    console.error('[gallery] Failed to remove tag from selection:', error)
  }
}

async function handleToggleBatchTag(tagId: number) {
  const hasTag = batchCommonTags.value.some((tag) => tag.id === tagId)

  try {
    if (hasTag) {
      await assetActions.removeTagFromSelectedAssets(tagId)
    } else {
      await assetActions.addTagToSelectedAssets(tagId)
    }
    await reloadBatchSummary()
  } catch (error) {
    console.error('[gallery] Failed to toggle tag on selection:', error)
  }
}

async function handleSetRating(rating: number) {
  await assetActions.setSelectedAssetsRating(rating)
}

async function handleClearRating() {
  await assetActions.clearSelectedAssetsRating()
}

async function handleSetRejected() {
  await assetActions.setSelectedAssetsRejected()
}

async function handleClearRejected() {
  await assetActions.clearSelectedAssetsRejected()
}

function resetAssetDescriptionDraft() {
  assetDescriptionDraft.value = activeAsset.value?.description ?? ''
}

function updateBatchDescriptionDraft(value: string | number) {
  batchDescriptionDraft.value = String(value)
  batchDescriptionDirty.value = true
}

function resetBatchDescriptionDraft() {
  batchDescriptionDraft.value = batchSummary.value?.description ?? ''
  batchDescriptionDirty.value = false
}

async function handleAssetDescriptionCommit() {
  if (!activeAsset.value || isSavingAssetDescription.value) {
    return
  }

  const assetId = activeAsset.value.id
  const normalizedDescription = assetDescriptionDraft.value.trim()
  const currentDescription = (activeAsset.value.description ?? '').trim()
  assetDescriptionDraft.value = normalizedDescription

  if (normalizedDescription === currentDescription) {
    return
  }

  isSavingAssetDescription.value = true

  try {
    await updateAssetDescription({
      assetId,
      description: normalizedDescription || undefined,
    })

    store.patchAssetDescription(assetId, normalizedDescription || undefined)
  } catch (error) {
    if (focusedAssetId.value === assetId) resetAssetDescriptionDraft()
    const message = error instanceof Error ? error.message : String(error)
    toast.error(t('gallery.details.asset.updateDescriptionFailed'), {
      description: message,
    })
  } finally {
    isSavingAssetDescription.value = false
  }
}

async function handleBatchDescriptionCommit() {
  if (detailsFocus.value.type !== 'batch' || batchDescriptionDisabled.value) {
    return
  }

  if (batchSummary.value === null) {
    return
  }

  const normalizedDescription = batchDescriptionDraft.value.trim()
  const currentDescription = batchSummary.value.description
  batchDescriptionDraft.value = normalizedDescription

  if (!batchDescriptionDirty.value && currentDescription === null) {
    return
  }

  if (currentDescription !== null && normalizedDescription === (currentDescription ?? '').trim()) {
    batchDescriptionDirty.value = false
    return
  }

  isSavingBatchDescription.value = true

  try {
    await assetActions.updateSelectedAssetsDescription(normalizedDescription || undefined)
    batchDescriptionDirty.value = false
  } catch {
    resetBatchDescriptionDraft()
  } finally {
    isSavingBatchDescription.value = false
  }
}

function handleInfinityNikkiDetailsUpdated(details: InfinityNikkiDetails) {
  if (infinityNikkiDetailsSnapshot.value) {
    infinityNikkiDetailsSnapshot.value.details = details
  }
}

function copyWithExecCommand(text: string): boolean {
  if (typeof document === 'undefined') {
    return false
  }

  const textarea = document.createElement('textarea')
  textarea.value = text
  textarea.style.position = 'fixed'
  textarea.style.opacity = '0'
  textarea.style.pointerEvents = 'none'
  document.body.appendChild(textarea)
  textarea.focus()
  textarea.select()

  let success = false
  try {
    success = document.execCommand('copy')
  } catch {
    success = false
  }

  document.body.removeChild(textarea)
  return success
}

function formatNumber(value: number | undefined, digits = 2): string | null {
  if (value === undefined) return null
  return Number(value)
    .toFixed(digits)
    .replace(/\.?0+$/, '')
}

function formatPercentage(value: number | undefined): string | null {
  if (value === undefined) return null
  return `${formatNumber(value * 100, 1) ?? '0'}%`
}

function getColorHex(color: AssetMainColor): string {
  return rgbToHex(color.r, color.g, color.b)
}

async function handleCopyColorHex(color: AssetMainColor) {
  const hex = getColorHex(color)

  let success = false
  if (typeof navigator !== 'undefined' && navigator.clipboard?.writeText) {
    try {
      await navigator.clipboard.writeText(hex)
      success = true
    } catch {
      success = false
    }
  }

  if (!success) {
    success = copyWithExecCommand(hex)
  }

  if (success) {
    toast.success(t('gallery.details.colors.copySuccess', { hex }))
    return
  }

  toast.error(t('gallery.details.colors.copyFailed'))
}
</script>

<template>
  <!-- 已有图片焦点但还没有可展示的对象时，不能提示用户重新选择。 -->
  <div
    v-if="!hasDetails"
    data-gallery-keyboard-scope="details"
    class="flex h-full w-full items-center justify-center p-4"
  >
    <div v-if="focusedAssetId !== undefined" class="text-center text-sm text-muted-foreground">
      <LoaderCircle
        v-if="store.queryStatus === 'loading' || store.queryStatus === 'refreshing'"
        class="size-5 animate-spin"
      />
      <p v-else>{{ store.error ?? t('gallery.query.loadFailed') }}</p>
    </div>
    <div v-else class="text-center text-muted-foreground">
      <Images class="mx-auto mb-4 size-12 stroke-[1.5] opacity-50" />
      <p class="text-sm">{{ t('gallery.details.empty') }}</p>
    </div>
  </div>

  <!-- 详情内容：有选中项时启用 ScrollArea 进行正常纵向滚动 -->
  <ScrollArea v-else data-gallery-keyboard-scope="details" class="h-full">
    <div class="p-4">
      <!-- 文件夹详情 -->
      <div v-if="detailsFocus.type === 'folder' && currentFolder" class="space-y-4">
        <div class="flex items-center justify-between">
          <h3 class="font-medium">{{ t('gallery.details.title') }}</h3>
        </div>

        <div v-if="isRootFolderSummary">
          <h4 class="mb-2 text-sm font-medium">
            {{ t('gallery.details.rootFolderSummary.title') }}
          </h4>
          <div class="space-y-2 text-xs">
            <div class="flex justify-between gap-2">
              <span class="text-foreground/80">{{
                t('gallery.details.rootFolderSummary.folderCount')
              }}</span>
              <span>{{ rootFolderCount }}</span>
            </div>
            <div class="flex justify-between gap-2">
              <span class="text-foreground/80">{{
                t('gallery.details.rootFolderSummary.assetCount')
              }}</span>
              <span>{{ rootFolderAssetTotalCount }}</span>
            </div>
          </div>
        </div>

        <!-- 文件夹信息 -->
        <div v-else>
          <h4 class="mb-2 text-sm font-medium">{{ t('gallery.details.folderInfo') }}</h4>
          <div class="space-y-2 text-xs">
            <template
              v-if="currentFolder.displayName && currentFolder.displayName !== currentFolder.name"
            >
              <div class="flex justify-between gap-2">
                <span class="text-foreground/80">{{ t('gallery.details.folderDisplayName') }}</span>
                <span class="truncate text-foreground" :title="currentFolder.displayName">
                  {{ currentFolder.displayName }}
                </span>
              </div>
              <div class="flex justify-between gap-2">
                <span class="text-foreground/80">{{ t('gallery.details.folderName') }}</span>
                <span class="truncate text-foreground/90" :title="currentFolder.name">{{
                  currentFolder.name
                }}</span>
              </div>
            </template>
            <template v-else>
              <div class="flex justify-between gap-2">
                <span class="text-foreground/80">{{ t('gallery.details.folderName') }}</span>
                <span class="truncate text-foreground" :title="currentFolder.name">{{
                  currentFolder.name
                }}</span>
              </div>
            </template>
            <div class="flex flex-col gap-1">
              <span class="text-foreground/80">{{ t('gallery.details.fullPath') }}</span>
              <p class="rounded bg-muted/50 p-2 font-mono text-xs break-all">
                {{ currentFolder.path }}
              </p>
            </div>
            <div class="flex justify-between gap-2">
              <span class="text-foreground/80">{{ t('gallery.details.assetCount') }}</span>
              <span>{{ t('gallery.details.itemCount', { count: currentFolder.assetCount }) }}</span>
            </div>
          </div>
        </div>
      </div>

      <!-- 资产详情 -->
      <div v-else-if="detailsFocus.type === 'asset' && activeAsset" class="space-y-4">
        <AssetDetailsContent
          :asset="activeAsset"
          :thumbnail-url="thumbnailUrl"
          :asset-url="assetUrl"
        >
          <template #after-preview>
            <div v-if="hasMainColors">
              <TooltipProvider>
                <div class="flex flex-wrap justify-center gap-2">
                  <Tooltip v-for="(color, index) in assetMainColors" :key="`${index}-${color.r}`">
                    <TooltipTrigger as-child>
                      <button
                        type="button"
                        class="h-5 w-5 shrink-0 rounded-sm border border-border/80 shadow-sm transition-transform hover:scale-[1.04]"
                        :style="{ backgroundColor: getColorHex(color) }"
                        @click="handleCopyColorHex(color)"
                      />
                    </TooltipTrigger>
                    <TooltipContent>
                      <p class="font-mono text-xs">{{ getColorHex(color) }}</p>
                      <p class="text-xs">
                        {{ formatPercentage(color.weight) }}
                      </p>
                    </TooltipContent>
                  </Tooltip>
                </div>
              </TooltipProvider>
            </div>
          </template>

          <template #description>
            <Input
              v-model="assetDescriptionDraft"
              :disabled="isSavingAssetDescription"
              :placeholder="t('gallery.details.asset.descriptionPlaceholder')"
              class="h-6 rounded-sm px-2 text-xs md:text-xs"
              @blur="handleAssetDescriptionCommit"
              @keydown.enter.prevent="handleAssetDescriptionCommit"
              @keydown.esc.prevent="resetAssetDescriptionDraft"
            />
          </template>

          <template #before-info>
            <div class="space-y-3">
              <div class="space-y-2">
                <h4 class="text-sm font-medium">{{ t('gallery.details.review.title') }}</h4>
                <AssetReviewControls
                  :rating="activeAsset.rating"
                  :review-flag="activeAsset.reviewFlag"
                  @set-rating="handleSetRating"
                  @clear-rating="handleClearRating"
                  @set-flag="handleSetRejected"
                  @clear-flag="handleClearRejected"
                />
              </div>

              <div>
                <div class="mb-2 flex items-center justify-between">
                  <h4 class="text-sm font-medium">{{ t('gallery.details.tags.title') }}</h4>
                  <Popover :open="showTagSelector" @update:open="handleTagSelectorOpen">
                    <PopoverTrigger as-child>
                      <Button variant="sidebarGhost" size="sm" class="h-6 gap-1 px-2 text-xs">
                        <svg
                          xmlns="http://www.w3.org/2000/svg"
                          width="12"
                          height="12"
                          viewBox="0 0 24 24"
                          fill="none"
                          stroke="currentColor"
                          stroke-width="2"
                          stroke-linecap="round"
                          stroke-linejoin="round"
                        >
                          <path d="M5 12h14" />
                          <path d="M12 5v14" />
                        </svg>
                        {{ t('gallery.details.tags.add') }}
                      </Button>
                    </PopoverTrigger>
                    <PopoverContent align="end" class="p-0">
                      <TagSelectorPopover
                        :tags="store.tags"
                        :selected-tag-ids="assetTags.map((t) => t.id)"
                        @toggle="handleToggleTag"
                      />
                    </PopoverContent>
                  </Popover>
                </div>

                <div v-if="assetTags.length > 0" class="flex flex-wrap gap-1.5">
                  <span
                    v-for="tag in assetTags"
                    :key="tag.id"
                    class="group inline-flex items-center gap-1 rounded bg-primary/10 px-2 py-1 text-xs text-primary transition-colors hover:bg-primary/20"
                  >
                    <span>{{ tag.name }}</span>
                    <button
                      class="flex h-3 w-3 items-center justify-center rounded-full opacity-60 transition-opacity hover:bg-primary/30 hover:opacity-100"
                      @click="handleRemoveTag(tag.id)"
                    >
                      <svg
                        xmlns="http://www.w3.org/2000/svg"
                        width="10"
                        height="10"
                        viewBox="0 0 24 24"
                        fill="none"
                        stroke="currentColor"
                        stroke-width="2"
                        stroke-linecap="round"
                        stroke-linejoin="round"
                      >
                        <path d="M18 6 6 18" />
                        <path d="m6 6 12 12" />
                      </svg>
                    </button>
                  </span>
                </div>
                <div v-else class="text-xs text-muted-foreground">
                  {{ t('gallery.details.tags.empty') }}
                </div>
              </div>
            </div>
          </template>

          <template #after-info>
            <AssetInfinityNikkiDetails
              v-if="infinityNikkiEnabled && infinityNikkiDetailsSnapshot && activeAsset"
              :key="infinityNikkiDetailsSnapshot.assetId"
              :asset-id="infinityNikkiDetailsSnapshot.assetId"
              :details="infinityNikkiDetailsSnapshot.details"
              :inert="infinityNikkiDetailsSnapshot.assetId !== activeAsset.id"
              :aria-busy="infinityNikkiDetailsSnapshot.assetId !== activeAsset.id"
              @updated="handleInfinityNikkiDetailsUpdated"
            />

            <template v-if="shouldShowAssetHistogram">
              <AssetHistogram :cache-key="assetHistogramCacheKey" :image-url="thumbnailUrl" />
            </template>
          </template>
        </AssetDetailsContent>
      </div>

      <!-- 标签详情 -->
      <div v-else-if="detailsFocus.type === 'tag' && currentTag" class="space-y-4">
        <h3 class="font-medium">{{ t('gallery.details.title') }}</h3>

        <div v-if="isRootTagSummary">
          <h4 class="mb-2 text-sm font-medium">{{ t('gallery.details.rootTagSummary.title') }}</h4>
          <div class="space-y-2 text-xs">
            <div class="flex justify-between gap-2">
              <span class="text-foreground/80">{{
                t('gallery.details.rootTagSummary.tagCount')
              }}</span>
              <span>{{ rootTagCount }}</span>
            </div>
            <div class="flex justify-between gap-2">
              <span class="text-foreground/80">{{
                t('gallery.details.rootTagSummary.assetCount')
              }}</span>
              <span>{{ rootTagAssetTotalCount }}</span>
            </div>
          </div>
        </div>

        <!-- 标签信息 -->
        <div v-else>
          <h4 class="mb-2 text-sm font-medium">{{ t('gallery.details.tagInfo') }}</h4>
          <div class="space-y-2 text-xs">
            <div class="flex justify-between gap-2">
              <span class="text-foreground/80">{{ t('gallery.details.tagName') }}</span>
              <span class="truncate" :title="currentTag.name">
                {{ currentTag.name }}
              </span>
            </div>
            <div v-if="currentTag.parentId" class="flex justify-between gap-2">
              <span class="text-foreground/80">{{ t('gallery.details.parentTagId') }}</span>
              <span>{{ currentTag.parentId }}</span>
            </div>
            <div class="flex justify-between gap-2">
              <span class="text-foreground/80">{{ t('gallery.details.assetCount') }}</span>
              <span>{{ t('gallery.details.itemCount', { count: currentTag.assetCount }) }}</span>
            </div>
            <div class="flex justify-between gap-2">
              <span class="text-foreground/80">{{ t('gallery.details.sortOrder') }}</span>
              <span>{{ currentTag.sortOrder }}</span>
            </div>
          </div>
        </div>
      </div>

      <!-- 批量操作 -->
      <div v-else-if="detailsFocus.type === 'batch'" class="space-y-4">
        <h3 class="font-medium">{{ t('gallery.details.batch.title') }}</h3>

        <div class="text-sm text-muted-foreground">
          {{ t('gallery.details.batch.selectedCount', { count: selectedCount }) }}
        </div>

        <div class="space-y-2">
          <h4 class="text-sm font-medium">{{ t('gallery.details.review.title') }}</h4>
          <AssetReviewControls
            :rating="batchReviewRating"
            :review-flag="batchReviewFlag"
            :rating-indeterminate="batchRatingIndeterminate"
            :flag-indeterminate="batchFlagIndeterminate"
            @set-rating="handleSetRating"
            @clear-rating="handleClearRating"
            @set-flag="handleSetRejected"
            @clear-flag="handleClearRejected"
          />
        </div>

        <div>
          <div class="mb-2 flex items-center justify-between">
            <h4 class="text-sm font-medium">{{ t('gallery.details.tags.title') }}</h4>
            <Popover :open="showTagSelector" @update:open="handleTagSelectorOpen">
              <PopoverTrigger as-child>
                <Button variant="sidebarGhost" size="sm" class="h-6 gap-1 px-2 text-xs">
                  <svg
                    xmlns="http://www.w3.org/2000/svg"
                    width="12"
                    height="12"
                    viewBox="0 0 24 24"
                    fill="none"
                    stroke="currentColor"
                    stroke-width="2"
                    stroke-linecap="round"
                    stroke-linejoin="round"
                  >
                    <path d="M5 12h14" />
                    <path d="M12 5v14" />
                  </svg>
                  {{ t('gallery.details.tags.add') }}
                </Button>
              </PopoverTrigger>
              <PopoverContent align="end" class="p-0">
                <TagSelectorPopover
                  :tags="store.tags"
                  :selected-tag-ids="batchSelectedTagIds"
                  @toggle="handleToggleBatchTag"
                />
              </PopoverContent>
            </Popover>
          </div>

          <div v-if="batchCommonTags.length > 0" class="flex flex-wrap gap-1.5">
            <span
              v-for="tag in batchCommonTags"
              :key="tag.id"
              class="group inline-flex items-center gap-1 rounded bg-primary/10 px-2 py-1 text-xs text-primary transition-colors hover:bg-primary/20"
            >
              <span>{{ tag.name }}</span>
              <button
                class="flex h-3 w-3 items-center justify-center rounded-full opacity-60 transition-opacity hover:bg-primary/30 hover:opacity-100"
                @click="handleRemoveBatchTag(tag.id)"
              >
                <svg
                  xmlns="http://www.w3.org/2000/svg"
                  width="10"
                  height="10"
                  viewBox="0 0 24 24"
                  fill="none"
                  stroke="currentColor"
                  stroke-width="2"
                  stroke-linecap="round"
                  stroke-linejoin="round"
                >
                  <path d="M18 6 6 18" />
                  <path d="m6 6 12 12" />
                </svg>
              </button>
            </span>
          </div>
          <div v-else class="text-xs text-muted-foreground">
            {{ t('gallery.details.tags.empty') }}
          </div>
        </div>

        <div class="space-y-2">
          <h4 class="text-sm font-medium">{{ t('gallery.details.asset.description') }}</h4>
          <Input
            :model-value="batchDescriptionDraft"
            :disabled="batchDescriptionDisabled"
            :placeholder="t('gallery.details.asset.descriptionPlaceholder')"
            class="h-6 rounded-sm px-2 text-xs md:text-xs"
            @update:model-value="updateBatchDescriptionDraft"
            @blur="handleBatchDescriptionCommit"
            @keydown.enter.prevent="handleBatchDescriptionCommit"
            @keydown.esc.prevent="resetBatchDescriptionDraft"
          />
        </div>

        <template v-if="batchActiveAsset">
          <h4 class="text-sm font-medium">{{ t('gallery.details.batch.currentFocus') }}</h4>
          <AssetDetailsContent
            :asset="batchActiveAsset"
            :thumbnail-url="batchThumbnailUrl"
            :asset-url="batchAssetUrl"
          />
        </template>
        <div v-else class="text-xs text-muted-foreground">
          {{ t('gallery.details.batch.focusUnavailable') }}
        </div>

        <Separator />

        <div class="space-y-2">
          <p class="text-sm font-medium">{{ t('gallery.details.batch.helpTitle') }}</p>
          <div class="text-xs text-muted-foreground">
            {{ t('gallery.details.batch.reviewHint') }}
          </div>
        </div>
      </div>
    </div>
  </ScrollArea>
</template>
