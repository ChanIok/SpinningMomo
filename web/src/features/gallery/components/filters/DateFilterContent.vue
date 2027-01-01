<script setup lang="ts">
import { computed, ref, shallowRef, watch, type ComponentPublicInstance } from 'vue'
import { CalendarDate } from '@internationalized/date'
import { Input } from '@/components/ui/input'
import { useI18n } from '@/composables/useI18n'
import type { TimelineBucket } from '../../types'
import {
  buildDateCountMap,
  calendarDateToExclusiveEndMillis,
  calendarDateToLocalStartMillis,
  countAssetsInDateRange,
  deriveCalendarYearBounds,
  formatCalendarDateIso,
  getDatePresets,
  getTodayCalendarDate,
  millisToCalendarDate,
  parseDateInput,
  toCalendarDateKey,
  type DatePresetId,
  type DatePresetOption,
} from '../../dateFilters'
import DateRangeCalendar from './DateRangeCalendar.vue'

export interface DateFilterRangeUpdate {
  createdAtFrom?: number
  createdAtTo?: number
  presetId?: DatePresetId | null
}

type DateField = 'start' | 'end'

const props = withDefaults(
  defineProps<{
    createdAtFrom?: number
    createdAtTo?: number
    activePresetId?: DatePresetId | null
    buckets: readonly TimelineBucket[] | null
    loading: boolean
    error: string | null
    embedded?: boolean
  }>(),
  {
    activePresetId: null,
    embedded: false,
  }
)

const emit = defineEmits<{
  'update:range': [payload: DateFilterRangeUpdate]
  retry: []
}>()

const { t, locale } = useI18n()

const startInputRef = ref<ComponentPublicInstance | null>(null)
const endInputRef = ref<ComponentPublicInstance | null>(null)

const todayDate = computed(() => getTodayCalendarDate())
const presets = computed(() => getDatePresets(locale.value, todayDate.value))
const dateCountMap = computed(() => (props.buckets ? buildDateCountMap(props.buckets) : null))

const presetItems = computed(() =>
  presets.value.map((preset) => ({
    ...preset,
    label: t(preset.i18nKey),
    count: props.buckets ? countAssetsInDateRange(props.buckets, preset.start, preset.end) : null,
  }))
)

const activeStartDate = computed(() => millisToCalendarDate(props.createdAtFrom))
const activeEndDate = computed(() => millisToCalendarDate(props.createdAtTo, true))
const hasActiveFilter = computed(
  () => props.createdAtFrom !== undefined || props.createdAtTo !== undefined
)

function toMonthStart(date: CalendarDate): CalendarDate {
  return new CalendarDate(date.year, date.month, 1)
}

const draftStart = shallowRef<CalendarDate | undefined>(activeStartDate.value)
const draftEnd = shallowRef<CalendarDate | undefined>(activeEndDate.value)
const startText = ref(formatCalendarDateIso(activeStartDate.value))
const endText = ref(formatCalendarDateIso(activeEndDate.value))
const activeField = ref<DateField | null>(null)
const visibleMonth = shallowRef<CalendarDate>(
  toMonthStart(activeEndDate.value ?? activeStartDate.value ?? todayDate.value)
)
let suppressNextBlur = false
let endFieldAutoAdvanced = false

const hasDraftValue = computed(
  () =>
    draftStart.value !== undefined ||
    draftEnd.value !== undefined ||
    startText.value.trim().length > 0 ||
    endText.value.trim().length > 0
)

const yearBounds = computed(() => {
  const extraYears = [todayDate.value.year, visibleMonth.value.year]
  if (draftStart.value) extraYears.push(draftStart.value.year)
  if (draftEnd.value) extraYears.push(draftEnd.value.year)
  return deriveCalendarYearBounds(props.buckets, extraYears)
})

function getInputEl(instance: ComponentPublicInstance | null): HTMLInputElement | null {
  return instance?.$el instanceof HTMLInputElement ? instance.$el : null
}

function isFieldDomFocused(field: DateField): boolean {
  const el = getInputEl(field === 'start' ? startInputRef.value : endInputRef.value)
  return Boolean(el && document.activeElement === el)
}

function blurInputsSilently() {
  suppressNextBlur = true
  try {
    getInputEl(startInputRef.value)?.blur()
    getInputEl(endInputRef.value)?.blur()
  } finally {
    suppressNextBlur = false
  }
}

function syncFromProps(syncMonth = false) {
  draftStart.value = activeStartDate.value
  draftEnd.value = activeEndDate.value
  startText.value = formatCalendarDateIso(activeStartDate.value)
  endText.value = formatCalendarDateIso(activeEndDate.value)

  if (syncMonth) {
    activeField.value = null
    endFieldAutoAdvanced = false
    visibleMonth.value = toMonthStart(
      activeEndDate.value ?? activeStartDate.value ?? todayDate.value
    )
  }
}

watch(
  () => [props.createdAtFrom, props.createdAtTo] as const,
  () => {
    syncFromProps(false)
  },
  { immediate: true }
)

function resetDraft(syncMonth = true) {
  syncFromProps(syncMonth)
}

defineExpose({
  resetDraft,
})

function commitDraft(presetId: DatePresetId | null = null) {
  const nextFrom = draftStart.value ? calendarDateToLocalStartMillis(draftStart.value) : undefined
  const nextTo = draftEnd.value ? calendarDateToExclusiveEndMillis(draftEnd.value) : undefined

  if (nextFrom === props.createdAtFrom && nextTo === props.createdAtTo) {
    return
  }

  emit('update:range', {
    createdAtFrom: nextFrom,
    createdAtTo: nextTo,
    presetId,
  })
}

function applyStartTextToDraft(): boolean {
  const raw = startText.value.trim()
  if (!raw) {
    draftStart.value = undefined
    startText.value = ''
    return true
  }

  const parsed = parseDateInput(raw, 'start')
  if (!parsed) {
    startText.value = formatCalendarDateIso(draftStart.value)
    return false
  }

  draftStart.value = parsed
  startText.value = formatCalendarDateIso(parsed)
  visibleMonth.value = toMonthStart(parsed)

  // 开始日期晚于旧结束日期时，清空旧结束日期，交由用户继续确认终点。
  if (draftEnd.value && parsed.compare(draftEnd.value) > 0) {
    draftEnd.value = undefined
    endText.value = ''
  }

  return true
}

function applyEndTextToDraft(): boolean {
  const raw = endText.value.trim()
  if (!raw) {
    draftEnd.value = undefined
    endText.value = ''
    return true
  }

  const parsed = parseDateInput(raw, 'end')
  if (!parsed) {
    endText.value = formatCalendarDateIso(draftEnd.value)
    return false
  }

  if (draftStart.value && parsed.compare(draftStart.value) < 0) {
    draftEnd.value = draftStart.value
    draftStart.value = parsed
  } else {
    draftEnd.value = parsed
  }

  startText.value = formatCalendarDateIso(draftStart.value)
  endText.value = formatCalendarDateIso(draftEnd.value)
  if (draftEnd.value) {
    visibleMonth.value = toMonthStart(draftEnd.value)
  }

  return true
}

function focusEndField(autoAdvanced: boolean) {
  activeField.value = 'end'
  endFieldAutoAdvanced = autoAdvanced
  // 桌面端自动把 DOM 焦点移到结束日期框，既支持直接键盘续输，也能通过点击外部自然失焦提交；
  // 移动端抽屉避免点日历时意外拉起虚拟键盘。
  if (!props.embedded || isFieldDomFocused('start')) {
    getInputEl(endInputRef.value)?.focus()
  }
}

function handleFieldFocus(field: DateField) {
  activeField.value = field
  if (field === 'start') {
    endFieldAutoAdvanced = false
  }
  const target = field === 'start' ? draftStart.value : draftEnd.value
  if (target) {
    visibleMonth.value = toMonthStart(target)
  }
}

function handleEndInputMouseDown() {
  // 用户显式点击结束日期框时，标记为主动编辑终点，点选日历后保持在结束槽位便于微调。
  endFieldAutoAdvanced = false
}

function handleStartEnter() {
  if (!applyStartTextToDraft()) {
    return
  }

  // 开始日期回车后焦点衔接至结束日期，暂不触发查询，待结束日期完成或失焦再统一提交。
  focusEndField(true)
}

function handleEndEnter() {
  if (!applyEndTextToDraft()) {
    return
  }

  commitDraft()
  activeField.value = null
  endFieldAutoAdvanced = false
  blurInputsSilently()
}

function handleFieldBlur(field: DateField, event: FocusEvent) {
  if (suppressNextBlur) {
    return
  }

  const related = event.relatedTarget
  const otherEl = getInputEl(field === 'start' ? endInputRef.value : startInputRef.value)

  // 焦点在起止两个输入框之间衔接切换时，只更新草稿，不中途发请求。
  if (related && related === otherEl) {
    if (field === 'start') {
      applyStartTextToDraft()
    } else {
      applyEndTextToDraft()
    }
    return
  }

  // 焦点落到日历的年月下拉时，保持当前槽位激活，方便切月后继续点选同一端。
  if (related instanceof Element && related.closest('[data-range-calendar-jump="true"]')) {
    if (field === 'start') {
      applyStartTextToDraft()
    } else {
      applyEndTextToDraft()
    }
    activeField.value = field
    return
  }

  if (field === 'start') {
    applyStartTextToDraft()
  } else {
    applyEndTextToDraft()
  }

  commitDraft()
  activeField.value = null
  endFieldAutoAdvanced = false
}

function handlePanelMouseDown(event: MouseEvent) {
  if (activeField.value === null) {
    return
  }
  const target = event.target
  if (!(target instanceof Element)) {
    return
  }
  if (target.closest('input, button, [data-range-calendar-jump="true"]')) {
    return
  }

  // 点击面板内空白区域时，主动失焦并按当前草稿生效（含仅选了开始日期的“该日及之后”）。
  if (activeField.value === 'start') {
    applyStartTextToDraft()
  } else {
    applyEndTextToDraft()
  }
  commitDraft()
  activeField.value = null
  endFieldAutoAdvanced = false
  blurInputsSilently()
}

function handleCalendarDaySelect(day: CalendarDate) {
  const targetField: DateField = activeField.value ?? 'start'
  visibleMonth.value = toMonthStart(day)

  if (targetField === 'start') {
    draftStart.value = day
    startText.value = formatCalendarDateIso(day)

    if (draftEnd.value && day.compare(draftEnd.value) > 0) {
      draftEnd.value = undefined
      endText.value = ''
    } else if (draftEnd.value) {
      commitDraft()
    }

    focusEndField(true)
    return
  }

  // 结束日期槽位激活时，只调整结束日期，不重置已有开始日期。
  if (draftStart.value && day.compare(draftStart.value) < 0) {
    draftEnd.value = draftStart.value
    draftStart.value = day
  } else {
    draftEnd.value = day
  }

  startText.value = formatCalendarDateIso(draftStart.value)
  endText.value = formatCalendarDateIso(draftEnd.value)
  commitDraft()

  // 从开始日期自动衔接过来的两步选区在选完终点后自动收口失焦；
  // 若是用户主动点选结束日期框进入的，则保持结束槽位便于连续微调终点。
  if (endFieldAutoAdvanced || !isFieldDomFocused('end')) {
    activeField.value = null
    endFieldAutoAdvanced = false
    blurInputsSilently()
  }
}

function togglePreset(preset: DatePresetOption) {
  activeField.value = null
  endFieldAutoAdvanced = false
  blurInputsSilently()

  if (props.activePresetId === preset.id) {
    draftStart.value = undefined
    draftEnd.value = undefined
    startText.value = ''
    endText.value = ''
    emit('update:range', {
      createdAtFrom: undefined,
      createdAtTo: undefined,
      presetId: null,
    })
    return
  }

  draftStart.value = preset.start
  draftEnd.value = preset.end
  startText.value = formatCalendarDateIso(preset.start)
  endText.value = formatCalendarDateIso(preset.end)
  emit('update:range', {
    createdAtFrom: preset.fromMillis,
    createdAtTo: preset.toMillis,
    presetId: preset.id,
  })
  // 快捷窗口都围绕当前时间，切完后停留在今天所在月，避免“今年”跳回 1 月。
  visibleMonth.value = toMonthStart(todayDate.value)
}

function clearFilter() {
  activeField.value = null
  endFieldAutoAdvanced = false
  blurInputsSilently()
  draftStart.value = undefined
  draftEnd.value = undefined
  startText.value = ''
  endText.value = ''

  if (hasActiveFilter.value) {
    emit('update:range', {
      createdAtFrom: undefined,
      createdAtTo: undefined,
      presetId: null,
    })
  }
}

function handleStartInputUpdate(value: string | number) {
  startText.value = String(value)
}

function handleEndInputUpdate(value: string | number) {
  endText.value = String(value)
}

function getDayTitle(day: CalendarDate): string {
  const key = toCalendarDateKey(day)
  if (dateCountMap.value === null) {
    return key
  }
  const count = dateCountMap.value.get(key) ?? 0
  if (count <= 0) {
    return key
  }
  return t('gallery.toolbar.dateFilter.dayCountTooltip', { date: key, count })
}
</script>

<template>
  <div class="space-y-3" @mousedown="handlePanelMouseDown">
    <div v-if="!embedded" class="flex min-h-5 items-center justify-between gap-2">
      <h3 class="text-sm font-medium text-foreground">
        {{ t('gallery.toolbar.dateFilter.title') }}
      </h3>
      <button
        v-if="hasActiveFilter || hasDraftValue"
        type="button"
        class="rounded text-xs text-muted-foreground transition-colors hover:text-foreground focus-visible:outline-2 focus-visible:outline-ring"
        @mousedown.prevent
        @click="clearFilter"
      >
        {{ t('gallery.toolbar.dateFilter.clear') }}
      </button>
    </div>

    <div
      class="grid grid-cols-2 gap-1.5"
      role="group"
      :aria-label="t('gallery.toolbar.dateFilter.presetsLabel')"
    >
      <button
        v-for="preset in presetItems"
        :key="preset.id"
        type="button"
        role="checkbox"
        :aria-checked="activePresetId === preset.id"
        class="inline-flex h-8 items-center justify-between gap-2 rounded-sm border px-2.5 text-xs transition-colors focus-visible:outline-2 focus-visible:outline-ring"
        :class="
          activePresetId === preset.id
            ? 'border-primary/30 bg-sidebar-accent font-medium text-sidebar-accent-foreground'
            : preset.count === 0
              ? 'border-border/30 text-muted-foreground/60 hover:bg-sidebar-hover/60 hover:text-muted-foreground'
              : 'border-border/40 text-sidebar-foreground hover:bg-sidebar-hover'
        "
        @mousedown.prevent
        @click="togglePreset(preset)"
      >
        <span class="truncate">{{ preset.label }}</span>
        <span
          class="shrink-0 font-mono text-[11px] tabular-nums"
          :class="
            activePresetId === preset.id
              ? 'text-sidebar-accent-foreground/80'
              : preset.count === 0
                ? 'text-muted-foreground/45'
                : 'text-muted-foreground'
          "
        >
          {{ preset.count !== null ? preset.count : loading ? '…' : '—' }}
        </span>
      </button>
    </div>

    <div
      v-if="error"
      role="status"
      class="flex items-center justify-between gap-3 rounded-sm bg-muted/40 px-2.5 py-1.5 text-[11px]"
    >
      <span class="text-muted-foreground">{{ error }}</span>
      <button
        type="button"
        class="shrink-0 rounded text-foreground hover:text-primary focus-visible:outline-2 focus-visible:outline-ring"
        @mousedown.prevent
        @click="emit('retry')"
      >
        {{ t('gallery.toolbar.dateFilter.retry') }}
      </button>
    </div>

    <div class="grid grid-cols-[minmax(0,1fr)_auto_minmax(0,1fr)] items-center gap-1.5">
      <Input
        ref="startInputRef"
        :model-value="startText"
        :placeholder="t('gallery.toolbar.dateFilter.startPlaceholder')"
        :aria-label="t('gallery.toolbar.dateFilter.startDate')"
        inputmode="numeric"
        class="h-8 rounded-sm px-2 font-mono text-xs tabular-nums placeholder:font-sans placeholder:text-xs md:text-xs"
        :class="
          activeField === 'start' ? 'bg-field-focus ring-[2px] ring-ring/35 dark:ring-ring/40' : ''
        "
        @update:model-value="handleStartInputUpdate"
        @focus="handleFieldFocus('start')"
        @blur="handleFieldBlur('start', $event)"
        @keydown.enter.prevent="handleStartEnter"
      />
      <span class="text-xs text-muted-foreground/70" aria-hidden="true">–</span>
      <Input
        ref="endInputRef"
        :model-value="endText"
        :placeholder="t('gallery.toolbar.dateFilter.endPlaceholder')"
        :aria-label="t('gallery.toolbar.dateFilter.endDate')"
        inputmode="numeric"
        class="h-8 rounded-sm px-2 font-mono text-xs tabular-nums placeholder:font-sans placeholder:text-xs md:text-xs"
        :class="
          activeField === 'end' ? 'bg-field-focus ring-[2px] ring-ring/35 dark:ring-ring/40' : ''
        "
        @mousedown="handleEndInputMouseDown"
        @update:model-value="handleEndInputUpdate"
        @focus="handleFieldFocus('end')"
        @blur="handleFieldBlur('end', $event)"
        @keydown.enter.prevent="handleEndEnter"
      />
    </div>

    <DateRangeCalendar
      :start-date="draftStart"
      :end-date="draftEnd"
      :active-field="activeField"
      :visible-month="visibleMonth"
      :locale="locale"
      :min-year="yearBounds.minYear"
      :max-year="yearBounds.maxYear"
      :date-counts="dateCountMap"
      :day-title="getDayTitle"
      @select-day="handleCalendarDaySelect"
      @update:visible-month="(month) => (visibleMonth = month)"
    />
  </div>
</template>
