import { ref, watch } from 'vue'
import { useEventListener } from '@vueuse/core'
import { useGalleryStore } from '../store'
import { useGalleryOverlayHistory } from './useGalleryOverlayHistory'

export type GalleryKeyboardScope = 'gallery' | 'lightbox' | 'details'

const OVERLAY_SELECTOR =
  '[role="menu"], [role="dialog"], [role="alertdialog"], [data-slot="popover-content"], ' +
  '[data-slot="dropdown-menu-content"], [data-slot="context-menu-content"], ' +
  '[data-slot="context-menu-sub-content"], [data-slot="dialog-overlay"], ' +
  '[data-slot="alert-dialog-overlay"]'

const OPEN_OVERLAY_SELECTOR =
  '[data-slot="popover-content"][data-state="open"], ' +
  '[data-slot="dropdown-menu-content"][data-state="open"], ' +
  '[data-slot="context-menu-content"][data-state="open"], ' +
  '[data-slot="context-menu-sub-content"][data-state="open"], ' +
  '[data-slot="dialog-content"][data-state="open"], ' +
  '[data-slot="alert-dialog-content"][data-state="open"]'

export function isEditableTarget(target: EventTarget | null): boolean {
  if (!(target instanceof HTMLElement)) {
    return false
  }

  return target.isContentEditable || ['INPUT', 'TEXTAREA', 'SELECT'].includes(target.tagName)
}

function parseKeyboardScope(value: string | null | undefined): GalleryKeyboardScope | null {
  if (value === 'gallery' || value === 'lightbox' || value === 'details') {
    return value
  }
  return null
}

/** 快捷键归属按语义区域追踪，弹层交互不会覆盖原有操作区域。 */
export function useGalleryKeyboardContext() {
  const store = useGalleryStore()
  const overlayHistory = useGalleryOverlayHistory()
  const activeScope = ref<GalleryKeyboardScope | null>(
    store.lightbox.isOpen ? 'lightbox' : 'gallery'
  )
  let isTabNavigation = false

  function hasActiveOverlay(target: EventTarget | null, escape: boolean): boolean {
    const overlay = overlayHistory.snapshot.value.overlay
    // 暗房详情抽屉的 Escape 由暗房按历史层级处理，其他弹层优先消费。
    const closingDetails = escape && overlay === 'lightbox-details'
    if (!closingDetails && target instanceof Element && target.closest(OVERLAY_SELECTOR)) {
      return true
    }

    if (
      store.contextMenu.isOpen ||
      store.moveToFolderDialogOpen ||
      store.deletion.confirmation !== null ||
      store.preferencesDialogOpen ||
      (overlay !== null && overlay !== 'selection' && overlay !== 'lightbox' && !closingDetails)
    ) {
      return true
    }

    return Boolean(document.querySelector(OPEN_OVERLAY_SELECTOR))
  }

  function trackInteraction(event: PointerEvent | FocusEvent) {
    const target = event.target
    if (!(target instanceof Element)) return
    if (event instanceof PointerEvent) {
      if (!event.isPrimary) return
      isTabNavigation = false
    } else if (!isTabNavigation || target === document.body) {
      // 只跟随用户的 Tab 导航，弹层自动恢复焦点不改变操作区域。
      return
    }
    if (target.closest(OVERLAY_SELECTOR)) return

    // 侧栏等导航区域继承页面当前的浏览模式，详情面板等独立区域以最近的声明为准。
    const scope = target
      .closest('[data-gallery-keyboard-scope]')
      ?.getAttribute('data-gallery-keyboard-scope')
    activeScope.value = parseKeyboardScope(scope)
  }

  useEventListener(window, 'pointerdown', trackInteraction, { capture: true })
  useEventListener(window, 'focusin', trackInteraction, { capture: true })
  useEventListener(
    window,
    'keydown',
    (event) => {
      isTabNavigation = event.key === 'Tab'
    },
    { capture: true }
  )

  // 打开、退出暗房和详情抽屉时切换操作区域，不主动改变浏览器焦点。
  watch(
    (): GalleryKeyboardScope =>
      store.lightbox.isOpen
        ? overlayHistory.snapshot.value.overlay === 'lightbox-details'
          ? 'details'
          : 'lightbox'
        : 'gallery',
    (scope) => {
      activeScope.value = scope
    }
  )

  return { activeScope, hasActiveOverlay }
}
