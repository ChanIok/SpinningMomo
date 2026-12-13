import { computed, inject, onScopeDispose, provide, type InjectionKey } from 'vue'
import { useEventListener } from '@vueuse/core'
import { isLocalAccess } from '@/core/access'
import { useGalleryAssetActions } from '../composables/useGalleryAssetActions'
import {
  isEditableTarget,
  useGalleryKeyboardContext,
} from '../composables/useGalleryKeyboardContext'
import { useGalleryStore } from '../store'
import { bindingFromEvent } from './keybindings'
import { actions, appliesTo, keysFor, shortcuts, type Action, type KeyboardMode } from './shortcuts'

type Surface = 'gallery' | 'lightbox'
type Handlers = Partial<Record<Action, () => void>>
interface KeyboardSurface {
  handlers: Handlers
  ready?: () => boolean
}
const surfacesKey: InjectionKey<Partial<Record<Surface, KeyboardSurface>>> =
  Symbol('galleryKeyboard')

export function useGalleryShortcuts(surface: Surface, handlers: Handlers, ready?: () => boolean) {
  const surfaces = inject(surfacesKey)
  if (!surfaces) throw new Error('Gallery shortcuts require GalleryPage')
  const entry = { handlers, ready }
  surfaces[surface] = entry
  onScopeDispose(() => {
    if (surfaces[surface] === entry) delete surfaces[surface]
  })
}

// Space 绑定只在浏览表面触发，控件激活和播放器原生导航优先。
function isControlKey({ target, key }: KeyboardEvent) {
  if (!(target instanceof Element)) return false
  if (
    key === ' ' &&
    target.closest('button, a, [role="button"], [role="switch"], [role="checkbox"]')
  ) {
    return true
  }
  return (
    target.closest('video, audio') !== null &&
    /^( |ArrowLeft|ArrowRight|ArrowUp|ArrowDown|Home|End|PageUp|PageDown|[kmf])$/i.test(key)
  )
}

export function provideGalleryKeyboard() {
  const surfaces: Partial<Record<Surface, KeyboardSurface>> = {}
  provide(surfacesKey, surfaces)
  const store = useGalleryStore()
  const assets = useGalleryAssetActions()
  const { activeScope, hasActiveOverlay } = useGalleryKeyboardContext()
  const mode = computed<KeyboardMode>(() =>
    !store.lightbox.isOpen ? 'gallery' : store.lightbox.mode === 'compare' ? 'compare' : 'lightbox'
  )
  const bindings = computed(() => {
    const result = new Map<string, Action>()
    for (const id of actions) {
      if (!appliesTo(id, mode.value)) continue
      for (const key of keysFor(id, store.gallerySettings.input.shortcuts)) result.set(key, id)
    }
    return result
  })

  // 查询重定位期间旧选区可能仍在；只拦住写操作，翻页和查看不依赖选区。
  function canEditSelection() {
    const { selectedIds, activeAssetId, activeIndex } = store.selection
    if (store.queryStatus !== 'idle' || !selectedIds.size) return false
    if (!store.lightbox.isOpen) return true
    if (
      activeAssetId === undefined ||
      activeIndex === undefined ||
      store.getAssetAt(activeIndex)?.id !== activeAssetId
    )
      return false
    const compare = store.lightbox.compare
    return (
      mode.value !== 'compare' ||
      (compare[compare.activeSide].assetId === activeAssetId &&
        selectedIds.size === 1 &&
        selectedIds.has(activeAssetId))
    )
  }

  const edits: Partial<Record<Action, (key: string) => void>> = {
    pasteTags: assets.pasteCopiedTagsToSelection,
    deleteAssets: () => {
      // 宽屏暗房翻页会保留图库多选集合，Delete 只作用于当前显示的照片。
      if (!store.lightbox.isOpen) return assets.requestDeleteAssets()
      const id = store.selection.activeAssetId
      if (id !== undefined) return assets.requestDeleteAssets([id])
    },
    toggleRejected: () =>
      assets.activeRejected.value
        ? assets.clearSelectedAssetsRejected()
        : assets.setSelectedAssetsRejected(),
    rating: (key: string) =>
      key === '0'
        ? assets.clearSelectedAssetsRating()
        : assets.setSelectedAssetsRating(Number(key)),
  }

  useEventListener(window, 'keydown', (event) => {
    if (event.defaultPrevented || event.isComposing || isEditableTarget(event.target)) return
    const key = bindingFromEvent(event)
    const action = bindings.value.get(key)
    if (!action) return

    const surface = store.lightbox.isOpen ? 'lightbox' : 'gallery'
    const entry = surfaces[surface]
    if (!entry || (surface === 'lightbox' && store.lightbox.isClosing)) return

    if (hasActiveOverlay(event.target, action === 'escape') || isControlKey(event)) return

    // Esc、全选、粘贴文件属于页面；详情面板不接管照片操作。
    const pageAction = action === 'escape' || action === 'selectAll' || action === 'pasteFiles'
    if (!pageAction && (activeScope.value !== surface || entry.ready?.() === false)) return
    if (action === 'copyAssets' && (!store.selectedCount || window.getSelection()?.toString())) {
      return
    }
    if ((action === 'copyAssets' || action === 'pasteFiles') && !isLocalAccess()) return

    event.preventDefault()
    if (event.repeat && !('repeat' in shortcuts[action])) return
    if (action === 'selectAll') {
      // 暗房也要阻止整页文字全选，但不能选中背后的缩略图。
      if (surface === 'lightbox') return
      window.getSelection()?.removeAllRanges()
      activeScope.value = 'gallery'
    }
    const edit = edits[action]
    if (edit) {
      if (canEditSelection()) edit(key)
      return
    }
    if (action === 'copyAssets') void assets.handleCopyAssetsToClipboard()
    else if (action === 'copyTags') void assets.copySelectedAssetTags()
    else entry.handlers[action]?.()
  })
}
