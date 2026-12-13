<script setup lang="ts">
import { computed, shallowRef } from 'vue'
import {
  CalendarDate,
  getLocalTimeZone,
  isSameDay,
  isToday,
  startOfWeek,
} from '@internationalized/date'
import { ChevronLeft, ChevronRight } from '@lucide/vue'
import {
  Select,
  SelectContent,
  SelectItem,
  SelectTrigger,
  SelectValue,
} from '@/components/ui/select'
import { toCalendarDateKey } from '../../dateFilters'

const props = defineProps<{
  startDate?: CalendarDate
  endDate?: CalendarDate
  activeField: 'start' | 'end' | null
  visibleMonth: CalendarDate
  locale: string
  minYear: number
  maxYear: number
  dateCounts: ReadonlyMap<string, number> | null
  dayTitle?: (day: CalendarDate) => string
}>()

const emit = defineEmits<{
  'select-day': [day: CalendarDate]
  'update:visibleMonth': [month: CalendarDate]
}>()

const localTimeZone = getLocalTimeZone()
const hoveredDay = shallowRef<CalendarDate | null>(null)

const monthStart = computed(
  () => new CalendarDate(props.visibleMonth.year, props.visibleMonth.month, 1)
)

const yearOptions = computed(() => {
  const startYear = Math.min(props.minYear, props.maxYear, monthStart.value.year)
  const endYear = Math.max(props.minYear, props.maxYear, monthStart.value.year)
  return Array.from({ length: endYear - startYear + 1 }, (_, index) => startYear + index)
})

const monthOptions = computed(() => {
  const formatter = new Intl.DateTimeFormat(props.locale, { month: 'short' })
  return Array.from({ length: 12 }, (_, index) => ({
    value: String(index + 1),
    label: formatter.format(new Date(2024, index, 1)),
  }))
})

const selectedYear = computed(() => String(monthStart.value.year))
const selectedMonth = computed(() => String(monthStart.value.month))

const gridStart = computed(() => startOfWeek(monthStart.value, props.locale))

const weekDays = computed(() => {
  const formatter = new Intl.DateTimeFormat(props.locale, { weekday: 'narrow' })
  return Array.from({ length: 7 }, (_, index) => {
    const day = gridStart.value.add({ days: index })
    return formatter.format(new Date(day.year, day.month - 1, day.day))
  })
})

// 固定 6 行网格，翻月时高度恒定不抖动。
const calendarRows = computed(() => {
  const rows: CalendarDate[][] = []
  for (let week = 0; week < 6; week += 1) {
    const row: CalendarDate[] = []
    for (let offset = 0; offset < 7; offset += 1) {
      row.push(gridStart.value.add({ days: week * 7 + offset }))
    }
    rows.push(row)
  }
  return rows
})

const previewRange = computed<{ start: CalendarDate; end: CalendarDate } | null>(() => {
  const hovered = hoveredDay.value
  if (!hovered) {
    return null
  }

  if (props.activeField === 'end' && props.startDate) {
    return props.startDate.compare(hovered) <= 0
      ? { start: props.startDate, end: hovered }
      : { start: hovered, end: props.startDate }
  }

  if (props.activeField === 'start' && props.endDate) {
    return hovered.compare(props.endDate) <= 0
      ? { start: hovered, end: props.endDate }
      : { start: props.endDate, end: hovered }
  }

  return null
})

function goToPreviousMonth() {
  emit('update:visibleMonth', monthStart.value.subtract({ months: 1 }))
}

function goToNextMonth() {
  emit('update:visibleMonth', monthStart.value.add({ months: 1 }))
}

function changeVisibleYear(value: string | number | bigint | Record<string, any> | null) {
  const year = Number(String(value ?? ''))
  if (!Number.isInteger(year)) {
    return
  }
  emit('update:visibleMonth', new CalendarDate(year, monthStart.value.month, 1))
}

function changeVisibleMonth(value: string | number | bigint | Record<string, any> | null) {
  const month = Number(String(value ?? ''))
  if (!Number.isInteger(month)) {
    return
  }
  emit('update:visibleMonth', new CalendarDate(monthStart.value.year, month, 1))
}

function isOutsideMonth(day: CalendarDate): boolean {
  return day.month !== monthStart.value.month || day.year !== monthStart.value.year
}

function isDayStart(day: CalendarDate): boolean {
  return Boolean(props.startDate && isSameDay(day, props.startDate))
}

function isDayEnd(day: CalendarDate): boolean {
  return Boolean(props.endDate && isSameDay(day, props.endDate))
}

function isDayEndpoint(day: CalendarDate): boolean {
  return isDayStart(day) || isDayEnd(day)
}

function isInCommittedRange(day: CalendarDate): boolean {
  if (!props.startDate || !props.endDate) {
    return false
  }
  return day.compare(props.startDate) >= 0 && day.compare(props.endDate) <= 0
}

function isInPreviewRange(day: CalendarDate): boolean {
  const range = previewRange.value
  if (!range) {
    return false
  }
  return day.compare(range.start) >= 0 && day.compare(range.end) <= 0
}

function isPreviewStart(day: CalendarDate): boolean {
  return Boolean(previewRange.value && isSameDay(day, previewRange.value.start))
}

function isPreviewEnd(day: CalendarDate): boolean {
  return Boolean(previewRange.value && isSameDay(day, previewRange.value.end))
}

function isDayToday(day: CalendarDate): boolean {
  return isToday(day, localTimeZone)
}

function getDayCount(day: CalendarDate): number {
  return props.dateCounts?.get(toCalendarDateKey(day)) ?? 0
}

function getCellBandClass(day: CalendarDate, colIndex: number): string[] {
  const classes: string[] = ['relative flex-1 p-0 text-center']

  const inCommitted = isInCommittedRange(day)
  const inPreview = !inCommitted && isInPreviewRange(day)
  const isSingleCommitted = isDayStart(day) && isDayEnd(day)

  if (inCommitted && !isSingleCommitted) {
    classes.push('bg-accent')
    if (isDayStart(day) || colIndex === 0) {
      classes.push('rounded-l-md')
    }
    if (isDayEnd(day) || colIndex === 6) {
      classes.push('rounded-r-md')
    }
  } else if (inPreview) {
    classes.push('bg-accent/55')
    if (isPreviewStart(day) || colIndex === 0) {
      classes.push('rounded-l-md')
    }
    if (isPreviewEnd(day) || colIndex === 6) {
      classes.push('rounded-r-md')
    }
  }

  return classes
}

function getDayButtonClass(day: CalendarDate): string[] {
  const outside = isOutsideMonth(day)
  const endpoint = isDayEndpoint(day)
  const inCommitted = isInCommittedRange(day)
  const todayFlag = isDayToday(day)
  const hasCounts = props.dateCounts !== null
  const count = getDayCount(day)

  const classes: string[] = [
    'relative inline-flex h-8 w-full items-center justify-center rounded-md p-0 text-xs transition-colors select-none outline-none focus-visible:ring-2 focus-visible:ring-ring',
  ]

  if (endpoint) {
    classes.push('bg-primary font-medium text-primary-foreground hover:bg-primary/90')
  } else if (inCommitted) {
    classes.push(
      'font-medium text-accent-foreground hover:bg-accent/80',
      outside ? 'opacity-65' : ''
    )
  } else if (outside) {
    classes.push('font-normal text-muted-foreground/40 hover:bg-accent/60 hover:text-foreground')
  } else if (hasCounts && count === 0) {
    classes.push('font-normal text-muted-foreground/45 hover:bg-accent/60 hover:text-foreground')
  } else {
    classes.push('font-medium text-foreground hover:bg-accent/70 hover:text-accent-foreground')
  }

  if (todayFlag && !endpoint) {
    classes.push('ring-1 ring-inset ring-primary/50', inCommitted ? '' : 'bg-accent/70')
  }

  return classes
}
</script>

<template>
  <div data-date-filter-calendar="true" class="w-full select-none">
    <div class="mb-2 flex h-8 items-center justify-between gap-2">
      <button
        type="button"
        class="inline-flex size-7 items-center justify-center rounded-md border border-input bg-transparent text-foreground opacity-60 transition-colors hover:bg-accent hover:text-accent-foreground hover:opacity-100 focus-visible:ring-2 focus-visible:ring-ring"
        @mousedown.prevent
        @click="goToPreviousMonth"
      >
        <ChevronLeft class="size-4" />
      </button>

      <div class="flex min-w-0 items-center gap-1.5">
        <Select :model-value="selectedYear" @update:model-value="changeVisibleYear">
          <SelectTrigger
            data-range-calendar-jump="true"
            data-date-filter-calendar="true"
            size="sm"
            class="h-7 min-w-18 px-2 text-xs"
          >
            <SelectValue />
          </SelectTrigger>
          <SelectContent
            data-range-calendar-jump="true"
            data-date-filter-calendar="true"
            class="max-h-72"
          >
            <SelectItem v-for="year in yearOptions" :key="year" :value="String(year)">
              {{ year }}
            </SelectItem>
          </SelectContent>
        </Select>

        <Select :model-value="selectedMonth" @update:model-value="changeVisibleMonth">
          <SelectTrigger
            data-range-calendar-jump="true"
            data-date-filter-calendar="true"
            size="sm"
            class="h-7 min-w-18 px-2 text-xs"
          >
            <SelectValue />
          </SelectTrigger>
          <SelectContent
            data-range-calendar-jump="true"
            data-date-filter-calendar="true"
            class="max-h-72"
          >
            <SelectItem
              v-for="monthOption in monthOptions"
              :key="monthOption.value"
              :value="monthOption.value"
            >
              {{ monthOption.label }}
            </SelectItem>
          </SelectContent>
        </Select>
      </div>

      <button
        type="button"
        class="inline-flex size-7 items-center justify-center rounded-md border border-input bg-transparent text-foreground opacity-60 transition-colors hover:bg-accent hover:text-accent-foreground hover:opacity-100 focus-visible:ring-2 focus-visible:ring-ring"
        @mousedown.prevent
        @click="goToNextMonth"
      >
        <ChevronRight class="size-4" />
      </button>
    </div>

    <div class="w-full" @mouseleave="hoveredDay = null">
      <div class="flex w-full">
        <div
          v-for="(label, index) in weekDays"
          :key="`weekday-${index}`"
          class="flex-1 py-1 text-center text-[0.75rem] font-normal text-muted-foreground"
        >
          {{ label }}
        </div>
      </div>

      <div class="space-y-1">
        <div
          v-for="(weekDates, rowIndex) in calendarRows"
          :key="`week-${rowIndex}`"
          class="flex w-full"
        >
          <div
            v-for="(day, colIndex) in weekDates"
            :key="toCalendarDateKey(day)"
            :class="getCellBandClass(day, colIndex)"
          >
            <button
              type="button"
              :title="dayTitle ? dayTitle(day) : toCalendarDateKey(day)"
              :aria-pressed="isDayEndpoint(day) || undefined"
              :class="getDayButtonClass(day)"
              @mousedown.prevent
              @mouseenter="hoveredDay = day"
              @click="emit('select-day', day)"
            >
              <span>{{ day.day }}</span>
              <span
                v-if="dateCounts !== null && !isOutsideMonth(day) && getDayCount(day) > 0"
                class="pointer-events-none absolute bottom-0.5 left-1/2 size-1 -translate-x-1/2 rounded-full"
                :class="isDayEndpoint(day) ? 'bg-primary-foreground/85' : 'bg-primary/70'"
                aria-hidden="true"
              />
            </button>
          </div>
        </div>
      </div>
    </div>
  </div>
</template>
