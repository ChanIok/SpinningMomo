<script setup lang="ts">
import type { HTMLAttributes } from 'vue'
import { ref, watch, computed } from 'vue'
import { Check, ChevronDown } from '@lucide/vue'
import { Button } from '@/components/ui/button'
import { Input } from '@/components/ui/input'
import { Popover, PopoverContent, PopoverTrigger } from '@/components/ui/popover'
import { ToggleGroup, ToggleGroupItem } from '@/components/ui/toggle-group'
import { cn } from '@/lib/utils'
import { useI18n } from '@/composables/useI18n'
import type { OverlayColorMode, OverlayPalette, OverlayPalettePreset } from '../overlayPalette'
import {
  buildOverlayGradient,
  getActiveOverlayColors,
  normalizeHexColor,
  OVERLAY_PALETTE_PRESETS,
} from '../overlayPalette'
import ColorPicker from '@/components/ui/color-picker/ColorPicker.vue'

const props = defineProps<{
  modelValue: OverlayPalette
  showWallpaperSampler?: boolean
  class?: HTMLAttributes['class']
}>()

const emits = defineEmits<{
  (e: 'update:modelValue', value: OverlayPalette): void
  (e: 'apply-preset', preset: OverlayPalettePreset): void
  (e: 'sample-from-wallpaper'): void
}>()

const { t } = useI18n()

const localPalette = ref<OverlayPalette>({
  mode: props.modelValue.mode,
  colors: [...props.modelValue.colors] as OverlayPalette['colors'],
})
const activeColorIndex = ref(0)
const activeHexInput = ref(localPalette.value.colors[0] ?? '#000000')

watch(
  () => props.modelValue,
  (value) => {
    localPalette.value = {
      mode: value.mode,
      colors: [...value.colors] as OverlayPalette['colors'],
    }
  },
  { deep: true }
)

watch(
  () => localPalette.value.mode,
  (mode) => {
    if (activeColorIndex.value >= mode) {
      activeColorIndex.value = mode - 1
    }
  }
)

const modeOptions: Array<{ value: OverlayColorMode; labelKey: string }> = [
  { value: 1, labelKey: 'settings.appearance.background.overlayPalette.mode.single' },
  { value: 2, labelKey: 'settings.appearance.background.overlayPalette.mode.double' },
  { value: 3, labelKey: 'settings.appearance.background.overlayPalette.mode.triple' },
  { value: 4, labelKey: 'settings.appearance.background.overlayPalette.mode.quad' },
]

const activeColors = computed(() => getActiveOverlayColors(localPalette.value))
const currentColor = computed(() => activeColors.value[activeColorIndex.value] ?? '#000000')
const modeLabel = computed(() => {
  const found = modeOptions.find((option) => option.value === localPalette.value.mode)
  return found ? t(found.labelKey) : ''
})

watch(
  currentColor,
  (value) => {
    activeHexInput.value = value
  },
  { immediate: true }
)

const triggerPreviewStyle = computed(() => ({
  backgroundImage: buildOverlayGradient(localPalette.value),
}))

const setPalette = (nextPalette: OverlayPalette, emitUpdate = true) => {
  localPalette.value = {
    mode: nextPalette.mode,
    colors: [...nextPalette.colors] as OverlayPalette['colors'],
  }
  if (emitUpdate) {
    emits('update:modelValue', localPalette.value)
  }
}

const updateMode = (mode: OverlayColorMode) => {
  setPalette({
    mode,
    colors: [...localPalette.value.colors] as OverlayPalette['colors'],
  })
}

const updateColor = (index: number, color: string, emitUpdate = true) => {
  const normalizedColor = normalizeHexColor(color, currentColor.value)
  const nextColors = [...localPalette.value.colors] as OverlayPalette['colors']
  nextColors[index] = normalizedColor
  setPalette(
    {
      mode: localPalette.value.mode,
      colors: nextColors,
    },
    emitUpdate
  )
}

const handleModeChange = (value: unknown) => {
  if (value === null || value === undefined || Array.isArray(value)) return
  if (typeof value !== 'string' && typeof value !== 'number' && typeof value !== 'bigint') return

  const mode = Number(value) as OverlayColorMode
  if (mode < 1 || mode > 4) return
  updateMode(mode)
}

const handleHexCommit = () => {
  const normalized = normalizeHexColor(activeHexInput.value, currentColor.value)
  activeHexInput.value = normalized
  updateColor(activeColorIndex.value, normalized)
}

const applyPreset = (preset: OverlayPalettePreset) => {
  activeColorIndex.value = 0
  setPalette(
    {
      mode: preset.mode,
      colors: [...preset.colors] as OverlayPalette['colors'],
    },
    false
  )
  emits('apply-preset', preset)
}

const isPresetActive = (preset: OverlayPalette): boolean => {
  if (preset.mode !== localPalette.value.mode) return false
  return preset.colors.every((color, index) => color === localPalette.value.colors[index])
}

const getPreviewStyle = (palette: OverlayPalette) => ({
  backgroundImage: buildOverlayGradient(palette),
})

const handleSampleFromWallpaper = () => {
  emits('sample-from-wallpaper')
}
</script>

<template>
  <Popover>
    <PopoverTrigger as-child>
      <Button
        variant="field"
        size="sm"
        :class="
          cn(
            'h-9 w-52 justify-start gap-2.5 px-2.5 has-[>svg]:px-2.5 data-[state=open]:[&_svg]:rotate-180 data-[state=open]:[&_svg]:opacity-100',
            props.class
          )
        "
      >
        <div
          class="h-5 w-10 shrink-0 rounded-sm ring-1 ring-black/10 ring-inset dark:ring-white/15"
          :style="triggerPreviewStyle"
        />
        <span class="text-xs text-foreground">{{ modeLabel }}</span>
        <ChevronDown
          class="ml-auto size-4 text-muted-foreground opacity-50 transition-transform duration-200"
        />
      </Button>
    </PopoverTrigger>

    <PopoverContent align="end" class="w-[21rem] space-y-4">
      <div class="space-y-2">
        <div class="flex items-center justify-between gap-2">
          <p class="text-xs font-medium text-foreground">
            {{ t('settings.appearance.background.overlayPalette.mode.title') }}
          </p>
          <Button
            v-if="props.showWallpaperSampler"
            type="button"
            variant="outline"
            size="sm"
            class="h-7 px-2 text-xs"
            @click="handleSampleFromWallpaper"
          >
            {{ t('settings.appearance.background.overlayPalette.sampleFromWallpaper') }}
          </Button>
        </div>
        <ToggleGroup
          type="single"
          size="sm"
          class="w-full gap-1 rounded-md bg-field p-1"
          :model-value="String(localPalette.mode)"
          @update:model-value="(value) => handleModeChange(value)"
        >
          <ToggleGroupItem
            v-for="option in modeOptions"
            :key="option.value"
            :value="String(option.value)"
            class="h-7 flex-1 rounded-sm px-2 text-xs text-muted-foreground transition-colors first:rounded-sm last:rounded-sm hover:bg-transparent hover:text-foreground data-[state=on]:bg-background data-[state=on]:text-foreground data-[state=on]:shadow-xs dark:data-[state=on]:bg-white/14"
          >
            {{ t(option.labelKey) }}
          </ToggleGroupItem>
        </ToggleGroup>
      </div>

      <div class="space-y-2">
        <div
          class="h-16 rounded-md ring-1 ring-black/10 ring-inset dark:ring-white/15"
          :style="{ backgroundImage: buildOverlayGradient(localPalette) }"
        />

        <div class="flex items-center gap-2">
          <button
            v-for="(color, index) in activeColors"
            :key="`${index}-${color}`"
            type="button"
            :class="
              cn(
                'relative h-7 w-7 rounded-full transition-all',
                activeColorIndex === index
                  ? 'ring-2 ring-primary/70 ring-offset-1'
                  : 'ring-1 ring-black/12 ring-inset dark:ring-white/18'
              )
            "
            :style="{ backgroundColor: color }"
            @click="activeColorIndex = index"
          />

          <!-- Custom Color Picker Popover Triggered by the main color block -->
          <Popover>
            <PopoverTrigger as-child>
              <button
                type="button"
                class="relative h-9 w-11 shrink-0 cursor-pointer overflow-hidden rounded-md ring-1 ring-black/12 ring-inset focus:ring-2 focus:ring-primary/50 focus:outline-none dark:ring-white/18"
              >
                <div class="h-full w-full" :style="{ backgroundColor: currentColor }" />
              </button>
            </PopoverTrigger>
            <PopoverContent align="center" :sideOffset="8" class="w-auto min-w-[16rem] p-3">
              <ColorPicker
                :model-value="currentColor"
                :show-hex-input="false"
                @update:model-value="(color) => updateColor(activeColorIndex, color, false)"
                @commit="(color) => updateColor(activeColorIndex, color)"
              />
            </PopoverContent>
          </Popover>

          <Input
            v-model="activeHexInput"
            class="font-mono uppercase"
            placeholder="#000000"
            @keydown.enter.prevent="handleHexCommit"
            @blur="handleHexCommit"
          />
        </div>
      </div>

      <div class="space-y-2">
        <p class="text-xs font-medium text-foreground">
          {{ t('settings.appearance.background.overlayPalette.presets.title') }}
        </p>
        <div class="grid grid-cols-4 gap-2">
          <button
            v-for="preset in OVERLAY_PALETTE_PRESETS"
            :key="preset.id"
            type="button"
            :class="
              cn(
                'group relative h-8 overflow-hidden rounded-md border border-border/70 transition-colors',
                'hover:border-primary/50',
                isPresetActive(preset) && 'border-primary'
              )
            "
            :style="getPreviewStyle(preset)"
            @click="applyPreset(preset)"
          >
            <span
              class="absolute top-1 left-1 rounded bg-black/35 px-1 py-0.5 text-[10px] leading-none text-white"
            >
              {{ preset.mode }}C
            </span>
            <Check
              v-if="isPresetActive(preset)"
              class="absolute right-1 bottom-1 h-3.5 w-3.5 text-white drop-shadow-[0_1px_1px_rgba(0,0,0,0.45)]"
            />
          </button>
        </div>
      </div>
    </PopoverContent>
  </Popover>
</template>
