<script setup lang="ts">
import { computed } from 'vue'
import { Check } from '@lucide/vue'
import { Switch } from '@/components/ui/switch'
import { Select, SelectContent, SelectItem, SelectTrigger, SelectValue } from '@/components/ui/select'
import { useI18n } from '@/composables/useI18n'
import { useSettingsStore } from '../store'
import { DEFAULT_APP_SETTINGS, type AppSettings } from '../types'

type Guides = AppSettings['features']['compositionGuides']
const store = useSettingsStore()
const { t } = useI18n()
const guides = computed(() => store.appSettings.features.compositionGuides)
const cards = [
  { key: 'thirds', path: 'M24 0V48 M48 0V48 M0 16H72 M0 32H72' },
  { key: 'center', path: 'M36 0V48 M0 24H72' },
  { key: 'diagonals', path: 'M0 0L72 48 M72 0L0 48' },
  { key: 'goldenRatio', path: 'M27.5 0V48 M44.5 0V48 M0 18.3H72 M0 29.7H72' },
  { key: 'goldenSpiral', path: 'M1 3A44 44 0 0 0 45 47A26 26 0 0 0 71 21A17 17 0 0 0 54 4A10 10 0 0 0 44 14A6 6 0 0 0 50 20A4 4 0 0 0 54 16A2 2 0 0 0 52 14' },
] as const
const directions = ['topLeft', 'topRight', 'bottomLeft', 'bottomRight'] as const
const ratios = ['none', '1:1', '3:4', '4:5', '9:16', '4:3', '3:2', '16:9', '21:9', '2.35:1'] as const

const update = (patch: Partial<Guides>) =>
  store.updateSettings({
    features: {
      ...store.appSettings.features,
      compositionGuides: { ...guides.value, ...patch },
    },
  })
</script>

<template>
  <section class="space-y-4">
    <div class="flex items-center justify-between gap-4">
      <div>
        <h3 class="text-lg font-semibold">{{ t('settings.guides.title') }}</h3>
        <p class="mt-1 text-sm text-muted-foreground">{{ t('settings.guides.description') }}</p>
      </div>
      <Switch
        :aria-label="t('settings.guides.title')"
        :model-value="guides.enabled"
        @update:model-value="(enabled) => update({ enabled })"
      />
    </div>
    <div class="grid grid-cols-2 gap-2 sm:grid-cols-3 lg:grid-cols-5">
      <button
        v-for="card in cards"
        :key="card.key"
        type="button"
        class="relative flex flex-col items-center gap-2 rounded-lg border px-2 py-4 text-sm transition-colors hover:bg-accent aria-pressed:border-primary aria-pressed:bg-primary/5 aria-pressed:text-primary"
        :aria-pressed="guides[card.key]"
        @click="update({ [card.key]: !guides[card.key] })"
      >
        <Check v-if="guides[card.key]" class="absolute right-2 top-2 size-3.5" />
        <svg viewBox="0 0 72 48" class="h-10 rounded border border-current" fill="none" aria-hidden="true">
          <path :d="card.path" stroke="currentColor" stroke-width="1.5" />
        </svg>
        {{ t('settings.guides.' + card.key) }}
      </button>
    </div>
    <div v-if="guides.goldenSpiral" class="flex items-center justify-between gap-3 text-sm">
      {{ t('settings.guides.direction') }}
      <Select
        :model-value="guides.spiralDirection"
        @update:model-value="(v) => update({ spiralDirection: v as Guides['spiralDirection'] })"
      >
        <SelectTrigger class="w-36" :aria-label="t('settings.guides.direction')"><SelectValue /></SelectTrigger>
        <SelectContent>
          <SelectItem v-for="dir in directions" :key="dir" :value="dir">
            {{ t('settings.guides.' + dir) }}
          </SelectItem>
        </SelectContent>
      </Select>
    </div>
    <div class="flex items-center justify-between gap-3 text-sm">
      {{ t('settings.guides.frame') }}
      <Select
        :model-value="guides.frameRatio"
        @update:model-value="(v) => update({ frameRatio: v as Guides['frameRatio'] })"
      >
        <SelectTrigger class="w-36" :aria-label="t('settings.guides.frame')"><SelectValue /></SelectTrigger>
        <SelectContent>
          <SelectItem v-for="ratio in ratios" :key="ratio" :value="ratio">
            {{ ratio === 'none' ? t('settings.guides.none') : ratio }}
          </SelectItem>
        </SelectContent>
      </Select>
    </div>
    <div class="flex items-start justify-between gap-4 text-xs text-muted-foreground">
      <p>{{ t('settings.guides.output') }}</p>
      <button
        type="button"
        class="shrink-0 hover:text-foreground hover:underline"
        @click="update(DEFAULT_APP_SETTINGS.features.compositionGuides)"
      >
        {{ t('settings.guides.reset') }}
      </button>
    </div>
  </section>
</template>
