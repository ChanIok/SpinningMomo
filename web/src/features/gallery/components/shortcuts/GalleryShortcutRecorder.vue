<script setup lang="ts">
import { computed, ref } from 'vue'
import { Plus, Undo2 } from '@lucide/vue'
import { Button } from '@/components/ui/button'
import { useI18n } from '@/composables/useI18n'
import { isWebView } from '@/core/env'
import { useSettingsStore } from '@/features/settings/store'
import { calculateModifiers } from '@/features/settings/utils/hotkeyUtils'
import { useGalleryStore } from '../../store'
import { bindingFromEvent, canRecord, keyLabels } from '../../input/keybindings'
import {
  findConflict,
  keysFor,
  setOverride,
  shortcuts,
  type EditableAction,
} from '../../input/shortcuts'

const props = defineProps<{ action: EditableAction }>()
const { t } = useI18n()
const store = useGalleryStore()
const settings = useSettingsStore()
const recording = ref<number | null>(null)
const error = ref('')
const label = computed(() => t('gallery.input.actions.' + props.action))
const overrides = computed(() => store.gallerySettings.input.shortcuts)
const keys = computed(() => keysFor(props.action, overrides.value))

function cancel() {
  recording.value = null
  error.value = ''
}

function save(next: readonly string[]) {
  for (const key of next) {
    const other = findConflict(props.action, key, overrides.value)
    if (other) {
      error.value = t('gallery.input.conflict', {
        key: keyLabels(key).join('+'),
        action: t('gallery.input.actions.' + other),
      })
      return
    }
  }
  setOverride(overrides.value, props.action, next)
  cancel()
}

function start(event: MouseEvent, index: number) {
  if (event.currentTarget instanceof HTMLButtonElement) event.currentTarget.focus()
  recording.value = index
}

function record(event: KeyboardEvent) {
  const index = recording.value
  if (index === null) return
  if (event.key === 'Tab') return cancel()
  event.stopPropagation()
  event.preventDefault()
  if (
    event.isComposing ||
    event.repeat ||
    ['Control', 'Shift', 'Alt', 'Meta'].includes(event.key)
  ) {
    return
  }
  if (event.key === 'Escape') return cancel()
  if (event.key === 'Backspace') return save(keys.value.filter((_, i) => i !== index))

  const binding = bindingFromEvent(event)
  // 仅在检查 Windows 宿主热键时使用 VK，不将其写入图库配置。
  const modifiers = calculateModifiers(event.shiftKey, event.ctrlKey, event.altKey, event.metaKey)
  const globalConflict =
    isWebView() &&
    Object.values(settings.appSettings.app.hotkey).some(
      (hotkey) => hotkey.key === event.keyCode && hotkey.modifiers === modifiers
    )
  if (globalConflict || (event.metaKey && isWebView()) || !canRecord(binding)) {
    error.value = t('gallery.input.reserved')
    return
  }
  if (keys.value.some((key, i) => i !== index && key === binding)) {
    error.value = t('gallery.input.duplicate')
    return
  }
  const next = [...keys.value]
  next[index] = binding
  save(next)
}
</script>

<template>
  <div class="px-3 py-1.5">
    <div class="flex flex-wrap items-center justify-between gap-2">
      <span class="text-sm text-foreground">{{ label }}</span>
      <div class="ml-auto flex flex-wrap items-center justify-end gap-1.5">
        <Button
          v-if="overrides[action]"
          variant="ghost"
          size="icon-xs"
          class="text-muted-foreground hover:text-foreground"
          :title="t('gallery.input.reset')"
          :aria-label="t('gallery.input.resetOne', { action: label })"
          @click="save(shortcuts[action].keys)"
          @blur="cancel"
        >
          <Undo2 class="size-3.5" />
        </Button>
        <button
          v-for="(_, i) in Math.min(keys.length + 1, 2)"
          :key="i"
          type="button"
          class="inline-flex h-7 min-w-10 items-center justify-center rounded-md px-2.5 text-xs font-medium shadow-none transition-colors focus-visible:ring-2 focus-visible:ring-ring focus-visible:outline-none"
          :class="
            recording === i
              ? 'bg-background text-primary ring-1 ring-primary dark:bg-popover'
              : keys[i]
                ? 'bg-background text-foreground hover:bg-background/80 dark:bg-popover dark:hover:bg-popover/80'
                : keys.length
                  ? 'bg-transparent text-muted-foreground/70 hover:bg-background/80 hover:text-foreground dark:hover:bg-popover/70'
                  : 'bg-background/70 text-muted-foreground hover:bg-background hover:text-foreground dark:bg-popover/60 dark:hover:bg-popover'
          "
          :aria-label="
            t('gallery.input.record', {
              action: label,
              key: keys[i] ? keyLabels(keys[i]).join('+') : t('gallery.input.add'),
            })
          "
          :aria-pressed="recording === i"
          @click="start($event, i)"
          @blur="cancel"
          @keydown="record"
        >
          <span v-if="recording === i">{{ t('gallery.input.press') }}</span>
          <span v-else-if="keys[i]">{{ keyLabels(keys[i]).join(' + ') }}</span>
          <Plus v-else-if="keys.length" class="size-3.5" />
          <span v-else>{{ t('gallery.input.unset') }}</span>
        </button>
      </div>
    </div>
    <p v-if="error" role="alert" class="mt-1 text-xs text-destructive">{{ error }}</p>
  </div>
</template>
