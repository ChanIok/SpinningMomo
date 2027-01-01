<script setup lang="ts">
import type { HTMLAttributes } from 'vue'
import { useVModel } from '@vueuse/core'
import { cn } from '@/lib/utils'

const props = defineProps<{
  defaultValue?: string | number
  modelValue?: string | number
  class?: HTMLAttributes['class']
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
  <input
    v-model="modelValue"
    data-slot="input"
    :class="
      cn(
        'flex h-9 w-full min-w-0 rounded-md border border-transparent bg-field px-3 py-1 text-base text-foreground transition-[color,background-color,border-color,box-shadow] duration-150 outline-none selection:bg-primary selection:text-primary-foreground file:inline-flex file:h-7 file:border-0 file:bg-transparent file:text-sm file:font-medium file:text-foreground placeholder:text-muted-foreground/75 read-only:cursor-default hover:bg-field-hover read-only:hover:bg-field disabled:pointer-events-none disabled:cursor-not-allowed disabled:opacity-50 md:text-sm',
        'focus-visible:bg-field-focus focus-visible:ring-[2px] focus-visible:ring-ring/35 dark:focus-visible:ring-ring/40',
        'aria-invalid:border-destructive/70 aria-invalid:bg-destructive/8 aria-invalid:ring-[2px] aria-invalid:ring-destructive/20 dark:aria-invalid:ring-destructive/30',
        props.class
      )
    "
  />
</template>
