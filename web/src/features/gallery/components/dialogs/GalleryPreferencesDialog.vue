<script setup lang="ts">
import { computed, ref, watch } from 'vue'
import { Database, Keyboard, Palette, Trash2 } from '@lucide/vue'
import { Dialog, DialogContent, DialogDescription, DialogTitle } from '@/components/ui/dialog'
import { Switch } from '@/components/ui/switch'
import {
  Select,
  SelectContent,
  SelectItem,
  SelectTrigger,
  SelectValue,
} from '@/components/ui/select'
import { Item, ItemActions, ItemContent, ItemDescription, ItemTitle } from '@/components/ui/item'
import { ScrollArea } from '@/components/ui/scroll-area'
import { useI18n } from '@/composables/useI18n'
import { useGalleryStore } from '../../store'
import { useSettingsStore } from '@/features/settings/store'
import type { GalleryDeleteMode } from '../../store/persistence'
import GalleryInputPreferences from './GalleryInputPreferences.vue'
import MissingAssetCleanupPanel from './MissingAssetCleanupPanel.vue'

const tabs = [
  { id: 'view', icon: Palette },
  { id: 'input', icon: Keyboard },
  { id: 'deletion', icon: Trash2 },
  { id: 'maintenance', icon: Database },
] as const
type PreferencesTab = (typeof tabs)[number]['id']

const props = defineProps<{ open: boolean }>()
const emit = defineEmits<{ 'update:open': [value: boolean] }>()

const { t } = useI18n()
const store = useGalleryStore()
const settingsStore = useSettingsStore()
const activeTab = ref<PreferencesTab>('view')

// 弹窗亮色底为纯白（--popover），用 --muted/65 拉出无边框无阴影浅灰卡片层级；
// 暗色沿用全站 --surface-top（10% 白色叠加）。
const cardClass =
  'rounded-md border-0 bg-muted/65 px-4 py-3.5 shadow-none dark:bg-surface-top [&_[data-slot=item-description]]:text-xs'
const selectTriggerClass =
  'w-36 border-0 bg-background shadow-none hover:bg-background/80 dark:bg-popover dark:hover:bg-popover/80'

const isInfinityNikkiEnabled = computed(
  () => settingsStore.appSettings.extensions.infinityNikki.enable
)

const useOriginalImagesForCards = computed({
  get: () => store.view.useOriginalImagesForCards,
  set: (value: boolean) => {
    store.view.useOriginalImagesForCards = value
  },
})

const preloadOriginalImagesForLightbox = computed({
  get: () => store.view.preloadOriginalImagesForLightbox,
  set: (value: boolean) => {
    store.view.preloadOriginalImagesForLightbox = value
  },
})

const useNarrowCardSpacing = computed({
  get: () => store.view.useNarrowCardSpacing,
  set: (value: boolean) => {
    store.view.useNarrowCardSpacing = value
  },
})

const useSquareCardCorners = computed({
  get: () => store.view.useSquareCardCorners,
  set: (value: boolean) => {
    store.view.useSquareCardCorners = value
  },
})

const showRatingBadge = computed({
  get: () => store.view.showRatingBadge,
  set: (value: boolean) => {
    store.view.showRatingBadge = value
  },
})

const showDyeCodeBadge = computed({
  get: () => store.view.showDyeCodeBadge,
  set: (value: boolean) => {
    store.view.showDyeCodeBadge = value
  },
})

const showTagBadges = computed({
  get: () => store.view.showTagBadges,
  set: (value: boolean) => {
    store.view.showTagBadges = value
  },
})

const deleteMode = computed({
  get: () => store.gallerySettings.deletion.mode,
  set: (value: GalleryDeleteMode) => {
    store.gallerySettings.deletion.mode = value
  },
})

const confirmRecycleBin = computed({
  get: () => store.gallerySettings.deletion.confirmRecycleBin,
  set: (value: boolean) => {
    store.gallerySettings.deletion.confirmRecycleBin = value
  },
})

watch(
  () => props.open,
  (open) => {
    if (!open) return
    activeTab.value = 'view'
  }
)
</script>

<template>
  <Dialog :open="open" @update:open="emit('update:open', $event)">
    <DialogContent
      class="flex gap-0 overflow-hidden border-0 p-0"
      :class="
        store.isCompactWindow
          ? 'h-full max-h-none max-w-none flex-col rounded-none'
          : 'h-[640px] max-h-[85vh] flex-row sm:max-w-3xl'
      "
    >
      <DialogTitle class="sr-only">{{ t('gallery.preferences.title') }}</DialogTitle>
      <DialogDescription class="sr-only">{{
        t('gallery.preferences.description')
      }}</DialogDescription>

      <nav
        class="shrink-0 bg-panel"
        :class="
          store.isCompactWindow
            ? 'flex w-full items-center gap-1 overflow-x-auto p-2 pr-12'
            : 'w-52 space-y-1 p-4 pt-6'
        "
      >
        <div
          class="text-sm font-medium text-sidebar-foreground"
          :class="store.isCompactWindow ? 'sr-only' : 'px-3 pb-3'"
        >
          {{ t('gallery.preferences.title') }}
        </div>
        <button
          v-for="tab in tabs"
          :key="tab.id"
          type="button"
          class="flex items-center gap-2.5 rounded-md px-3 py-2 text-sm font-medium transition-colors"
          :class="[
            store.isCompactWindow ? 'w-auto shrink-0 whitespace-nowrap' : 'w-full',
            activeTab === tab.id
              ? 'bg-sidebar-accent text-sidebar-accent-foreground'
              : 'text-sidebar-foreground hover:bg-sidebar-hover hover:text-sidebar-accent-foreground',
          ]"
          :aria-pressed="activeTab === tab.id"
          @click="activeTab = tab.id"
        >
          <component :is="tab.icon" class="h-4 w-4 shrink-0" />
          {{ t('gallery.preferences.tabs.' + tab.id) }}
        </button>
      </nav>

      <ScrollArea :key="activeTab" class="min-h-0 min-w-0 flex-1">
        <div
          class="flex min-h-full flex-col"
          :class="store.isCompactWindow ? 'p-4 pt-5' : 'px-7 py-6'"
        >
          <div v-if="activeTab === 'view'" class="space-y-6">
            <div>
              <h3 class="text-base font-semibold text-foreground">
                {{ t('gallery.preferences.view.title') }}
              </h3>
              <p class="mt-1 text-xs text-muted-foreground">
                {{ t('gallery.preferences.view.description') }}
              </p>
            </div>

            <div class="space-y-2">
              <h4 class="text-xs font-medium text-muted-foreground">
                {{ t('gallery.preferences.view.layout.title') }}
              </h4>
              <Item variant="default" size="sm" :class="cardClass">
                <ItemContent>
                  <ItemTitle>
                    {{ t('gallery.preferences.view.narrowSpacing.title') }}
                  </ItemTitle>
                  <ItemDescription>
                    {{ t('gallery.preferences.view.narrowSpacing.description') }}
                  </ItemDescription>
                </ItemContent>
                <ItemActions>
                  <Switch v-model="useNarrowCardSpacing" />
                </ItemActions>
              </Item>
              <Item variant="default" size="sm" :class="cardClass">
                <ItemContent>
                  <ItemTitle>
                    {{ t('gallery.preferences.view.squareCorners.title') }}
                  </ItemTitle>
                  <ItemDescription>
                    {{ t('gallery.preferences.view.squareCorners.description') }}
                  </ItemDescription>
                </ItemContent>
                <ItemActions>
                  <Switch v-model="useSquareCardCorners" />
                </ItemActions>
              </Item>
            </div>

            <div class="space-y-2">
              <h4 class="text-xs font-medium text-muted-foreground">
                {{ t('gallery.preferences.view.image.title') }}
              </h4>
              <Item variant="default" size="sm" :class="cardClass">
                <ItemContent>
                  <ItemTitle>
                    {{ t('gallery.preferences.view.originalImages.title') }}
                  </ItemTitle>
                  <ItemDescription>
                    {{ t('gallery.preferences.view.originalImages.description') }}
                  </ItemDescription>
                </ItemContent>
                <ItemActions>
                  <Switch v-model="useOriginalImagesForCards" />
                </ItemActions>
              </Item>
              <Item variant="default" size="sm" :class="cardClass">
                <ItemContent>
                  <ItemTitle>
                    {{ t('gallery.preferences.view.lightboxPreload.title') }}
                  </ItemTitle>
                  <ItemDescription>
                    {{ t('gallery.preferences.view.lightboxPreload.description') }}
                  </ItemDescription>
                </ItemContent>
                <ItemActions>
                  <Switch v-model="preloadOriginalImagesForLightbox" />
                </ItemActions>
              </Item>
            </div>

            <div class="space-y-2">
              <h4 class="text-xs font-medium text-muted-foreground">
                {{ t('gallery.preferences.view.markers.title') }}
              </h4>
              <div class="space-y-2">
                <Item variant="default" size="sm" :class="cardClass">
                  <ItemContent>
                    <ItemTitle>
                      {{ t('gallery.preferences.view.rating.title') }}
                    </ItemTitle>
                    <ItemDescription>
                      {{ t('gallery.preferences.view.rating.description') }}
                    </ItemDescription>
                  </ItemContent>
                  <ItemActions>
                    <Switch v-model="showRatingBadge" />
                  </ItemActions>
                </Item>

                <Item v-if="isInfinityNikkiEnabled" variant="default" size="sm" :class="cardClass">
                  <ItemContent>
                    <ItemTitle>
                      {{ t('gallery.preferences.view.dyeCode.title') }}
                    </ItemTitle>
                    <ItemDescription>
                      {{ t('gallery.preferences.view.dyeCode.description') }}
                    </ItemDescription>
                  </ItemContent>
                  <ItemActions>
                    <Switch v-model="showDyeCodeBadge" />
                  </ItemActions>
                </Item>

                <Item variant="default" size="sm" :class="cardClass">
                  <ItemContent>
                    <ItemTitle>
                      {{ t('gallery.preferences.view.tags.title') }}
                    </ItemTitle>
                    <ItemDescription>
                      {{ t('gallery.preferences.view.tags.description') }}
                    </ItemDescription>
                  </ItemContent>
                  <ItemActions>
                    <Switch v-model="showTagBadges" />
                  </ItemActions>
                </Item>
              </div>
            </div>
          </div>

          <GalleryInputPreferences
            v-else-if="activeTab === 'input'"
            :card-class="cardClass"
            :select-trigger-class="selectTriggerClass"
          />

          <div v-else-if="activeTab === 'deletion'" class="space-y-6">
            <div>
              <h3 class="text-base font-semibold text-foreground">
                {{ t('gallery.preferences.deletion.title') }}
              </h3>
              <p class="mt-1 text-xs text-muted-foreground">
                {{ t('gallery.preferences.deletion.description') }}
              </p>
            </div>

            <div class="space-y-2">
              <Item variant="default" size="sm" :class="cardClass">
                <ItemContent>
                  <ItemTitle>
                    {{ t('gallery.preferences.deletion.mode.title') }}
                  </ItemTitle>
                  <ItemDescription>
                    {{ t('gallery.preferences.deletion.mode.description') }}
                  </ItemDescription>
                </ItemContent>
                <ItemActions>
                  <Select v-model="deleteMode">
                    <SelectTrigger :class="selectTriggerClass">
                      <SelectValue />
                    </SelectTrigger>
                    <SelectContent>
                      <SelectItem value="recycleBin">
                        {{ t('gallery.preferences.deletion.mode.recycleBin') }}
                      </SelectItem>
                      <SelectItem value="permanent">
                        {{ t('gallery.preferences.deletion.mode.permanent') }}
                      </SelectItem>
                    </SelectContent>
                  </Select>
                </ItemActions>
              </Item>

              <Item
                v-if="deleteMode === 'recycleBin'"
                variant="default"
                size="sm"
                :class="cardClass"
              >
                <ItemContent>
                  <ItemTitle>
                    {{ t('gallery.preferences.deletion.confirm.title') }}
                  </ItemTitle>
                  <ItemDescription>
                    {{ t('gallery.preferences.deletion.confirm.description') }}
                  </ItemDescription>
                </ItemContent>
                <ItemActions>
                  <Switch v-model="confirmRecycleBin" />
                </ItemActions>
              </Item>
            </div>

            <p
              class="rounded-md bg-muted/45 px-4 py-3 text-xs text-muted-foreground dark:bg-muted/60"
            >
              {{ t('gallery.preferences.deletion.permanentNotice') }}
            </p>
          </div>

          <MissingAssetCleanupPanel v-else />
        </div>
      </ScrollArea>
    </DialogContent>
  </Dialog>
</template>
