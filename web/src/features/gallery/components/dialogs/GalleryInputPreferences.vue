<script setup lang="ts">
import { computed } from 'vue'
import { Button } from '@/components/ui/button'
import { Item, ItemActions, ItemContent, ItemDescription, ItemTitle } from '@/components/ui/item'
import { Kbd } from '@/components/ui/kbd'
import {
  Select,
  SelectContent,
  SelectItem,
  SelectTrigger,
  SelectValue,
} from '@/components/ui/select'
import { useI18n } from '@/composables/useI18n'
import { editableActions, shortcuts } from '../../input/shortcuts'
import { wheelModes } from '../../input/wheel'
import { useGalleryStore } from '../../store'
import GalleryShortcutRecorder from '../shortcuts/GalleryShortcutRecorder.vue'

defineProps<{
  cardClass: string
  selectTriggerClass: string
}>()
const { t } = useI18n()
const store = useGalleryStore()
const input = computed(() => store.gallerySettings.input)
const guide = computed(() => t('gallery.input.guide').split('{key}'))
const groups = [...new Set(editableActions.map((action) => shortcuts[action].group))].map(
  (group) => ({
    group,
    actions: editableActions.filter((action) => shortcuts[action].group === group),
  })
)
</script>

<template>
  <div class="space-y-6">
    <div class="space-y-3">
      <h3 class="text-base font-semibold text-foreground">
        {{ t('gallery.preferences.tabs.input') }}
      </h3>
      <Item variant="default" size="sm" :class="cardClass">
        <ItemContent class="min-w-48">
          <ItemTitle>
            <label for="gallery-wheel">{{ t('gallery.input.wheel') }}</label>
          </ItemTitle>
          <ItemDescription class="line-clamp-none">
            {{ t('gallery.input.wheel.' + input.wheelMode + 'Description') }}
          </ItemDescription>
        </ItemContent>
        <ItemActions>
          <Select v-model="input.wheelMode">
            <SelectTrigger id="gallery-wheel" :class="selectTriggerClass">
              <SelectValue />
            </SelectTrigger>
            <SelectContent>
              <SelectItem v-for="mode in wheelModes" :key="mode" :value="mode">
                {{ t('gallery.input.wheel.' + mode) }}
              </SelectItem>
            </SelectContent>
          </Select>
        </ItemActions>
      </Item>
    </div>

    <div class="space-y-4">
      <div>
        <div class="flex items-center justify-between gap-2">
          <h3 class="text-base font-semibold text-foreground">{{ t('gallery.input.keyboard') }}</h3>
          <Button
            variant="ghost"
            size="sm"
            class="text-xs text-muted-foreground hover:text-foreground"
            :disabled="!Object.keys(input.shortcuts).length"
            @click="input.shortcuts = {}"
          >
            {{ t('gallery.input.resetAll') }}
          </Button>
        </div>
        <p class="mt-1 text-xs text-muted-foreground">
          {{ guide[0] }}<Kbd>Backspace</Kbd>{{ guide[1] }}
        </p>
      </div>

      <section v-for="{ group, actions } in groups" :key="group" class="space-y-2">
        <h4 class="text-xs font-medium text-muted-foreground">
          {{ t('gallery.input.groups.' + group) }}
        </h4>
        <div class="rounded-md bg-muted/65 p-1.5 shadow-none dark:bg-surface-top">
          <GalleryShortcutRecorder v-for="action in actions" :key="action" :action="action" />
        </div>
      </section>
    </div>
  </div>
</template>
