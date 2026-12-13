import { editableActions, findConflict, setOverride, type ShortcutOverrides } from './shortcuts'

const symbols: Record<string, string> = {
  ArrowLeft: '←',
  ArrowRight: '→',
  ArrowUp: '↑',
  ArrowDown: '↓',
  Escape: 'Esc',
  Plus: '+',
  Minus: '-',
}

export function keyLabels(binding: string) {
  return binding.split('+').map((key) => symbols[key] ?? key)
}

// 字母按键名匹配，不受 Caps Lock 影响。主键盘和小键盘共享数字及缩放键。
export function bindingFromEvent(event: KeyboardEvent) {
  let key = event.key
  if (key === ' ') key = 'Space'
  else if (key.length === 1) key = key.toUpperCase()
  if (event.shiftKey && event.code.startsWith('Digit')) key = event.code.slice(5)
  const ctrl = event.ctrlKey || event.metaKey
  if (!ctrl && !event.altKey) {
    if (key === '+' || key === '=' || event.code === 'NumpadAdd') return 'Plus'
    if (key === '-' || key === '_' || event.code === 'NumpadSubtract') return 'Minus'
  }
  return [ctrl && 'Ctrl', event.altKey && 'Alt', event.shiftKey && 'Shift', key]
    .filter(Boolean)
    .join('+')
}

// 只录制在浏览器和 WebView 中能稳定区分的键；不占用系统、浏览器和应用外壳的常用组合。
const supported =
  /^(Ctrl\+|Alt\+)?(Shift\+)?([A-Z0-9]|Arrow(Left|Right|Up|Down)|Space|Home|End|PageUp|PageDown|F([1-9]|1[0-2]))$/
const reserved = [
  /^Ctrl\+([0-9A-Z]|F4|PageUp|PageDown|Space)$/,
  /^Ctrl\+Shift\+[BCDIJNPRTVW]$/,
  /^Alt\+(Home|Space|D|Shift\+D)$/,
  /^Alt\+(Shift\+)?(ArrowLeft|ArrowRight|F4)$/,
  /(^|\+)F(1|3|5|6|10|11|12)$/,
]

export function canRecord(binding: string) {
  return supported.test(binding) && !reserved.some((pattern) => pattern.test(binding))
}

export function readOverrides(value: unknown): ShortcutOverrides {
  const overrides: ShortcutOverrides = {}
  if (!value || typeof value !== 'object') return overrides
  for (const id of editableActions) {
    const keys = (value as Record<string, unknown>)[id]
    if (
      Array.isArray(keys) &&
      keys.length <= 2 &&
      keys.every((key) => typeof key === 'string' && canRecord(key))
    ) {
      overrides[id] = [...new Set(keys)]
    }
  }
  // 先读完整组再查冲突，允许两个动作互换默认键。损坏的绑定不能覆盖固定操作。
  for (const id of editableActions) {
    const keys = overrides[id]
    if (keys)
      setOverride(
        overrides,
        id,
        keys.filter((key) => !findConflict(id, key, overrides))
      )
  }
  return overrides
}
