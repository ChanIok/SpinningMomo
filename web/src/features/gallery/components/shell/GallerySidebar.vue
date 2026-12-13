<script setup lang="ts">
import { computed, onMounted, ref } from 'vue'
import { storeToRefs } from 'pinia'
import { useRouter } from 'vue-router'
import { cn } from '@/lib/utils'
import { useI18n } from '@/composables/useI18n'
import { useToast } from '@/composables/useToast'
import { isLocalAccess } from '@/core/access'
import { Button } from '@/components/ui/button'
import { ScrollArea } from '@/components/ui/scroll-area'
import { Split } from '@/components/ui/split'
import { Tooltip, TooltipContent, TooltipProvider, TooltipTrigger } from '@/components/ui/tooltip'
import {
  ChevronDown,
  ChevronRight,
  House,
  Images,
  ListChevronsDownUp,
  Map,
  Plus,
  Settings,
} from '@lucide/vue'
import {
  AlertDialog,
  AlertDialogAction,
  AlertDialogCancel,
  AlertDialogContent,
  AlertDialogDescription,
  AlertDialogFooter,
  AlertDialogHeader,
  AlertDialogTitle,
} from '@/components/ui/alert-dialog'
import {
  useGallerySidebar,
  useGalleryData,
  useGalleryAssetActions,
  useGalleryFolderActions,
  useGallerySplitPresentation,
} from '../../composables'
import { useGalleryOverlayHistory } from '../../composables/useGalleryOverlayHistory'
import { useGalleryStore } from '../../store'
import { useSettingsStore } from '@/features/settings/store'
import { pushWithViewTransition } from '@/router/viewTransition'
import type { FolderTreeNode } from '../../types'
import FolderTreeItem from '../folders/FolderTreeItem.vue'
import TagTreeItem from '../tags/TagTreeItem.vue'
import TagInlineEditor from '../tags/TagInlineEditor.vue'
import GalleryScanDialog from '../dialogs/GalleryScanDialog.vue'
import InfinityNikkiMetadataExtractDialog from '../infinity_nikki/InfinityNikkiMetadataExtractDialog.vue'
import { galleryApi } from '../../api'
import { hasGalleryAssetDragIds } from '../../composables/useGalleryDragPayload'
import type { ScanAssetsParams } from '../../api/dto'
import {
  extractInfinityNikkiUidFromFolderPath,
  INFINITY_NIKKI_LAST_UID_STORAGE_KEY,
} from '@/extensions/infinity_nikki'

const galleryData = useGalleryData()
const assetActions = useGalleryAssetActions()
const folderActions = useGalleryFolderActions()
const galleryStore = useGalleryStore()
const overlayHistory = useGalleryOverlayHistory()
const settingsStore = useSettingsStore()
const router = useRouter()
const { sidebarFolderSplitSize, isFoldersCollapsed, isTagsCollapsed } = storeToRefs(galleryStore)
const { toggleFoldersCollapse, toggleTagsCollapse } = galleryStore
const { toast } = useToast()
const { t } = useI18n()
const { showHandle: showSplitHandle, dividerSize: splitDividerSize } = useGallerySplitPresentation()
// 侧边栏仍展示图库树，但所有宿主机文件操作都由这个能力开关统一控制。
const canUseLocalFileSystem = computed(() => isLocalAccess())
const showMapEntry = computed(
  () => isLocalAccess() && settingsStore.appSettings.extensions.infinityNikki.enable
)

const isSplitDisabled = computed(() => isFoldersCollapsed.value || isTagsCollapsed.value)

const effectiveMin = computed(() => (isFoldersCollapsed.value ? '36px' : '100px'))
const effectiveMax = computed(() => (isTagsCollapsed.value ? '100%' : 0.8))

const effectiveSplitSize = computed<number | string>({
  get() {
    if (isFoldersCollapsed.value) return '36px'
    if (isTagsCollapsed.value) return 'calc(100% - 36px)'
    return sidebarFolderSplitSize.value
  },
  set(val) {
    if (!isFoldersCollapsed.value && !isTagsCollapsed.value) {
      sidebarFolderSplitSize.value = val
    }
  },
})

const {
  folders,
  foldersError,
  tags,
  tagsError,
  selectedFolder,
  selectedTag,
  collapseAllFolders,
  collapseAllTags,
  selectFolder,
  clearFolderFilter,
  createFolder,
  updateFolderDisplayName,
  openFolderInExplorer,
  removeFolderWatch,
  selectTag,
  selectAllMedia,
  loadTagTree,
  createTag,
  updateTag,
  deleteTag,
} = useGallerySidebar()

// 标签创建状态
const isCreatingTag = ref(false)

const showAddFolderDialog = ref(false)
const showInfinityNikkiMetadataDialog = ref(false)
const infinityNikkiMetadataFolderId = ref<number | null>(null)
const infinityNikkiMetadataFolderName = ref('')
const infinityNikkiMetadataInitialUid = ref('')
const showRescanDialog = ref(false)
const rescanFolderId = ref<number | null>(null)
const rescanFolderName = ref('')

const isAllMediaSelected = computed(
  () => selectedFolder.value === null && selectedTag.value === null
)

function startAddFolder() {
  // 远端不能创建真实目录或打开目录选择框。
  if (!canUseLocalFileSystem.value) {
    return
  }
  showAddFolderDialog.value = true
}

function handleAddFolderDialogOpenChange(open: boolean) {
  showAddFolderDialog.value = open
}

function openInfinityNikkiMetadataDialog(folderId: number, folderName: string) {
  infinityNikkiMetadataFolderId.value = folderId
  infinityNikkiMetadataFolderName.value = folderName
  const targetFolder = findFolderById(folders.value, folderId)
  const uidFromFolderPath = targetFolder
    ? extractInfinityNikkiUidFromFolderPath(targetFolder.path)
    : null
  const uidFromStorage = localStorage.getItem(INFINITY_NIKKI_LAST_UID_STORAGE_KEY)?.trim() || ''
  infinityNikkiMetadataInitialUid.value = uidFromFolderPath ?? uidFromStorage
  showInfinityNikkiMetadataDialog.value = true
}

function handleInfinityNikkiMetadataDialogOpenChange(open: boolean) {
  showInfinityNikkiMetadataDialog.value = open
  if (!open) {
    infinityNikkiMetadataFolderId.value = null
    infinityNikkiMetadataFolderName.value = ''
    infinityNikkiMetadataInitialUid.value = ''
  }
}

function openRescanDialog(folderId: number, folderName: string) {
  // 扫描对话框只允许从本机页面打开。
  if (!canUseLocalFileSystem.value) {
    return
  }
  rescanFolderId.value = folderId
  rescanFolderName.value = folderName
  showRescanDialog.value = true
}

function handleRescanDialogOpenChange(open: boolean) {
  showRescanDialog.value = open
}

function resetRescanDialogState() {
  showRescanDialog.value = false
  rescanFolderId.value = null
  rescanFolderName.value = ''
}

function findFolderById(nodes: FolderTreeNode[], folderId: number): FolderTreeNode | null {
  for (const node of nodes) {
    if (node.id === folderId) {
      return node
    }
    const foundInChildren = findFolderById(node.children, folderId)
    if (foundInChildren) {
      return foundInChildren
    }
  }
  return null
}

function startCreateTag() {
  isCreatingTag.value = true
}

async function handleCreateTag(name: string) {
  try {
    await createTag(name)
    isCreatingTag.value = false
  } catch {
    // 错误已在 useGallerySidebar 记录。
  }
}

function handleCancelCreateTag() {
  isCreatingTag.value = false
}

async function handleRenameTag(tagId: number, newName: string) {
  try {
    await updateTag(tagId, newName)
  } catch {
    // 错误已在 useGallerySidebar 记录。
  }
}

async function handleCreateChildTag(parentId: number, name: string) {
  try {
    await createTag(name, parentId)
  } catch {
    // 错误已在 useGallerySidebar 记录。
  }
}

async function handleDeleteTag(tagId: number) {
  try {
    await deleteTag(tagId)
  } catch {
    // 错误已在 useGallerySidebar 记录。
  }
}

function folderExistsById(nodes: FolderTreeNode[], folderId: number): boolean {
  for (const node of nodes) {
    if (node.id === folderId) {
      return true
    }
    if (node.children && folderExistsById(node.children, folderId)) {
      return true
    }
  }
  return false
}

// 创建子目录后刷新整棵树并展开父节点，让空目录立即可见。
async function handleCreateChildFolder(parentFolderId: number, name: string) {
  try {
    await createFolder(parentFolderId, name)
    await galleryData.loadFolderTree()
    galleryStore.setFolderExpanded(parentFolderId, true)
    toast.success(t('gallery.sidebar.folders.create.successTitle'), {
      description: t('gallery.sidebar.folders.create.successDescription', { name }),
    })
  } catch (error) {
    const message = error instanceof Error ? error.message : String(error)
    toast.error(t('gallery.sidebar.folders.create.failedTitle'), { description: message })
  }
}

async function handleRenameFolderDisplayName(folderId: number, displayName: string) {
  try {
    await updateFolderDisplayName(folderId, displayName)
    await galleryData.loadFolderTree()

    if (selectedFolder.value === folderId) {
      const folderName = displayName.trim()
      selectFolder(folderId, folderName)
    }
  } catch (error) {
    const message = error instanceof Error ? error.message : String(error)
    toast.error(t('gallery.sidebar.folders.rename.failedTitle'), { description: message })
  }
}

async function handleOpenFolderInExplorer(folderId: number) {
  // 双重保护：按钮已隐藏时，仍阻止其他事件入口调用资源管理器。
  if (!canUseLocalFileSystem.value) {
    return
  }

  try {
    await openFolderInExplorer(folderId)
  } catch (error) {
    const message = error instanceof Error ? error.message : String(error)
    toast.error(t('gallery.sidebar.folders.openInExplorer.failedTitle'), { description: message })
  }
}

async function handleRemoveFolderWatch(folderId: number) {
  try {
    await removeFolderWatch(folderId)

    await galleryData.loadFolderTree()

    const currentSelectedFolderId = selectedFolder.value
    if (
      currentSelectedFolderId !== null &&
      !folderExistsById(galleryStore.folders, currentSelectedFolderId)
    ) {
      clearFolderFilter()
    } else {
      await galleryData.refreshCurrentQuery()
    }

    toast.success(t('gallery.sidebar.folders.removeWatch.successTitle'), {
      description: t('gallery.sidebar.folders.removeWatch.successDescription'),
    })
  } catch (error) {
    const message = error instanceof Error ? error.message : String(error)
    toast.error(t('gallery.sidebar.folders.removeWatch.failedTitle'), { description: message })
  }
}

async function confirmRescanFolder() {
  // 权限在对话框打开后发生变化时，先清理状态再退出。
  if (!canUseLocalFileSystem.value) {
    resetRescanDialogState()
    return
  }

  const folderId = rescanFolderId.value
  if (folderId === null) {
    return
  }

  const targetFolder = findFolderById(folders.value, folderId)
  if (!targetFolder) {
    toast.error(t('gallery.sidebar.folders.rescan.failedTitle'), {
      description: t('gallery.sidebar.folders.rescan.folderNotFoundDescription'),
    })
    resetRescanDialogState()
    return
  }

  try {
    const rescanParams: ScanAssetsParams = {
      directory: targetFolder.path,
      forceReanalyze: true,
      rebuildThumbnails: true,
    }
    const result = await galleryData.startScanAssets(rescanParams)
    toast.success(t('gallery.sidebar.folders.rescan.queuedTitle'), {
      description: t('gallery.sidebar.folders.rescan.queuedDescription', {
        taskId: result.taskId,
      }),
    })
    resetRescanDialogState()
  } catch (error) {
    const message = error instanceof Error ? error.message : String(error)
    toast.error(t('gallery.sidebar.folders.rescan.failedTitle'), { description: message })
  }
}

async function handleDropAssetsToFolder(folderId: number, assetIds: number[]) {
  await assetActions.moveAssetsToFolderByIds(folderId, assetIds)
}

// 将文件夹树右键命中的节点作为粘贴目标，不依赖当前筛选状态。
async function handlePasteClipboardToFolder(folderId: number) {
  // 系统剪贴板导入只允许本机页面触发。
  if (!canUseLocalFileSystem.value) {
    return
  }

  await folderActions.pasteClipboardToFolder(folderId)
}

async function handleDropAssetsToTag(tagId: number, assetIds: number[]) {
  const uniqueIds = [...new Set(assetIds)]
  if (uniqueIds.length === 0) {
    return
  }

  try {
    const result = await galleryApi.addTagToAssets({
      assetIds: uniqueIds,
      tagId,
    })
    const affectedCount = result.affectedCount ?? 0
    const failedCount = result.failedCount ?? 0
    const unchangedCount = result.unchangedCount ?? 0

    if (!result.success && affectedCount === 0) {
      throw new Error(
        t('gallery.sidebar.tags.addAssets.failedDescription', {
          failed: failedCount,
          unchanged: unchangedCount,
        })
      )
    }

    const tag = assetActions.findTag(tagId)
    if (tag) {
      galleryStore.addTagsToAssetMap(uniqueIds, [tag])
    }
    await assetActions.refreshTagViewsAfterMutation([tagId])
    galleryStore.clearSelection()

    if (result.success && failedCount === 0 && unchangedCount === 0) {
      toast.success(t('gallery.sidebar.tags.addAssets.successTitle'), {
        description: t('gallery.sidebar.tags.addAssets.successDescription', {
          count: affectedCount,
        }),
      })
    } else {
      toast.warning(t('gallery.sidebar.tags.addAssets.partialTitle'), {
        description: t('gallery.sidebar.tags.addAssets.partialDescription', {
          affected: affectedCount,
          failed: failedCount,
          unchanged: unchangedCount,
        }),
      })
    }
  } catch (error) {
    const message = error instanceof Error ? error.message : String(error)
    toast.error(t('gallery.sidebar.tags.addAssets.failedTitle'), { description: message })
  }
}

function handleSidebarDragOver(event: DragEvent) {
  if (!hasGalleryAssetDragIds(event)) {
    return
  }
  // 让侧边栏空白区域也保持可放置手势，避免出现系统“禁止”图标。
  event.preventDefault()
  if (event.dataTransfer) {
    event.dataTransfer.dropEffect = 'move'
  }
}

function handleSidebarDrop(event: DragEvent) {
  if (!hasGalleryAssetDragIds(event)) {
    return
  }
  // 真正移动仍由 FolderTreeItem 的 drop 处理；这里仅消费默认 drop 行为。
  event.preventDefault()
}

function isEditableTarget(target: EventTarget | null): boolean {
  if (!(target instanceof HTMLElement)) {
    return false
  }

  return target.isContentEditable || ['INPUT', 'TEXTAREA', 'SELECT'].includes(target.tagName)
}

function handleSidebarContextMenu(event: MouseEvent) {
  if (isEditableTarget(event.target)) {
    return
  }

  event.preventDefault()
}

// 鼠标按下和触摸轻点都会在聚焦前触发 mousedown，触摸滚动则不会。
// 标记只跟随本次焦点，避免暗房审片快捷键让侧栏重新出现焦点框。
function handleNavigationMouseDown(event: MouseEvent) {
  if (event.button !== 0 || !(event.target instanceof Element)) return
  event.target.closest('[data-gallery-nav]')?.setAttribute('data-pointer-focus', '')
}

function handleNavigationFocusOut(event: FocusEvent) {
  if (event.target instanceof Element) {
    event.target.removeAttribute('data-pointer-focus')
  }
}

async function openPreferences() {
  if (overlayHistory.snapshot.value.overlay === 'folder') {
    await overlayHistory.closeFolderDrawer()
  }
  await overlayHistory.openPreferencesPanel()
}

function openHome() {
  void pushWithViewTransition(router, { name: 'home' })
}

function openMap() {
  if (!showMapEntry.value) {
    return
  }
  void pushWithViewTransition(router, '/map')
}

onMounted(() => {
  galleryData.loadFolderTree()
  loadTagTree()
})
</script>

<template>
  <div
    class="flex h-full flex-col select-none"
    @mousedown.capture="handleNavigationMouseDown"
    @focusout="handleNavigationFocusOut"
    @dragover="handleSidebarDragOver"
    @drop="handleSidebarDrop"
    @contextmenu="handleSidebarContextMenu"
  >
    <AlertDialog :open="showRescanDialog" @update:open="handleRescanDialogOpenChange">
      <AlertDialogContent>
        <AlertDialogHeader>
          <AlertDialogTitle>
            {{
              t('gallery.sidebar.folders.rescan.confirmTitle', {
                name: rescanFolderName,
              })
            }}
          </AlertDialogTitle>
          <AlertDialogDescription>
            {{ t('gallery.sidebar.folders.rescan.confirmDescription') }}
          </AlertDialogDescription>
        </AlertDialogHeader>
        <AlertDialogFooter>
          <AlertDialogCancel @click="resetRescanDialogState">
            {{ t('gallery.sidebar.folders.rescan.cancel') }}
          </AlertDialogCancel>
          <AlertDialogAction @click="confirmRescanFolder">
            {{ t('gallery.sidebar.folders.rescan.confirm') }}
          </AlertDialogAction>
        </AlertDialogFooter>
      </AlertDialogContent>
    </AlertDialog>

    <!-- 顶部固定全媒体选项（不参与滚动） -->
    <div class="p-4 pb-1">
      <button
        type="button"
        data-gallery-nav
        :class="
          cn(
            'flex h-8 w-full cursor-default items-center gap-2 rounded-md px-2 text-left text-sm transition-colors duration-200 ease-out outline-none',
            isAllMediaSelected
              ? 'bg-sidebar-accent font-medium text-primary hover:text-primary [&_svg]:text-primary'
              : 'text-sidebar-foreground hover:bg-sidebar-hover hover:text-sidebar-accent-foreground'
          )
        "
        @click="selectAllMedia"
      >
        <Images class="h-4 w-4 shrink-0" />
        <span class="min-w-0 truncate">{{ t('gallery.sidebar.allMedia') }}</span>
      </button>
    </div>

    <!-- 导航菜单（文件夹与标签树，垂直 Split 可拖拽） -->
    <div class="min-h-0 flex-1">
      <Split
        v-model:size="effectiveSplitSize"
        direction="vertical"
        :min="effectiveMin"
        :max="effectiveMax"
        :disabled="isSplitDisabled"
        :divider-size="splitDividerSize"
        :show-handle="showSplitHandle"
        divider-line-class="bg-transparent"
      >
        <!-- 文件夹区域 -->
        <template #1>
          <div class="flex h-full flex-col pt-2 pb-1">
            <!-- 文件夹标头（可点击折叠/展开） -->
            <div
              class="group flex flex-shrink-0 cursor-pointer items-center justify-between px-3 pb-1 transition-colors select-none hover:text-foreground"
              @click="toggleFoldersCollapse"
            >
              <div
                class="flex items-center gap-1.5 px-1 py-1 text-xs font-medium tracking-wider text-foreground/80 uppercase transition-colors group-hover:text-foreground"
              >
                <component
                  :is="isFoldersCollapsed ? ChevronRight : ChevronDown"
                  class="h-3.5 w-3.5 shrink-0 transition-transform duration-200"
                />
                <span>{{ t('gallery.sidebar.folders.title') }}</span>
              </div>
              <TooltipProvider :delay-duration="300">
                <div class="flex items-center gap-1" @click.stop>
                  <Tooltip>
                    <TooltipTrigger as-child>
                      <Button variant="sidebarGhost" size="icon-xs" @click="collapseAllFolders">
                        <ListChevronsDownUp class="h-3 w-3" />
                      </Button>
                    </TooltipTrigger>
                    <TooltipContent side="bottom">
                      {{ t('gallery.sidebar.folders.collapseAll') }}
                    </TooltipContent>
                  </Tooltip>
                  <!-- LAN 页面不显示创建真实图库目录的入口。 -->
                  <Tooltip v-if="canUseLocalFileSystem">
                    <TooltipTrigger as-child>
                      <Button variant="sidebarGhost" size="icon-xs" @click="startAddFolder">
                        <Plus class="h-3 w-3" />
                      </Button>
                    </TooltipTrigger>
                    <TooltipContent side="bottom">
                      {{ t('gallery.sidebar.folders.add') }}
                    </TooltipContent>
                  </Tooltip>
                </div>
              </TooltipProvider>
            </div>
            <!-- 错误状态 -->
            <div v-if="foldersError" class="px-6 text-xs text-destructive">
              {{ foldersError }}
            </div>
            <!-- 文件夹树列表（可滚动，外层 Pane 承担 200ms 高度平滑过渡） -->
            <ScrollArea
              v-else
              class="min-h-0 flex-1 transition-opacity duration-200"
              :class="isFoldersCollapsed ? 'pointer-events-none opacity-0' : 'opacity-100'"
            >
              <div class="space-y-1 pt-1.5 pr-3 pb-1 pl-4">
                <FolderTreeItem
                  v-for="folder in folders"
                  :key="folder.id"
                  :folder="folder"
                  :selected-folder="selectedFolder"
                  :depth="0"
                  @select="selectFolder"
                  @clear-selection="clearFolderFilter"
                  @create-child="handleCreateChildFolder"
                  @rename-display-name="handleRenameFolderDisplayName"
                  @open-in-explorer="handleOpenFolderInExplorer"
                  @remove-watch="handleRemoveFolderWatch"
                  @rescan-folder="openRescanDialog"
                  @extract-infinity-nikki-metadata="openInfinityNikkiMetadataDialog"
                  @drop-assets-to-folder="handleDropAssetsToFolder"
                  @paste-clipboard="handlePasteClipboardToFolder"
                />
              </div>
            </ScrollArea>
          </div>
        </template>

        <!-- 标签区域 -->
        <template #2>
          <div class="flex h-full flex-col pb-1">
            <!-- 标签标头（可点击折叠/展开） -->
            <div
              class="group flex flex-shrink-0 cursor-pointer items-center justify-between px-3 pb-1 transition-colors select-none hover:text-foreground"
              @click="toggleTagsCollapse"
            >
              <div
                class="flex items-center gap-1.5 px-1 py-1 text-xs font-medium tracking-wider text-foreground/80 uppercase transition-colors group-hover:text-foreground"
              >
                <component
                  :is="isTagsCollapsed ? ChevronRight : ChevronDown"
                  class="h-3.5 w-3.5 shrink-0 transition-transform duration-200"
                />
                <span>{{ t('gallery.sidebar.tags.title') }}</span>
              </div>
              <TooltipProvider :delay-duration="300">
                <div class="flex items-center gap-1" @click.stop>
                  <Tooltip>
                    <TooltipTrigger as-child>
                      <Button variant="sidebarGhost" size="icon-xs" @click="collapseAllTags">
                        <ListChevronsDownUp class="h-3 w-3" />
                      </Button>
                    </TooltipTrigger>
                    <TooltipContent side="bottom">
                      {{ t('gallery.sidebar.tags.collapseAll') }}
                    </TooltipContent>
                  </Tooltip>
                  <Tooltip>
                    <TooltipTrigger as-child>
                      <Button variant="sidebarGhost" size="icon-xs" @click="startCreateTag">
                        <Plus class="h-3 w-3" />
                      </Button>
                    </TooltipTrigger>
                    <TooltipContent side="bottom">
                      {{ t('gallery.sidebar.tags.add') }}
                    </TooltipContent>
                  </Tooltip>
                </div>
              </TooltipProvider>
            </div>
            <!-- 错误状态 -->
            <div v-if="tagsError" class="px-6 text-xs text-destructive">
              {{ tagsError }}
            </div>
            <!-- 标签树列表（可滚动，外层 Pane 承担 200ms 高度平滑过渡） -->
            <ScrollArea
              v-else
              class="min-h-0 flex-1 transition-opacity duration-200"
              :class="isTagsCollapsed ? 'pointer-events-none opacity-0' : 'opacity-100'"
            >
              <div class="space-y-1 pt-1.5 pr-3 pb-1 pl-4">
                <!-- 快速创建标签 -->
                <div v-if="isCreatingTag">
                  <TagInlineEditor
                    :placeholder="t('gallery.sidebar.tags.createPlaceholder')"
                    @confirm="handleCreateTag"
                    @cancel="handleCancelCreateTag"
                  />
                </div>
                <!-- 标签列表 -->
                <TagTreeItem
                  v-for="tag in tags"
                  :key="tag.id"
                  :tag="tag"
                  :selected-tag="selectedTag"
                  :depth="0"
                  @select="selectTag"
                  @rename="handleRenameTag"
                  @create-child="handleCreateChildTag"
                  @delete="handleDeleteTag"
                  @drop-assets-to-tag="handleDropAssetsToTag"
                />
              </div>
            </ScrollArea>
          </div>
        </template>
      </Split>
    </div>

    <div
      v-if="galleryStore.isCompactWindow"
      class="shrink-0 space-y-1 border-t border-border/60 p-2"
    >
      <Button
        variant="ghost"
        class="h-10 w-full justify-start gap-3 px-3 text-sm"
        @click="openHome"
      >
        <House class="size-4" />
        {{ t('app.navigation.home') }}
      </Button>
      <Button
        v-if="showMapEntry"
        variant="ghost"
        class="h-10 w-full justify-start gap-3 px-3 text-sm"
        @click="openMap"
      >
        <Map class="size-4" />
        {{ t('app.navigation.map') }}
      </Button>
      <Button
        variant="ghost"
        class="h-10 w-full justify-start gap-3 px-3 text-sm"
        @click="openPreferences"
      >
        <Settings class="size-4" />
        {{ t('app.navigation.settings') }}
      </Button>
    </div>

    <GalleryScanDialog :open="showAddFolderDialog" @update:open="handleAddFolderDialogOpenChange" />
    <InfinityNikkiMetadataExtractDialog
      :open="showInfinityNikkiMetadataDialog"
      :folder-id="infinityNikkiMetadataFolderId"
      :folder-name="infinityNikkiMetadataFolderName"
      :initial-uid="infinityNikkiMetadataInitialUid"
      @update:open="handleInfinityNikkiMetadataDialogOpenChange"
    />
  </div>
</template>

<style scoped>
:deep([data-gallery-nav]:focus-visible:not([data-pointer-focus])) {
  outline: 2px solid var(--primary);
  outline-offset: -2px;
}
</style>
