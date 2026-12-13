// 对比是暗房的子状态，进入对比后仍可使用暗房的通用动作。
type Scope = 'both' | 'gallery' | 'lightbox' | 'compare'
interface Shortcut {
  scope: Scope
  keys: readonly string[]
  repeat?: true
  group?: 'browse' | 'review' | 'lightbox' | 'compare'
}

export const shortcuts = {
  previousAsset: { scope: 'lightbox', keys: ['ArrowLeft', 'A'], group: 'browse', repeat: true },
  nextAsset: { scope: 'lightbox', keys: ['ArrowRight', 'D'], group: 'browse', repeat: true },
  toggleRejected: { scope: 'both', keys: ['X'], group: 'review' },
  toggleCompare: { scope: 'both', keys: ['C'], group: 'review' },
  toggleImmersive: { scope: 'lightbox', keys: ['F'], group: 'lightbox' },
  toggleFitActual: { scope: 'lightbox', keys: ['Z', 'Space'], group: 'lightbox' },
  rotateLeft: { scope: 'lightbox', keys: [], group: 'lightbox' },
  rotateRight: { scope: 'lightbox', keys: [], group: 'lightbox' },
  swapCompare: { scope: 'compare', keys: ['S'], group: 'compare' },
  toggleCompareSide: { scope: 'compare', keys: ['ArrowUp', 'ArrowDown'], group: 'compare' },
  toggleCompareSync: { scope: 'compare', keys: [], group: 'compare' },

  // 无分组的固定操作参与相同的匹配和冲突检查，但不出现在设置中。
  escape: { scope: 'both', keys: ['Escape'] },
  selectAll: { scope: 'both', keys: ['Ctrl+A'] },
  copyAssets: { scope: 'both', keys: ['Ctrl+C'] },
  pasteFiles: { scope: 'gallery', keys: ['Ctrl+V'] },
  copyTags: { scope: 'both', keys: ['Ctrl+Shift+C'] },
  pasteTags: { scope: 'both', keys: ['Ctrl+Shift+V'] },
  deleteAssets: { scope: 'both', keys: ['Delete'] },
  rating: { scope: 'both', keys: ['0', '1', '2', '3', '4', '5'] },
  zoomIn: { scope: 'lightbox', keys: ['Plus'], repeat: true },
  zoomOut: { scope: 'lightbox', keys: ['Minus'], repeat: true },
} as const satisfies Record<string, Shortcut>

export type Action = keyof typeof shortcuts
export type EditableAction = {
  [K in Action]: (typeof shortcuts)[K] extends { group: string } ? K : never
}[Action]
export type ShortcutOverrides = Partial<Record<EditableAction, string[]>>
export type KeyboardMode = 'gallery' | 'lightbox' | 'compare'

export const actions = Object.keys(shortcuts) as Action[]
function isEditable(id: Action): id is EditableAction {
  return 'group' in shortcuts[id]
}

export const editableActions = actions.filter(isEditable)

export function appliesTo(id: Action, mode: KeyboardMode) {
  const scope = shortcuts[id].scope
  return scope === 'both' || scope === mode || (scope === 'lightbox' && mode === 'compare')
}

function scopesOverlap(a: Action, b: Action) {
  const modes: KeyboardMode[] = ['gallery', 'lightbox', 'compare']
  return modes.some((mode) => appliesTo(a, mode) && appliesTo(b, mode))
}

export function keysFor(id: Action, overrides: ShortcutOverrides): readonly string[] {
  const defaults: readonly string[] = shortcuts[id].keys
  if (!isEditable(id)) return defaults
  const custom = overrides[id]
  if (custom) return custom

  // 新增默认键不抢占已有的自定义绑定；用户释放该键后自动恢复默认。
  return defaults.filter(
    (key) =>
      !editableActions.some((other) => overrides[other]?.includes(key) && scopesOverlap(id, other))
  )
}

export function setOverride(
  overrides: ShortcutOverrides,
  id: EditableAction,
  keys: readonly string[]
) {
  const defaults = shortcuts[id].keys
  if (keys.length === defaults.length && keys.every((key, i) => key === defaults[i])) {
    delete overrides[id]
  } else {
    overrides[id] = [...keys]
  }
}

export function findConflict(id: EditableAction, key: string, overrides: ShortcutOverrides) {
  return actions.find(
    (other) => other !== id && keysFor(other, overrides).includes(key) && scopesOverlap(id, other)
  )
}
