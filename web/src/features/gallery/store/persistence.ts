import { readOverrides } from '../input/keybindings'
import type { ShortcutOverrides } from '../input/shortcuts'
import { wheelModes, type WheelMode } from '../input/wheel'
import type { DateGrouping, ViewMode } from '../types'

export type GalleryDeleteMode = 'recycleBin' | 'permanent'

export interface GallerySettings {
  input: {
    wheelMode: WheelMode
    shortcuts: ShortcutOverrides
  }
  view: {
    size: number
    mode: ViewMode
    dateGrouping: DateGrouping
    useOriginalImagesForCards: boolean
    preloadOriginalImagesForLightbox: boolean
    useNarrowCardSpacing: boolean
    useSquareCardCorners: boolean
    showRatingBadge: boolean
    showDyeCodeBadge: boolean
    showTagBadges: boolean
  }
  navigation: {
    expandedFolderIds: number[]
    expandedTagIds: number[]
    includeSubfolders: boolean
  }
  deletion: {
    mode: GalleryDeleteMode
    confirmRecycleBin: boolean
  }
  layout: {
    sidebarOpen: boolean
    detailsOpen: boolean
    leftSidebarSize: string
    rightDetailsSize: string
    leftSidebarOpenSize: string
    rightDetailsOpenSize: string
    sidebarFolderSplitSize: number | string
    foldersCollapsed: boolean
    tagsCollapsed: boolean
  }
  lightbox: {
    showFilmstrip: boolean
    compareSyncViewport: boolean
  }
}

export const GALLERY_SETTINGS_STORAGE_KEY = 'spinningmomo.gallery.settings'

export function createDefaultGallerySettings(): GallerySettings {
  return {
    input: { wheelMode: 'smart', shortcuts: {} },
    view: {
      size: 256,
      mode: 'adaptive' satisfies ViewMode,
      dateGrouping: 'day' satisfies DateGrouping,
      useOriginalImagesForCards: true,
      preloadOriginalImagesForLightbox: true,
      useNarrowCardSpacing: false,
      useSquareCardCorners: false,
      showRatingBadge: true,
      showDyeCodeBadge: true,
      showTagBadges: true,
    },
    navigation: {
      expandedFolderIds: [],
      expandedTagIds: [],
      includeSubfolders: true,
    },
    deletion: {
      mode: 'recycleBin',
      confirmRecycleBin: false,
    },
    layout: {
      sidebarOpen: true,
      detailsOpen: true,
      leftSidebarSize: '256px',
      rightDetailsSize: '256px',
      leftSidebarOpenSize: '256px',
      rightDetailsOpenSize: '256px',
      sidebarFolderSplitSize: 0.5,
      foldersCollapsed: false,
      tagsCollapsed: false,
    },
    lightbox: {
      showFilmstrip: true,
      compareSyncViewport: true,
    },
  }
}

function isRecord(value: unknown): value is Record<string, unknown> {
  return typeof value === 'object' && value !== null && !Array.isArray(value)
}

export function mergeGallerySettings(stored: unknown, defaults: GallerySettings): GallerySettings {
  const settings = applySettingsDefaults(stored, defaults)
  // 快捷键仅保存与默认值不同的覆盖项，不能按默认空对象逐字段合并。
  const input = isRecord(stored) && isRecord(stored.input) ? stored.input : {}
  settings.input.shortcuts = readOverrides(input.shortcuts)
  if (!wheelModes.includes(settings.input.wheelMode))
    settings.input.wheelMode = defaults.input.wheelMode
  return settings
}

function applySettingsDefaults<T>(stored: unknown, defaults: T): T {
  if (!isRecord(defaults)) {
    return stored === undefined ? defaults : (stored as T)
  }

  const source = isRecord(stored) ? stored : {}
  return Object.fromEntries(
    Object.entries(defaults).map(([key, defaultValue]) => [
      key,
      applySettingsDefaults(source[key], defaultValue),
    ])
  ) as T
}

export function collectTreeIds<T extends { id: number; children: T[] }>(nodes: T[]): number[] {
  const ids: number[] = []

  for (const node of nodes) {
    ids.push(node.id)
    ids.push(...collectTreeIds(node.children))
  }

  return ids
}
