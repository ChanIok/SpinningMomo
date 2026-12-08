<script setup lang="ts">
import { computed, ref, watch } from 'vue'
import { ChevronDown, SlidersHorizontal } from '@lucide/vue'
import type { DimensionFilterOptions } from '../../api/dto'
import { useI18n } from '@/composables/useI18n'
import {
  ASPECT_RATIO_GROUPS,
  RESOLUTION_TIERS,
  type AspectRatioId,
  type ResolutionTierId,
} from '../../dimensionFilters'

const props = withDefaults(
  defineProps<{
    options: DimensionFilterOptions | null
    loading: boolean
    error: string | null
    aspectRatios?: AspectRatioId[]
    resolutionTiers?: ResolutionTierId[]
    collapsibleDetails?: boolean
  }>(),
  {
    collapsibleDetails: false,
  }
)
const emit = defineEmits<{
  retry: []
  clear: []
  'update:aspectRatios': [value: AspectRatioId[] | undefined]
  'update:resolutionTiers': [value: ResolutionTierId[] | undefined]
}>()
const { t } = useI18n()
const detailsExpanded = ref(!props.collapsibleDetails)

watch(
  () => props.collapsibleDetails,
  (collapsible) => {
    if (!collapsible) {
      detailsExpanded.value = true
    }
  }
)

function resetDraft() {
  if (props.collapsibleDetails) {
    detailsExpanded.value = false
  }
}

defineExpose({
  resetDraft,
})

const availableResolutions = computed(() => new Set(props.options?.resolutionTiers ?? []))
const availableRatios = computed(() => new Set(props.options?.aspectRatios ?? []))
const visibleResolutions = computed(() =>
  RESOLUTION_TIERS.filter(
    (tier) => availableResolutions.value.has(tier.id) || props.resolutionTiers?.includes(tier.id)
  )
)
const visibleGroups = computed(() =>
  ASPECT_RATIO_GROUPS.map((group) => ({
    ...group,
    ratios: group.ratios.filter(
      (id) => availableRatios.value.has(id) || props.aspectRatios?.includes(id)
    ),
  })).filter((group) => group.ratios.length > 0)
)
const hasActiveFilters = computed(
  () => (props.aspectRatios?.length ?? 0) > 0 || (props.resolutionTiers?.length ?? 0) > 0
)

const selectedResolutionLabels = computed(() => {
  const selected = new Set(props.resolutionTiers ?? [])
  return RESOLUTION_TIERS.filter((tier) => selected.has(tier.id)).map((tier) => tier.label)
})

// 整组全选已在上方方向胶囊中体现，折叠摘要仅补充细节比例与分辨率。
const partialSelectedRatios = computed(() =>
  visibleGroups.value.flatMap((group) => {
    const selected = group.ratios.filter((id) => props.aspectRatios?.includes(id))
    return selected.length > 0 && selected.length < group.ratios.length ? selected : []
  })
)

const detailSummaryParts = computed(() => {
  const parts: string[] = []
  if (selectedResolutionLabels.value.length > 0) {
    parts.push(
      selectedResolutionLabels.value.length <= 2
        ? selectedResolutionLabels.value.join(', ')
        : t('gallery.toolbar.dimensionFilter.resolutionCount', {
            count: selectedResolutionLabels.value.length,
          })
    )
  }
  if (partialSelectedRatios.value.length > 0) {
    parts.push(
      partialSelectedRatios.value.length <= 2
        ? partialSelectedRatios.value.join(', ')
        : t('gallery.toolbar.dimensionFilter.ratioCount', {
            count: partialSelectedRatios.value.length,
          })
    )
  }
  return parts
})

const hasDetailSummary = computed(() => detailSummaryParts.value.length > 0)
const detailSummaryText = computed(() =>
  hasDetailSummary.value
    ? detailSummaryParts.value.join(' · ')
    : t('gallery.toolbar.dimensionFilter.detailsToggle')
)

function setRatios(values: AspectRatioId[]) {
  const ordered = ASPECT_RATIO_GROUPS.flatMap((group) => group.ratios).filter((id) =>
    values.includes(id)
  )
  emit('update:aspectRatios', ordered.length ? ordered : undefined)
}

function toggleRatio(id: AspectRatioId) {
  const current = props.aspectRatios ?? []
  setRatios(current.includes(id) ? current.filter((value) => value !== id) : [...current, id])
}

function selectedGroupCount(ratios: readonly AspectRatioId[]): number {
  return ratios.filter((id) => props.aspectRatios?.includes(id)).length
}

function groupState(ratios: readonly AspectRatioId[]): boolean | 'indeterminate' {
  const count = selectedGroupCount(ratios)
  return count === ratios.length ? true : count > 0 ? 'indeterminate' : false
}

function toggleGroup(ratios: readonly AspectRatioId[]) {
  const current = props.aspectRatios ?? []
  setRatios(
    groupState(ratios) === true
      ? current.filter((id) => !ratios.includes(id))
      : [...current, ...ratios]
  )
}

function toggleResolution(id: ResolutionTierId) {
  const current = props.resolutionTiers ?? []
  const values = current.includes(id) ? current.filter((value) => value !== id) : [...current, id]
  const ordered = RESOLUTION_TIERS.map((tier) => tier.id).filter((value) => values.includes(value))
  emit('update:resolutionTiers', ordered.length ? ordered : undefined)
}

function clearAll() {
  if (props.aspectRatios?.length && props.resolutionTiers?.length) {
    emit('clear')
    return
  }
  if (props.aspectRatios?.length) {
    emit('update:aspectRatios', undefined)
  }
  if (props.resolutionTiers?.length) {
    emit('update:resolutionTiers', undefined)
  }
}

function groupIconRatio(groupId: 'landscape' | 'square' | 'portrait'): AspectRatioId {
  if (groupId === 'landscape') return '16:9'
  if (groupId === 'portrait') return '9:16'
  return '1:1'
}

function ratioFrame(id: AspectRatioId, centered = false) {
  const [width, height] = id.split(':').map(Number) as [number, number]
  const scale = Math.min(14 / width, 12 / height)
  const frameWidth = Math.max(1, Math.round(width * scale))
  const frameHeight = Math.max(1, Math.round(height * scale))
  return {
    // 非居中模式固定右边缘，让窄竖图也与文字保持一致间距。
    x: centered ? (16 - frameWidth) / 2 : 15.5 - frameWidth,
    y: (16 - frameHeight) / 2,
    width: frameWidth,
    height: frameHeight,
  }
}
</script>

<template>
  <div :class="collapsibleDetails ? 'space-y-2' : ''">
    <div v-if="collapsibleDetails" class="flex min-h-5 items-center justify-between gap-2">
      <h3 class="text-sm font-medium text-foreground">
        {{ t('gallery.toolbar.filters.dimensions') }}
      </h3>
      <button
        v-if="hasActiveFilters"
        type="button"
        class="rounded text-xs text-muted-foreground transition-colors hover:text-foreground focus-visible:outline-2 focus-visible:outline-ring"
        @click="clearAll"
      >
        {{ t('gallery.toolbar.dimensionFilter.clear') }}
      </button>
    </div>

    <div v-if="loading" role="status" class="py-2 text-xs text-muted-foreground">
      {{ t('gallery.toolbar.dimensionFilter.loading') }}
    </div>
    <div
      v-else-if="error"
      role="status"
      class="flex items-center justify-between gap-3 py-2 text-xs"
    >
      <span class="text-muted-foreground">{{ error }}</span>
      <button
        type="button"
        class="shrink-0 rounded text-foreground hover:text-primary focus-visible:outline-2 focus-visible:outline-ring"
        @click="emit('retry')"
      >
        {{ t('gallery.toolbar.dimensionFilter.retry') }}
      </button>
    </div>
    <div
      v-else-if="!visibleResolutions.length && !visibleGroups.length"
      class="py-2 text-xs text-muted-foreground"
    >
      {{ t('gallery.toolbar.dimensionFilter.empty') }}
    </div>
    <div v-else :class="collapsibleDetails ? 'space-y-2' : ''">
      <div
        v-if="collapsibleDetails && visibleGroups.length"
        class="grid auto-cols-fr grid-flow-col gap-1 rounded-lg border border-border/30 bg-sidebar-hover/50 p-1"
        role="group"
        :aria-label="t('gallery.toolbar.dimensionFilter.aspectRatio')"
      >
        <button
          v-for="group in visibleGroups"
          :key="group.id"
          type="button"
          role="checkbox"
          :aria-checked="
            groupState(group.ratios) === 'indeterminate'
              ? 'mixed'
              : groupState(group.ratios) === true
          "
          class="flex h-8.5 items-center justify-center gap-1.5 rounded-md px-1.5 text-xs font-medium transition-colors duration-150 focus-visible:outline-2 focus-visible:outline-ring"
          :class="
            groupState(group.ratios) === true
              ? 'bg-sidebar-accent font-medium text-primary shadow-xs'
              : groupState(group.ratios) === 'indeterminate'
                ? 'bg-sidebar-accent/60 font-medium text-primary/90'
                : 'text-sidebar-foreground hover:bg-sidebar-hover hover:text-sidebar-accent-foreground'
          "
          @click="toggleGroup(group.ratios)"
        >
          <svg viewBox="0 0 16 16" class="size-3.5 shrink-0" aria-hidden="true">
            <rect
              v-bind="ratioFrame(groupIconRatio(group.id), true)"
              rx="1"
              fill="none"
              stroke="currentColor"
              stroke-width="1.2"
            />
          </svg>
          <span class="truncate">{{ t(`gallery.toolbar.dimensionFilter.${group.id}`) }}</span>
          <span
            v-if="groupState(group.ratios) === 'indeterminate'"
            class="shrink-0 font-mono text-[11px] opacity-80"
          >
            ({{ selectedGroupCount(group.ratios) }})
          </span>
        </button>
      </div>

      <div
        :class="collapsibleDetails ? 'rounded-md border border-border/30 bg-sidebar-hover/40' : ''"
      >
        <button
          v-if="collapsibleDetails"
          type="button"
          class="flex h-8.5 w-full items-center justify-between gap-2 px-2.5 text-left text-xs transition-colors hover:text-sidebar-accent-foreground focus-visible:outline-2 focus-visible:outline-ring"
          @click="detailsExpanded = !detailsExpanded"
        >
          <span class="flex min-w-0 items-center gap-1.5">
            <SlidersHorizontal class="size-3.5 shrink-0 text-muted-foreground" />
            <span
              class="truncate"
              :class="hasDetailSummary ? 'font-medium text-primary' : 'text-sidebar-foreground'"
            >
              {{ detailSummaryText }}
            </span>
          </span>
          <ChevronDown
            class="size-3.5 shrink-0 text-muted-foreground transition-transform duration-200"
            :class="detailsExpanded ? 'rotate-180' : ''"
          />
        </button>

        <div
          v-if="!collapsibleDetails || detailsExpanded"
          :class="collapsibleDetails ? 'space-y-3.5 border-t border-border/30 p-2.5' : 'space-y-4'"
        >
          <section
            v-if="visibleResolutions.length"
            class="space-y-2"
            :aria-label="t('gallery.toolbar.dimensionFilter.resolution')"
          >
            <div class="flex min-h-5 items-center justify-between gap-2">
              <h3 class="font-medium" :class="collapsibleDetails ? 'text-xs' : 'text-sm'">
                {{ t('gallery.toolbar.dimensionFilter.resolution') }}
              </h3>
              <button
                v-if="resolutionTiers?.length"
                type="button"
                class="rounded text-xs text-muted-foreground hover:text-foreground focus-visible:outline-2 focus-visible:outline-ring"
                :aria-label="t('gallery.toolbar.dimensionFilter.clearResolution')"
                @click="emit('update:resolutionTiers', undefined)"
              >
                {{ t('gallery.toolbar.dimensionFilter.clear') }}
              </button>
            </div>
            <div
              :class="
                collapsibleDetails
                  ? 'grid grid-cols-[repeat(auto-fill,minmax(4.25rem,1fr))] gap-1.5'
                  : 'flex flex-wrap gap-1.5'
              "
            >
              <button
                v-for="tier in visibleResolutions"
                :key="tier.id"
                type="button"
                role="checkbox"
                :aria-checked="resolutionTiers?.includes(tier.id) ?? false"
                class="inline-flex h-7.5 shrink-0 items-center justify-center rounded-sm border px-1.5 text-xs font-medium whitespace-nowrap transition-colors focus-visible:outline-2 focus-visible:outline-ring"
                :class="[
                  collapsibleDetails ? 'w-full' : 'w-17',
                  resolutionTiers?.includes(tier.id)
                    ? availableResolutions.has(tier.id)
                      ? 'border-primary/30 bg-sidebar-accent text-sidebar-accent-foreground'
                      : 'border-dashed border-primary/40 bg-sidebar-accent/70 text-sidebar-accent-foreground/85'
                    : 'border-border/40 text-sidebar-foreground hover:bg-sidebar-hover',
                ]"
                @click="toggleResolution(tier.id)"
              >
                <span class="font-tnum leading-none">{{ tier.label }}</span>
              </button>
            </div>
          </section>

          <section
            v-if="visibleGroups.length"
            class="space-y-2"
            :aria-label="t('gallery.toolbar.dimensionFilter.aspectRatio')"
          >
            <div class="flex min-h-5 items-center justify-between gap-2">
              <h3 class="font-medium" :class="collapsibleDetails ? 'text-xs' : 'text-sm'">
                {{ t('gallery.toolbar.dimensionFilter.aspectRatio') }}
              </h3>
              <button
                v-if="aspectRatios?.length"
                type="button"
                class="rounded text-xs text-muted-foreground hover:text-foreground focus-visible:outline-2 focus-visible:outline-ring"
                :aria-label="t('gallery.toolbar.dimensionFilter.clearAspectRatio')"
                @click="emit('update:aspectRatios', undefined)"
              >
                {{ t('gallery.toolbar.dimensionFilter.clear') }}
              </button>
            </div>
            <div class="space-y-3">
              <div v-for="group in visibleGroups" :key="group.id" class="space-y-1.5">
                <button
                  type="button"
                  role="checkbox"
                  :aria-checked="
                    groupState(group.ratios) === 'indeterminate'
                      ? 'mixed'
                      : groupState(group.ratios) === true
                  "
                  class="flex min-h-6 w-fit cursor-pointer items-center rounded text-xs transition-colors focus-visible:outline-2 focus-visible:outline-ring"
                  :class="
                    groupState(group.ratios) !== false
                      ? 'text-primary hover:text-primary/80'
                      : 'text-muted-foreground hover:text-foreground'
                  "
                  @click="toggleGroup(group.ratios)"
                >
                  {{ t(`gallery.toolbar.dimensionFilter.${group.id}`) }}
                </button>
                <div
                  :class="
                    collapsibleDetails
                      ? 'grid grid-cols-[repeat(auto-fill,minmax(4.25rem,1fr))] gap-1.5'
                      : 'flex flex-wrap gap-1.5'
                  "
                  :aria-label="t(`gallery.toolbar.dimensionFilter.${group.id}`)"
                >
                  <button
                    v-for="ratio in group.ratios"
                    :key="ratio"
                    type="button"
                    role="checkbox"
                    :aria-checked="aspectRatios?.includes(ratio) ?? false"
                    class="grid h-7.5 shrink-0 grid-cols-[1rem_minmax(0,1fr)] items-center gap-1 rounded-sm border px-1.5 text-xs whitespace-nowrap transition-colors focus-visible:outline-2 focus-visible:outline-ring"
                    :class="[
                      collapsibleDetails ? 'w-full' : 'w-17',
                      aspectRatios?.includes(ratio)
                        ? availableRatios.has(ratio)
                          ? 'border-primary/30 bg-sidebar-accent text-sidebar-accent-foreground'
                          : 'border-dashed border-primary/40 bg-sidebar-accent/70 text-sidebar-accent-foreground/85'
                        : 'border-border/40 text-sidebar-foreground hover:bg-sidebar-hover',
                    ]"
                    @click="toggleRatio(ratio)"
                  >
                    <svg viewBox="0 0 16 16" class="size-4" aria-hidden="true">
                      <rect
                        v-bind="ratioFrame(ratio)"
                        rx="1"
                        fill="none"
                        stroke="currentColor"
                        stroke-width="1"
                      />
                    </svg>
                    <span class="font-tnum text-left leading-none">{{ ratio }}</span>
                  </button>
                </div>
              </div>
            </div>
          </section>
        </div>
      </div>
    </div>
  </div>
</template>
