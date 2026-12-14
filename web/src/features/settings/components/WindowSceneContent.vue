<script setup lang="ts">
import { computed, onMounted, ref, watch } from 'vue'
import { windowControlApi, type MonitorItem } from '../api'
import { useSettingsStore } from '../store'
import { useFunctionActions } from '../composables/useFunctionActions'
import { storeToRefs } from 'pinia'
import WindowTitleInput from '@/components/WindowTitleInput.vue'
import { Button } from '@/components/ui/button'
import { Input } from '@/components/ui/input'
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
import { useI18n } from '@/composables/useI18n'
import { RotateCcw } from '@lucide/vue'
import CompositionGuidesSettings from './CompositionGuidesSettings.vue'
import ResetSettingsDialog from './ResetSettingsDialog.vue'

const store = useSettingsStore()
const { appSettings, error, isInitialized } = storeToRefs(store)
const {
  updateWindowMonitor,
  updateWindowUseVirtualDisplayOverlay,
  updateWindowVirtualDisplay,
  updateWindowTitle,
  updateWindowCenterLockCursor,
  updateWindowLayeredCaptureWorkaround,
  updateWindowAlignSizeTo8,
  updateWindowUseResolutionShortEdge,
  updateWindowResetResolution,
  resetWindowSceneSettings,
} = useFunctionActions()
const { clearError } = store
const { t } = useI18n()

const FOLLOW_FLOATING_WINDOW = 'floating'
const monitors = ref<MonitorItem[]>([])
const monitorsLoaded = ref(false)
const monitorsLoading = ref(false)
const monitorsError = ref(false)
const selectedMonitor = computed(() => {
  const path = appSettings.value.window.monitorDevicePath
  if (!path) return FOLLOW_FLOATING_WINDOW
  return (
    monitors.value.find((monitor) => monitor.devicePath.toLowerCase() === path.toLowerCase())
      ?.devicePath || path
  )
})
const selectedMonitorMissing = computed(
  () =>
    monitorsLoaded.value &&
    !!appSettings.value.window.monitorDevicePath &&
    !monitors.value.some(
      (monitor) =>
        monitor.devicePath.toLowerCase() ===
        appSettings.value.window.monitorDevicePath.toLowerCase()
    )
)
const monitorLabel = (monitor: MonitorItem, index: number) => {
  const label = t('settings.function.windowControl.monitor.display', { number: index + 1 })
  return monitor.name ? `${label} · ${monitor.name}` : label
}
const selectedMonitorLabel = computed(() => {
  if (selectedMonitor.value === FOLLOW_FLOATING_WINDOW) {
    return t('settings.function.windowControl.monitor.floating')
  }
  const index = monitors.value.findIndex(
    (monitor) => monitor.devicePath.toLowerCase() === selectedMonitor.value.toLowerCase()
  )
  const monitor = monitors.value[index]
  if (monitor) return monitorLabel(monitor, index)
  return t(
    selectedMonitorMissing.value
      ? 'settings.function.windowControl.monitor.disconnected'
      : 'settings.function.windowControl.monitor.selected'
  )
})
const loadMonitors = async () => {
  if (monitorsLoading.value) return
  monitorsLoading.value = true
  monitorsError.value = false
  try {
    monitors.value = await windowControlApi.listMonitors()
    monitorsLoaded.value = true
  } catch (error) {
    monitorsLoaded.value = false
    monitorsError.value = true
    console.error('[settings] Failed to list monitors:', error)
  } finally {
    monitorsLoading.value = false
  }
}
onMounted(loadMonitors)

const handleMonitorChange = async (value: string) => {
  try {
    await updateWindowMonitor(value === FOLLOW_FLOATING_WINDOW ? '' : value)
  } catch (error) {
    console.error('[settings] Failed to update target monitor:', error)
  }
}

const selectedVirtualDisplay = computed(() => {
  const path = appSettings.value.window.virtualDisplayDevicePath
  if (!path) return ''
  return (
    monitors.value.find((monitor) => monitor.devicePath.toLowerCase() === path.toLowerCase())
      ?.devicePath || path
  )
})
const selectedVirtualDisplayMissing = computed(
  () =>
    monitorsLoaded.value &&
    !!appSettings.value.window.virtualDisplayDevicePath &&
    !monitors.value.some(
      (monitor) =>
        monitor.devicePath.toLowerCase() ===
        appSettings.value.window.virtualDisplayDevicePath.toLowerCase()
    )
)
const selectedVirtualDisplaySameAsTarget = computed(
  () =>
    !!appSettings.value.window.virtualDisplayDevicePath &&
    !!appSettings.value.window.monitorDevicePath &&
    appSettings.value.window.virtualDisplayDevicePath.toLowerCase() ===
      appSettings.value.window.monitorDevicePath.toLowerCase()
)
const selectedVirtualDisplayLabel = computed(() => {
  if (!selectedVirtualDisplay.value) {
    return t('settings.function.windowControl.virtualDisplay.placeholder')
  }
  const index = monitors.value.findIndex(
    (monitor) => monitor.devicePath.toLowerCase() === selectedVirtualDisplay.value.toLowerCase()
  )
  const monitor = monitors.value[index]
  if (monitor) return monitorLabel(monitor, index)
  return t(
    selectedVirtualDisplayMissing.value
      ? 'settings.function.windowControl.monitor.disconnected'
      : 'settings.function.windowControl.monitor.selected'
  )
})
const handleVirtualDisplayOverlayToggle = async (enabled: boolean) => {
  try {
    await updateWindowUseVirtualDisplayOverlay(enabled)
  } catch (error) {
    console.error('[settings] Failed to update virtual display overlay mode:', error)
  }
}
const handleVirtualDisplayChange = async (value: string) => {
  try {
    await updateWindowVirtualDisplay(value)
  } catch (error) {
    console.error('[settings] Failed to update virtual display:', error)
  }
}

type ResetResolutionMode = 'screen' | 'custom'

const inputTitle = ref(appSettings.value?.window?.targetTitle || '')
const isEditingTitle = ref(false)
const resetResolutionMode = ref<ResetResolutionMode>('screen')
const inputResetWidth = ref(appSettings.value?.window?.resetResolution?.width || 0)
const inputResetHeight = ref(appSettings.value?.window?.resetResolution?.height || 0)

watch(
  () => appSettings.value?.window?.targetTitle,
  (newTitle) => {
    if (!isEditingTitle.value) {
      inputTitle.value = newTitle || ''
    }
  },
  { immediate: true }
)

watch(
  () => appSettings.value?.window?.resetResolution,
  (newResetResolution) => {
    const width = newResetResolution?.width ?? 0
    const height = newResetResolution?.height ?? 0
    inputResetWidth.value = width
    inputResetHeight.value = height
    resetResolutionMode.value = width > 0 && height > 0 ? 'custom' : 'screen'
  },
  { immediate: true, deep: true }
)

const handleTitleChange = async () => {
  const nextTitle = inputTitle.value.trim() === '' ? '' : inputTitle.value

  try {
    await updateWindowTitle(nextTitle)
  } catch (error) {
    console.error('[settings] Failed to update window title:', error)
  }
}

const handleTitlePicked = async (title: string) => {
  inputTitle.value = title
  isEditingTitle.value = false

  try {
    await updateWindowTitle(title)
  } catch (error) {
    console.error('[settings] Failed to update window title:', error)
  }
}

const handleResetResolutionModeChange = async (value: string) => {
  const mode = value as ResetResolutionMode
  resetResolutionMode.value = mode

  try {
    if (mode === 'screen') {
      inputResetWidth.value = 0
      inputResetHeight.value = 0
      await updateWindowResetResolution(0, 0)
      return
    }

    const width = inputResetWidth.value > 0 ? inputResetWidth.value : 1920
    const height = inputResetHeight.value > 0 ? inputResetHeight.value : 1080
    inputResetWidth.value = width
    inputResetHeight.value = height
    await updateWindowResetResolution(width, height)
  } catch (error) {
    console.error('[settings] Failed to update reset resolution mode:', error)
  }
}

const handleResetResolutionChange = async () => {
  const width = Number(inputResetWidth.value)
  const height = Number(inputResetHeight.value)
  if (!Number.isFinite(width) || !Number.isFinite(height) || width <= 0 || height <= 0) {
    return
  }

  try {
    await updateWindowResetResolution(Math.trunc(width), Math.trunc(height))
  } catch (error) {
    console.error('[settings] Failed to update reset resolution:', error)
  }
}

const handleResetSettings = async () => {
  await resetWindowSceneSettings()
  inputTitle.value = appSettings.value?.window?.targetTitle || ''
}
</script>

<template>
  <div v-if="!isInitialized" class="flex items-center justify-center p-6">
    <div class="text-center">
      <div
        class="mx-auto h-8 w-8 animate-spin rounded-full border-4 border-muted border-t-primary"
      ></div>
      <p class="mt-2 text-sm text-muted-foreground">{{ t('settings.windowScene.loading') }}</p>
    </div>
  </div>

  <div v-else-if="error" class="flex items-center justify-center p-6">
    <div class="text-center">
      <p class="text-sm text-muted-foreground">{{ t('settings.windowScene.error.title') }}</p>
      <p class="mt-1 text-sm text-red-500">{{ error }}</p>
      <Button variant="outline" size="sm" @click="clearError" class="mt-2">
        {{ t('settings.windowScene.error.retry') }}
      </Button>
    </div>
  </div>

  <div v-else class="w-full">
    <div class="space-y-8">
      <!-- 目标与显示 -->
      <div class="space-y-4">
        <div>
          <h3 class="text-lg font-semibold text-foreground">
            {{ t('settings.windowScene.sections.target.title') }}
          </h3>
          <p class="mt-1 text-sm text-muted-foreground">
            {{ t('settings.windowScene.sections.target.description') }}
          </p>
        </div>

        <ItemGroup>
          <Item variant="surface" size="sm">
            <ItemContent>
              <ItemTitle>
                {{ t('settings.function.windowControl.windowTitle.label') }}
              </ItemTitle>
              <ItemDescription>
                {{ t('settings.function.windowControl.windowTitle.description') }}
              </ItemDescription>
            </ItemContent>
            <ItemActions>
              <WindowTitleInput
                v-model="inputTitle"
                @focus="isEditingTitle = true"
                @keydown.enter="handleTitleChange"
                @blur="
                  () => {
                    isEditingTitle = false
                    handleTitleChange()
                  }
                "
                @select="handleTitlePicked"
                :placeholder="t('settings.function.windowControl.windowTitle.placeholder')"
                class="w-64"
              />
            </ItemActions>
          </Item>

          <Item variant="surface" size="sm">
            <ItemContent>
              <ItemTitle>{{ t('settings.function.windowControl.monitor.label') }}</ItemTitle>
              <ItemDescription>
                {{ t('settings.function.windowControl.monitor.description') }}
              </ItemDescription>
              <p v-if="monitorsError" class="text-sm text-destructive" role="alert">
                {{ t('settings.function.windowControl.monitor.loadFailed') }}
              </p>
            </ItemContent>
            <ItemActions>
              <Select
                :model-value="selectedMonitor"
                @update:model-value="(value) => handleMonitorChange(String(value))"
                @update:open="
                  (open) => {
                    if (open) void loadMonitors()
                  }
                "
              >
                <SelectTrigger
                  class="w-64"
                  :aria-label="t('settings.function.windowControl.monitor.label')"
                >
                  <SelectValue>{{ selectedMonitorLabel }}</SelectValue>
                </SelectTrigger>
                <SelectContent>
                  <SelectItem :value="FOLLOW_FLOATING_WINDOW">
                    {{ t('settings.function.windowControl.monitor.floating') }}
                  </SelectItem>
                  <SelectItem v-if="selectedMonitorMissing" :value="selectedMonitor" disabled>
                    {{ t('settings.function.windowControl.monitor.disconnected') }}
                  </SelectItem>
                  <SelectItem
                    v-for="(monitor, index) in monitors"
                    :key="monitor.devicePath"
                    :value="monitor.devicePath"
                  >
                    {{ monitorLabel(monitor, index) }}
                  </SelectItem>
                </SelectContent>
              </Select>
            </ItemActions>
          </Item>
        </ItemGroup>
      </div>

      <!-- 尺寸与重置 -->
      <div class="space-y-4">
        <div>
          <h3 class="text-lg font-semibold text-foreground">
            {{ t('settings.windowScene.sections.sizing.title') }}
          </h3>
          <p class="mt-1 text-sm text-muted-foreground">
            {{ t('settings.windowScene.sections.sizing.description') }}
          </p>
        </div>

        <ItemGroup>
          <Item variant="surface" size="sm">
            <ItemContent>
              <ItemTitle>
                {{ t('settings.function.windowControl.useResolutionShortEdge.label') }}
              </ItemTitle>
              <ItemDescription>
                {{ t('settings.function.windowControl.useResolutionShortEdge.description') }}
              </ItemDescription>
            </ItemContent>
            <ItemActions>
              <Switch
                :model-value="appSettings.window.useResolutionShortEdge"
                @update:model-value="(value) => updateWindowUseResolutionShortEdge(Boolean(value))"
              />
            </ItemActions>
          </Item>

          <Item variant="surface" size="sm">
            <ItemContent>
              <ItemTitle>
                {{ t('settings.function.windowControl.alignWindowSizeTo8.label') }}
              </ItemTitle>
              <ItemDescription>
                {{ t('settings.function.windowControl.alignWindowSizeTo8.description') }}
              </ItemDescription>
            </ItemContent>
            <ItemActions>
              <Switch
                :model-value="appSettings.window.alignWindowSizeTo8"
                @update:model-value="(value) => updateWindowAlignSizeTo8(Boolean(value))"
              />
            </ItemActions>
          </Item>

          <Item variant="surface" size="sm">
            <ItemContent>
              <ItemTitle>
                {{ t('settings.function.windowControl.resetResolution.mode.label') }}
              </ItemTitle>
              <ItemDescription>
                {{ t('settings.function.windowControl.resetResolution.mode.description') }}
              </ItemDescription>
            </ItemContent>
            <ItemActions>
              <Select
                :model-value="resetResolutionMode"
                @update:model-value="(value) => handleResetResolutionModeChange(String(value))"
              >
                <SelectTrigger class="w-36">
                  <SelectValue />
                </SelectTrigger>
                <SelectContent>
                  <SelectItem value="screen">
                    {{ t('settings.function.windowControl.resetResolution.mode.screen') }}
                  </SelectItem>
                  <SelectItem value="custom">
                    {{ t('settings.function.windowControl.resetResolution.mode.custom') }}
                  </SelectItem>
                </SelectContent>
              </Select>
            </ItemActions>
          </Item>

          <Item v-if="resetResolutionMode === 'custom'" variant="surface" size="sm">
            <ItemContent>
              <ItemTitle>
                {{ t('settings.function.windowControl.resetResolution.size.label') }}
              </ItemTitle>
              <ItemDescription>
                {{ t('settings.function.windowControl.resetResolution.size.description') }}
              </ItemDescription>
            </ItemContent>
            <ItemActions>
              <div class="flex items-center gap-2">
                <Input
                  v-model.number="inputResetWidth"
                  type="number"
                  :min="1"
                  :placeholder="t('settings.function.windowControl.resetResolution.width.label')"
                  :aria-label="t('settings.function.windowControl.resetResolution.width.label')"
                  class="w-24"
                  @blur="handleResetResolutionChange"
                  @keydown.enter="handleResetResolutionChange"
                />
                <span class="text-sm text-muted-foreground">×</span>
                <Input
                  v-model.number="inputResetHeight"
                  type="number"
                  :min="1"
                  :placeholder="t('settings.function.windowControl.resetResolution.height.label')"
                  :aria-label="t('settings.function.windowControl.resetResolution.height.label')"
                  class="w-24"
                  @blur="handleResetResolutionChange"
                  @keydown.enter="handleResetResolutionChange"
                />
                <span class="text-sm text-muted-foreground">px</span>
              </div>
            </ItemActions>
          </Item>
        </ItemGroup>
      </div>

      <!-- 超屏与叠加层 -->
      <div class="space-y-4">
        <div>
          <h3 class="text-lg font-semibold text-foreground">
            {{ t('settings.windowScene.sections.oversized.title') }}
          </h3>
          <p class="mt-1 text-sm text-muted-foreground">
            {{ t('settings.windowScene.sections.oversized.description') }}
          </p>
        </div>

        <ItemGroup>
          <Item variant="surface" size="sm">
            <ItemContent>
              <ItemTitle>
                {{ t('settings.function.windowControl.virtualDisplayOverlay.label') }}
              </ItemTitle>
              <ItemDescription>
                {{ t('settings.function.windowControl.virtualDisplayOverlay.description') }}
              </ItemDescription>
            </ItemContent>
            <ItemActions>
              <Switch
                :model-value="appSettings.window.useVirtualDisplayOverlay"
                @update:model-value="(value) => handleVirtualDisplayOverlayToggle(Boolean(value))"
              />
            </ItemActions>
          </Item>

          <Item v-if="appSettings.window.useVirtualDisplayOverlay" variant="surface" size="sm">
            <ItemContent>
              <ItemTitle>
                {{ t('settings.function.windowControl.virtualDisplay.label') }}
              </ItemTitle>
              <ItemDescription>
                {{ t('settings.function.windowControl.virtualDisplay.description') }}
              </ItemDescription>
              <p
                v-if="selectedVirtualDisplaySameAsTarget"
                class="text-sm text-destructive"
                role="alert"
              >
                {{ t('settings.function.windowControl.virtualDisplay.sameAsTarget') }}
              </p>
            </ItemContent>
            <ItemActions>
              <Select
                :model-value="selectedVirtualDisplay"
                @update:model-value="(value) => handleVirtualDisplayChange(String(value))"
                @update:open="
                  (open) => {
                    if (open) void loadMonitors()
                  }
                "
              >
                <SelectTrigger
                  class="w-64"
                  :aria-label="t('settings.function.windowControl.virtualDisplay.label')"
                >
                  <SelectValue>{{ selectedVirtualDisplayLabel }}</SelectValue>
                </SelectTrigger>
                <SelectContent>
                  <SelectItem
                    v-if="selectedVirtualDisplayMissing"
                    :value="selectedVirtualDisplay"
                    disabled
                  >
                    {{ t('settings.function.windowControl.monitor.disconnected') }}
                  </SelectItem>
                  <SelectItem
                    v-for="(monitor, index) in monitors"
                    :key="monitor.devicePath"
                    :value="monitor.devicePath"
                  >
                    {{ monitorLabel(monitor, index) }}
                  </SelectItem>
                </SelectContent>
              </Select>
            </ItemActions>
          </Item>

          <Item variant="surface" size="sm">
            <ItemContent>
              <ItemTitle>
                {{ t('settings.function.windowControl.layeredCaptureWorkaround.label') }}
              </ItemTitle>
              <ItemDescription>
                {{ t('settings.function.windowControl.layeredCaptureWorkaround.description') }}
              </ItemDescription>
            </ItemContent>
            <ItemActions>
              <Switch
                :model-value="appSettings.window.enableLayeredCaptureWorkaround"
                @update:model-value="
                  (value) => updateWindowLayeredCaptureWorkaround(Boolean(value))
                "
              />
            </ItemActions>
          </Item>
        </ItemGroup>
      </div>

      <!-- 交互辅助 -->
      <div class="space-y-4">
        <div>
          <h3 class="text-lg font-semibold text-foreground">
            {{ t('settings.windowScene.sections.interaction.title') }}
          </h3>
          <p class="mt-1 text-sm text-muted-foreground">
            {{ t('settings.windowScene.sections.interaction.description') }}
          </p>
        </div>

        <Item variant="surface" size="sm">
          <ItemContent>
            <ItemTitle>
              {{ t('settings.function.windowControl.centerLockCursor.label') }}
            </ItemTitle>
            <ItemDescription>
              {{ t('settings.function.windowControl.centerLockCursor.description') }}
            </ItemDescription>
          </ItemContent>
          <ItemActions>
            <Switch
              :model-value="appSettings.window.centerLockCursor"
              @update:model-value="(value) => updateWindowCenterLockCursor(Boolean(value))"
            />
          </ItemActions>
        </Item>
      </div>

      <CompositionGuidesSettings />

      <!-- Bottom Reset Section -->
      <div class="mt-12 flex justify-center pb-4">
        <ResetSettingsDialog
          :title="t('settings.windowScene.reset.title')"
          :description="t('settings.windowScene.reset.description')"
          @reset="handleResetSettings"
        >
          <template #trigger>
            <Button
              variant="ghost"
              size="sm"
              class="gap-1.5 text-xs text-muted-foreground/60 transition-colors hover:bg-destructive/10 hover:text-destructive"
            >
              <RotateCcw class="h-3.5 w-3.5" />
              {{ t('settings.windowScene.reset.title') }}
            </Button>
          </template>
        </ResetSettingsDialog>
      </div>
    </div>
  </div>
</template>
