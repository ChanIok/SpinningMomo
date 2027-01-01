<script setup lang="ts">
import { computed, ref, watch } from 'vue'
import { useSettingsStore } from '../store'
import { useAppearanceActions } from '../composables/useAppearanceActions'
import { useTheme } from '../composables/useTheme'
import { storeToRefs } from 'pinia'
import { Button } from '@/components/ui/button'
import { Slider } from '@/components/ui/slider'
import { Switch } from '@/components/ui/switch'
import {
  Item,
  ItemContent,
  ItemTitle,
  ItemDescription,
  ItemActions,
  ItemGroup,
} from '@/components/ui/item'
import {
  Select,
  SelectContent,
  SelectItem,
  SelectTrigger,
  SelectValue,
} from '@/components/ui/select'
import { Popover, PopoverContent, PopoverTrigger } from '@/components/ui/popover'
import { Textarea } from '@/components/ui/textarea'
import ColorPicker from '@/components/ui/color-picker/ColorPicker.vue'
import { ChevronDown, RotateCcw } from '@lucide/vue'
import ResetSettingsDialog from './ResetSettingsDialog.vue'
import OverlayPaletteEditor from './OverlayPaletteEditor.vue'
import { useI18n } from '@/composables/useI18n'
import type { WebThemeMode } from '../types'
import type { OverlayPalette, OverlayPalettePreset } from '../overlayPalette'
import { getOverlayPaletteFromBackground } from '../overlayPalette'
import { resolveBackgroundImageUrl } from '../backgroundPath'
import { applyPrimaryColorToDocument } from '../appearance'
import {
  SURFACE_OPACITY_RANGE,
  BACKGROUND_BLUR_RANGE,
  BACKGROUND_OPACITY_RANGE,
  OVERLAY_OPACITY_RANGE,
} from '../constants'

const store = useSettingsStore()
const { appSettings, error, isInitialized } = storeToRefs(store)
const { setTheme } = useTheme()
const {
  resetWebAppearanceSettings,
  updateBackgroundOpacity,
  updateBackgroundBlur,
  updateOverlayOpacity,
  updatePrimaryColor,
  updateOverlayPalette,
  applyOverlayPalettePreset,
  updateWebViewTransparentBackground,
  updateCustomCss,
  updateMenuBlur,
  updateEnableRoundedCorners,
  updateEnableAnimations,
  updateSurfaceOpacity,
  handleBackgroundImageSelect,
  handleBackgroundImageRemove,
  applyWallpaperAnalysis,
} = useAppearanceActions()
const { clearError } = store
const { t } = useI18n()

const themeOptions = [
  { value: 'light', label: t('settings.appearance.theme.light') },
  { value: 'dark', label: t('settings.appearance.theme.dark') },
]

const webThemeSelectValue = computed(() => {
  const m = appSettings.value.ui.webTheme.mode
  return m === 'dark' ? 'dark' : 'light'
})
const customCssDraft = ref('')
const primaryColorDraft = ref(appSettings.value.ui.background.primaryColor)
const primaryColorPopoverOpen = ref(false)

watch(
  () => appSettings.value.ui.webTheme.customCss,
  (v) => {
    customCssDraft.value = v ?? ''
  },
  { immediate: true }
)

watch(
  () => appSettings.value.ui.background.primaryColor,
  (value) => {
    primaryColorDraft.value = value
  },
  { immediate: true }
)

const overlayPalette = computed<OverlayPalette>(() =>
  getOverlayPaletteFromBackground(appSettings.value.ui.background)
)
const canSampleOverlayPaletteFromWallpaper = computed(() => {
  return Boolean(resolveBackgroundImageUrl(appSettings.value.ui.background))
})

const handleSurfaceOpacityChange = async (val: number[] | undefined) => {
  if (!val || val.length === 0) return
  try {
    await updateSurfaceOpacity(val[0]!)
  } catch (error) {
    console.error('[settings] Failed to update surface opacity:', error)
  }
}

const handleBackgroundOpacityChange = async (val: number[] | undefined) => {
  if (!val || val.length === 0) return
  try {
    await updateBackgroundOpacity(val[0]!)
  } catch (error) {
    console.error('[settings] Failed to update background opacity:', error)
  }
}

const handleBackgroundBlurAmountChange = async (val: number[] | undefined) => {
  if (!val || val.length === 0) return
  try {
    await updateBackgroundBlur(val[0]!)
  } catch (error) {
    console.error('[settings] Failed to update background blur amount:', error)
  }
}

const handleOverlayOpacityChange = async (val: number[] | undefined) => {
  if (!val || val.length === 0) return
  try {
    await updateOverlayOpacity(val[0]!)
  } catch (error) {
    console.error('[settings] Failed to update overlay opacity:', error)
  }
}

const handleOverlayPaletteChange = async (palette: OverlayPalette) => {
  try {
    await updateOverlayPalette(palette)
  } catch (error) {
    console.error('[settings] Failed to update overlay palette:', error)
  }
}

const handleOverlayPresetApply = async (preset: OverlayPalettePreset) => {
  try {
    await applyOverlayPalettePreset(preset)
  } catch (error) {
    console.error('[settings] Failed to apply overlay palette preset:', error)
  }
}

const handleOverlaySampleFromWallpaper = async () => {
  const imageFileName = appSettings.value.ui.background.imageFileName
  if (!imageFileName) return

  try {
    await applyWallpaperAnalysis(imageFileName)
  } catch (error) {
    console.error('[settings] Failed to sample overlay palette from wallpaper:', error)
  }
}

const handleThemeChange = async (themeMode: string) => {
  try {
    await setTheme(themeMode as WebThemeMode)
  } catch (error) {
    console.error('[settings] Failed to update theme:', error)
  }
}

const handleCustomCssBlur = async () => {
  const next = customCssDraft.value
  if (next === (appSettings.value.ui.webTheme.customCss ?? '')) return
  try {
    await updateCustomCss(next)
  } catch (error) {
    console.error('[settings] Failed to update custom CSS:', error)
  }
}

const handlePrimaryColorPreview = (primaryColor: string) => {
  primaryColorDraft.value = primaryColor
  applyPrimaryColorToDocument(primaryColor, appSettings.value.ui.webTheme.mode)
}

const handlePrimaryColorCommit = async (primaryColor: string) => {
  if (primaryColor === appSettings.value.ui.background.primaryColor) return

  try {
    await updatePrimaryColor(primaryColor)
  } catch (error) {
    const persistedColor = appSettings.value.ui.background.primaryColor
    primaryColorDraft.value = persistedColor
    applyPrimaryColorToDocument(persistedColor, appSettings.value.ui.webTheme.mode)
    console.error('[settings] Failed to update primary color:', error)
  }
}

const handlePrimaryColorPopoverOpenChange = (open: boolean) => {
  primaryColorPopoverOpen.value = open
  if (!open) {
    void handlePrimaryColorCommit(primaryColorDraft.value)
  }
}

const handleWebViewTransparentBackgroundChange = async (enabled: boolean) => {
  try {
    await updateWebViewTransparentBackground(enabled)
  } catch (error) {
    console.error('[settings] Failed to update WebView transparent background setting:', error)
  }
}

const handleMenuBlurChange = async (enabled: boolean) => {
  try {
    await updateMenuBlur(enabled)
  } catch (error) {
    console.error('[settings] Failed to update menu blur setting:', error)
  }
}

const handleEnableRoundedCornersChange = async (enabled: boolean) => {
  try {
    await updateEnableRoundedCorners(enabled)
  } catch (error) {
    console.error('[settings] Failed to update enable rounded corners setting:', error)
  }
}

const handleEnableAnimationsChange = async (enabled: boolean) => {
  try {
    await updateEnableAnimations(enabled)
  } catch (error) {
    console.error('[settings] Failed to update interface animations setting:', error)
  }
}

const handleResetSettings = async () => {
  await resetWebAppearanceSettings()
}

const handleClearError = () => {
  clearError()
}
</script>

<template>
  <div v-if="!isInitialized" class="flex items-center justify-center p-6">
    <div class="text-center">
      <div
        class="mx-auto h-8 w-8 animate-spin rounded-full border-4 border-muted border-t-primary"
      ></div>
      <p class="mt-2 text-sm text-muted-foreground">{{ t('settings.webAppearance.loading') }}</p>
    </div>
  </div>

  <div v-else-if="error" class="flex items-center justify-center p-6">
    <div class="text-center">
      <p class="text-sm text-muted-foreground">{{ t('settings.webAppearance.error.title') }}</p>
      <p class="mt-1 text-sm text-red-500">{{ error }}</p>
      <Button variant="outline" size="sm" @click="handleClearError" class="mt-2">
        {{ t('settings.webAppearance.error.retry') }}
      </Button>
    </div>
  </div>

  <div v-else class="w-full">
    <div class="space-y-8">
      <div class="space-y-4">
        <div>
          <h3 class="text-lg font-semibold text-foreground">
            {{ t('settings.appearance.quickSetup.title') }}
          </h3>
          <p class="mt-1 text-sm text-muted-foreground">
            {{ t('settings.appearance.quickSetup.description') }}
          </p>
        </div>

        <ItemGroup>
          <Item variant="surface" size="sm">
            <ItemContent>
              <ItemTitle>
                {{ t('settings.appearance.background.image.label') }}
              </ItemTitle>
              <ItemDescription>
                {{ t('settings.appearance.background.image.autoThemeDescription') }}
              </ItemDescription>
            </ItemContent>
            <ItemActions>
              <Button size="sm" @click="handleBackgroundImageSelect">
                {{ t('settings.appearance.background.image.selectButton') }}
              </Button>
              <Button
                variant="outline"
                size="sm"
                @click="handleBackgroundImageRemove"
                :disabled="appSettings.ui?.background?.type === 'none'"
              >
                {{ t('settings.appearance.background.image.removeButton') }}
              </Button>
            </ItemActions>
          </Item>

          <Item variant="surface" size="sm">
            <ItemContent>
              <ItemTitle>
                {{ t('settings.appearance.theme.primaryColor.label') }}
              </ItemTitle>
              <ItemDescription>
                {{ t('settings.appearance.theme.primaryColor.description') }}
              </ItemDescription>
            </ItemContent>
            <ItemActions>
              <Popover
                :open="primaryColorPopoverOpen"
                @update:open="handlePrimaryColorPopoverOpenChange"
              >
                <PopoverTrigger as-child>
                  <Button
                    variant="field"
                    size="sm"
                    class="h-9 w-52 justify-start gap-2.5 px-2.5 font-mono text-xs has-[>svg]:px-2.5 data-[state=open]:[&_svg]:rotate-180 data-[state=open]:[&_svg]:opacity-100"
                  >
                    <div
                      class="h-5 w-10 shrink-0 rounded-sm ring-1 ring-black/10 ring-inset dark:ring-white/15"
                      :style="{ backgroundColor: primaryColorDraft }"
                    />
                    <span class="text-foreground">
                      {{ primaryColorDraft }}
                    </span>
                    <ChevronDown
                      class="ml-auto size-4 text-muted-foreground opacity-50 transition-transform duration-200"
                    />
                  </Button>
                </PopoverTrigger>
                <PopoverContent align="end" class="w-auto p-3">
                  <ColorPicker
                    :model-value="primaryColorDraft"
                    @update:model-value="handlePrimaryColorPreview"
                    @commit="handlePrimaryColorCommit"
                  />
                </PopoverContent>
              </Popover>
            </ItemActions>
          </Item>

          <Item variant="surface" size="sm">
            <ItemContent>
              <ItemTitle>
                {{ t('settings.appearance.background.overlayPalette.label') }}
              </ItemTitle>
              <ItemDescription>
                {{ t('settings.appearance.background.overlayPalette.description') }}
              </ItemDescription>
            </ItemContent>
            <ItemActions>
              <OverlayPaletteEditor
                :model-value="overlayPalette"
                :show-wallpaper-sampler="canSampleOverlayPaletteFromWallpaper"
                @update:model-value="handleOverlayPaletteChange"
                @apply-preset="handleOverlayPresetApply"
                @sample-from-wallpaper="handleOverlaySampleFromWallpaper"
              />
            </ItemActions>
          </Item>
        </ItemGroup>
      </div>

      <div class="space-y-4">
        <div>
          <h3 class="text-lg font-semibold text-foreground">
            {{ t('settings.appearance.background.title') }}
          </h3>
          <p class="mt-1 text-sm text-muted-foreground">
            {{ t('settings.appearance.background.description') }}
          </p>
        </div>

        <ItemGroup>
          <Item variant="surface" size="sm">
            <ItemContent>
              <ItemTitle>
                {{ t('settings.appearance.background.backgroundOpacity.label') }}
              </ItemTitle>
              <ItemDescription>
                {{ t('settings.appearance.background.backgroundOpacity.description') }}
              </ItemDescription>
            </ItemContent>
            <ItemActions>
              <div class="flex items-center gap-2">
                <Slider
                  :model-value="[appSettings.ui.background.backgroundOpacity]"
                  @update:model-value="handleBackgroundOpacityChange"
                  :min="BACKGROUND_OPACITY_RANGE.MIN"
                  :max="BACKGROUND_OPACITY_RANGE.MAX"
                  :step="BACKGROUND_OPACITY_RANGE.STEP"
                  class="w-36"
                />
                <span class="w-12 text-sm text-muted-foreground">
                  {{ (appSettings.ui.background.backgroundOpacity * 100).toFixed(0) }}%
                </span>
              </div>
            </ItemActions>
          </Item>

          <Item variant="surface" size="sm">
            <ItemContent>
              <ItemTitle>
                {{ t('settings.appearance.background.backgroundBlurAmount.label') }}
              </ItemTitle>
              <ItemDescription>
                {{ t('settings.appearance.background.backgroundBlurAmount.description') }}
              </ItemDescription>
            </ItemContent>
            <ItemActions>
              <div class="flex items-center gap-2">
                <Slider
                  :model-value="[appSettings.ui.background.backgroundBlurAmount]"
                  @update:model-value="handleBackgroundBlurAmountChange"
                  :min="BACKGROUND_BLUR_RANGE.MIN"
                  :max="BACKGROUND_BLUR_RANGE.MAX"
                  :step="BACKGROUND_BLUR_RANGE.STEP"
                  class="w-36"
                />
                <span class="w-12 text-sm text-muted-foreground">
                  {{ appSettings.ui.background.backgroundBlurAmount }}px
                </span>
              </div>
            </ItemActions>
          </Item>

          <Item variant="surface" size="sm">
            <ItemContent>
              <ItemTitle>
                {{ t('settings.appearance.background.overlayOpacity.label') }}
              </ItemTitle>
              <ItemDescription>
                {{ t('settings.appearance.background.overlayOpacity.description') }}
              </ItemDescription>
            </ItemContent>
            <ItemActions>
              <div class="flex items-center gap-2">
                <Slider
                  :model-value="[appSettings.ui.background.overlayOpacity]"
                  @update:model-value="handleOverlayOpacityChange"
                  :min="OVERLAY_OPACITY_RANGE.MIN"
                  :max="OVERLAY_OPACITY_RANGE.MAX"
                  :step="OVERLAY_OPACITY_RANGE.STEP"
                  class="w-36"
                />
                <span class="w-12 text-sm text-muted-foreground">
                  {{ (appSettings.ui.background.overlayOpacity * 100).toFixed(0) }}%
                </span>
              </div>
            </ItemActions>
          </Item>

          <Item variant="surface" size="sm">
            <ItemContent>
              <ItemTitle>
                {{ t('settings.appearance.background.surfaceOpacity.label') }}
              </ItemTitle>
              <ItemDescription>
                {{ t('settings.appearance.background.surfaceOpacity.description') }}
              </ItemDescription>
            </ItemContent>
            <ItemActions>
              <div class="flex items-center gap-2">
                <Slider
                  :model-value="[appSettings.ui.background.surfaceOpacity]"
                  @update:model-value="handleSurfaceOpacityChange"
                  :min="SURFACE_OPACITY_RANGE.MIN"
                  :max="SURFACE_OPACITY_RANGE.MAX"
                  :step="SURFACE_OPACITY_RANGE.STEP"
                  class="w-36"
                />
                <span class="w-12 text-sm text-muted-foreground">
                  {{ (appSettings.ui.background.surfaceOpacity * 100).toFixed(0) }}%
                </span>
              </div>
            </ItemActions>
          </Item>
        </ItemGroup>
      </div>

      <div class="space-y-4">
        <div>
          <h3 class="text-lg font-semibold text-foreground">
            {{ t('settings.appearance.theme.title') }}
          </h3>
          <p class="mt-1 text-sm text-muted-foreground">
            {{ t('settings.appearance.theme.description') }}
          </p>
        </div>

        <Item variant="surface" size="sm">
          <ItemContent>
            <ItemTitle>
              {{ t('settings.appearance.theme.mode.label') }}
            </ItemTitle>
            <ItemDescription>
              {{ t('settings.appearance.theme.mode.description') }}
            </ItemDescription>
          </ItemContent>
          <ItemActions>
            <Select
              :model-value="webThemeSelectValue"
              @update:model-value="(v) => handleThemeChange(v as string)"
            >
              <SelectTrigger class="w-32">
                <SelectValue />
              </SelectTrigger>
              <SelectContent>
                <SelectItem
                  v-for="option in themeOptions"
                  :key="option.value"
                  :value="option.value"
                >
                  {{ option.label }}
                </SelectItem>
              </SelectContent>
            </Select>
          </ItemActions>
        </Item>

        <Item variant="surface" size="sm">
          <ItemContent>
            <ItemTitle>
              {{ t('settings.appearance.theme.menuBlur.label') }}
            </ItemTitle>
            <ItemDescription>
              {{ t('settings.appearance.theme.menuBlur.description') }}
            </ItemDescription>
          </ItemContent>
          <ItemActions>
            <Switch
              :model-value="appSettings.ui.webTheme.menuBlur !== false"
              @update:model-value="(value) => handleMenuBlurChange(Boolean(value))"
            />
          </ItemActions>
        </Item>

        <Item variant="surface" size="sm">
          <ItemContent>
            <ItemTitle>
              {{ t('settings.appearance.theme.enableRoundedCorners.label') }}
            </ItemTitle>
            <ItemDescription>
              {{ t('settings.appearance.theme.enableRoundedCorners.description') }}
            </ItemDescription>
          </ItemContent>
          <ItemActions>
            <Switch
              :model-value="appSettings.ui.webTheme.enableRoundedCorners !== false"
              @update:model-value="(value) => handleEnableRoundedCornersChange(Boolean(value))"
            />
          </ItemActions>
        </Item>

        <Item variant="surface" size="sm">
          <ItemContent>
            <ItemTitle>
              {{ t('settings.appearance.theme.enableAnimations.label') }}
            </ItemTitle>
            <ItemDescription>
              {{ t('settings.appearance.theme.enableAnimations.description') }}
            </ItemDescription>
          </ItemContent>
          <ItemActions>
            <Switch
              :model-value="appSettings.ui.webTheme.enableAnimations !== false"
              @update:model-value="(value) => handleEnableAnimationsChange(Boolean(value))"
            />
          </ItemActions>
        </Item>

        <Item variant="surface" size="sm">
          <ItemContent>
            <ItemTitle>
              {{ t('settings.appearance.webview.transparentBackground.label') }}
            </ItemTitle>
            <ItemDescription>
              {{ t('settings.appearance.webview.transparentBackground.description') }}
            </ItemDescription>
          </ItemContent>
          <ItemActions>
            <Switch
              :model-value="appSettings.ui.webviewWindow.enableTransparentBackground"
              @update:model-value="
                (value) => handleWebViewTransparentBackgroundChange(Boolean(value))
              "
            />
          </ItemActions>
        </Item>

        <Item variant="surface" size="sm" class="flex-col items-stretch gap-3 sm:flex-row">
          <ItemContent class="min-w-0 shrink-0 sm:max-w-xs">
            <ItemTitle>
              {{ t('settings.appearance.theme.customCss.label') }}
            </ItemTitle>
            <ItemDescription>
              {{ t('settings.appearance.theme.customCss.description') }}
            </ItemDescription>
          </ItemContent>
          <ItemActions class="w-full min-w-0 justify-stretch sm:justify-end">
            <Textarea
              v-model="customCssDraft"
              class="max-h-64 min-h-32 w-full resize-y font-mono text-xs"
              :placeholder="t('settings.appearance.theme.customCss.placeholder')"
              @blur="handleCustomCssBlur"
            />
          </ItemActions>
        </Item>
      </div>

      <!-- Bottom Reset Section -->
      <div class="mt-12 flex justify-center pb-4">
        <ResetSettingsDialog
          :title="t('settings.webAppearance.reset.title')"
          :description="t('settings.webAppearance.reset.description')"
          @reset="handleResetSettings"
        >
          <template #trigger>
            <Button
              variant="ghost"
              size="sm"
              class="gap-1.5 text-xs text-muted-foreground/60 transition-colors hover:bg-destructive/10 hover:text-destructive"
            >
              <RotateCcw class="h-3.5 w-3.5" />
              {{ t('settings.webAppearance.reset.title') }}
            </Button>
          </template>
        </ResetSettingsDialog>
      </div>
    </div>
  </div>
</template>
