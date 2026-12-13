<script setup lang="ts">
import { computed } from 'vue'
import { Kbd, KbdGroup } from '@/components/ui/kbd'
import { keysFor, type Action } from '../../input/shortcuts'
import { keyLabels } from '../../input/keybindings'
import { useGalleryStore } from '../../store'

const props = defineProps<{ action: Action }>()
const store = useGalleryStore()
const keys = computed(() => keysFor(props.action, store.gallerySettings.input.shortcuts))
</script>

<template>
  <span v-if="keys.length" class="inline-flex flex-wrap items-center justify-end gap-1">
    <template v-for="(key, index) in keys" :key="key">
      <span v-if="index" class="text-xs opacity-60">/</span>
      <KbdGroup>
        <Kbd v-for="part in keyLabels(key)" :key="part">{{ part }}</Kbd>
      </KbdGroup>
    </template>
  </span>
</template>
