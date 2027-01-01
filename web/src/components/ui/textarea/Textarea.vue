<script setup lang="ts">
import type { HTMLAttributes } from 'vue'
import { useVModel } from '@vueuse/core'
import { cn } from '@/lib/utils'

const props = defineProps<{
  class?: HTMLAttributes['class']
  defaultValue?: string | number
  modelValue?: string | number
}>()

const emits = defineEmits<{
  (e: 'update:modelValue', payload: string | number): void
}>()

const modelValue = useVModel(props, 'modelValue', emits, {
  passive: true,
  defaultValue: props.defaultValue,
})
</script>

<template>
  <textarea
    v-model="modelValue"
    data-slot="textarea"
    :class="
      cn(
        'flex field-sizing-content min-h-16 w-full rounded-md border border-transparent bg-field px-3 py-2 text-base text-foreground transition-[color,background-color,border-color,box-shadow] duration-150 outline-none placeholder:text-muted-foreground/75 read-only:cursor-default hover:bg-field-hover read-only:hover:bg-field focus-visible:bg-field-focus focus-visible:ring-[2px] focus-visible:ring-ring/35 disabled:cursor-not-allowed disabled:opacity-50 aria-invalid:border-destructive/70 aria-invalid:bg-destructive/8 aria-invalid:ring-[2px] aria-invalid:ring-destructive/20 md:text-sm dark:focus-visible:ring-ring/40 dark:aria-invalid:ring-destructive/30',
        props.class
      )
    "
  />
</template>
