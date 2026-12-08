import {
  CalendarDate,
  endOfMonth,
  endOfWeek,
  getLocalTimeZone,
  startOfMonth,
  startOfWeek,
  today,
} from '@internationalized/date'
import type { TimelineBucket } from './types'

export type DatePresetId =
  'today' | 'last7Days' | 'last30Days' | 'thisWeek' | 'thisMonth' | 'thisYear'

export interface DatePresetOption {
  id: DatePresetId
  i18nKey: string
  start: CalendarDate
  end: CalendarDate
  fromMillis: number
  toMillis: number
}

const DATE_YEAR_PATTERN = /^(\d{4})$/
const DATE_YEAR_MONTH_SEPARATED_PATTERN = /^(\d{4})[-/.\s](\d{1,2})$/
const DATE_YEAR_MONTH_COMPACT_PATTERN = /^(\d{4})(\d{2})$/
const DATE_SEPARATED_PATTERN = /^(\d{4})[-/.\s](\d{1,2})[-/.\s](\d{1,2})$/
const DATE_COMPACT_PATTERN = /^(\d{4})(\d{2})(\d{2})$/
const MIN_PARSABLE_YEAR = 1970
const MAX_PARSABLE_YEAR = 2100

function pad2(value: number): string {
  return String(value).padStart(2, '0')
}

export function toCalendarDateKey(date: { year: number; month: number; day: number }): string {
  return `${String(date.year).padStart(4, '0')}-${pad2(date.month)}-${pad2(date.day)}`
}

export function formatCalendarDateIso(
  date?: { year: number; month: number; day: number } | null
): string {
  return date ? toCalendarDateKey(date) : ''
}

export function calendarDateToLocalStartMillis(date: {
  year: number
  month: number
  day: number
}): number {
  return new Date(date.year, date.month - 1, date.day).getTime()
}

export function calendarDateToExclusiveEndMillis(date: {
  year: number
  month: number
  day: number
}): number {
  return new Date(date.year, date.month - 1, date.day + 1).getTime()
}

export function millisToCalendarDate(
  value?: number,
  exclusiveEnd = false
): CalendarDate | undefined {
  if (value === undefined) return undefined

  const date = new Date(exclusiveEnd ? value - 1 : value)
  if (!Number.isFinite(date.getTime())) return undefined

  return new CalendarDate(date.getFullYear(), date.getMonth() + 1, date.getDate())
}

export function getTodayCalendarDate(): CalendarDate {
  return today(getLocalTimeZone())
}

export function getDatePresets(
  locale: string,
  referenceDate: CalendarDate = getTodayCalendarDate()
): DatePresetOption[] {
  const definitions: Array<{
    id: DatePresetId
    i18nKey: string
    start: CalendarDate
    end: CalendarDate
  }> = [
    {
      id: 'today',
      i18nKey: 'gallery.toolbar.dateFilter.presets.today',
      start: referenceDate,
      end: referenceDate,
    },
    {
      id: 'last7Days',
      i18nKey: 'gallery.toolbar.dateFilter.presets.last7Days',
      start: referenceDate.subtract({ days: 6 }),
      end: referenceDate,
    },
    {
      id: 'last30Days',
      i18nKey: 'gallery.toolbar.dateFilter.presets.last30Days',
      start: referenceDate.subtract({ days: 29 }),
      end: referenceDate,
    },
    {
      id: 'thisWeek',
      i18nKey: 'gallery.toolbar.dateFilter.presets.thisWeek',
      start: startOfWeek(referenceDate, locale),
      end: endOfWeek(referenceDate, locale),
    },
    {
      id: 'thisMonth',
      i18nKey: 'gallery.toolbar.dateFilter.presets.thisMonth',
      start: startOfMonth(referenceDate),
      end: endOfMonth(referenceDate),
    },
    {
      id: 'thisYear',
      i18nKey: 'gallery.toolbar.dateFilter.presets.thisYear',
      start: new CalendarDate(referenceDate.year, 1, 1),
      end: new CalendarDate(referenceDate.year, 12, 31),
    },
  ]

  return definitions.map((item) => ({
    ...item,
    fromMillis: calendarDateToLocalStartMillis(item.start),
    toMillis: calendarDateToExclusiveEndMillis(item.end),
  }))
}

export function findMatchingDatePreset(
  presets: readonly DatePresetOption[],
  createdAtFrom?: number,
  createdAtTo?: number,
  preferredId?: DatePresetId | null
): DatePresetOption | null {
  if (createdAtFrom === undefined || createdAtTo === undefined) {
    return null
  }

  if (preferredId) {
    const preferred = presets.find(
      (preset) =>
        preset.id === preferredId &&
        preset.fromMillis === createdAtFrom &&
        preset.toMillis === createdAtTo
    )
    if (preferred) {
      return preferred
    }
  }

  return (
    presets.find(
      (preset) => preset.fromMillis === createdAtFrom && preset.toMillis === createdAtTo
    ) ?? null
  )
}

export function parseDateInput(
  raw: string,
  boundary: 'start' | 'end' = 'start'
): CalendarDate | null {
  const trimmed = raw.trim()
  if (!trimmed) {
    return null
  }

  const yearOnlyMatch = DATE_YEAR_PATTERN.exec(trimmed)
  if (yearOnlyMatch) {
    const year = Number(yearOnlyMatch[1])
    if (!Number.isInteger(year) || year < MIN_PARSABLE_YEAR || year > MAX_PARSABLE_YEAR) {
      return null
    }
    return boundary === 'end' ? new CalendarDate(year, 12, 31) : new CalendarDate(year, 1, 1)
  }

  const yearMonthMatch =
    DATE_YEAR_MONTH_SEPARATED_PATTERN.exec(trimmed) ?? DATE_YEAR_MONTH_COMPACT_PATTERN.exec(trimmed)
  if (yearMonthMatch) {
    const year = Number(yearMonthMatch[1])
    const month = Number(yearMonthMatch[2])
    if (
      !Number.isInteger(year) ||
      !Number.isInteger(month) ||
      year < MIN_PARSABLE_YEAR ||
      year > MAX_PARSABLE_YEAR ||
      month < 1 ||
      month > 12
    ) {
      return null
    }
    const firstDay = new CalendarDate(year, month, 1)
    return boundary === 'end' ? endOfMonth(firstDay) : firstDay
  }

  const match = DATE_SEPARATED_PATTERN.exec(trimmed) ?? DATE_COMPACT_PATTERN.exec(trimmed)
  if (!match) {
    return null
  }

  const year = Number(match[1])
  const month = Number(match[2])
  const day = Number(match[3])

  if (
    !Number.isInteger(year) ||
    !Number.isInteger(month) ||
    !Number.isInteger(day) ||
    year < MIN_PARSABLE_YEAR ||
    year > MAX_PARSABLE_YEAR ||
    month < 1 ||
    month > 12 ||
    day < 1 ||
    day > 31
  ) {
    return null
  }

  // 校验真实日历日，拒绝如 2026-02-30 这类溢出日期。
  const probe = new Date(year, month - 1, day)
  if (probe.getFullYear() !== year || probe.getMonth() !== month - 1 || probe.getDate() !== day) {
    return null
  }

  return new CalendarDate(year, month, day)
}

export function buildDateCountMap(buckets: readonly TimelineBucket[]): Map<string, number> {
  const map = new Map<string, number>()
  for (const bucket of buckets) {
    if (bucket.count > 0) {
      map.set(bucket.date, (map.get(bucket.date) ?? 0) + bucket.count)
    }
  }
  return map
}

export function countAssetsInDateRange(
  buckets: readonly TimelineBucket[],
  start: { year: number; month: number; day: number },
  end: { year: number; month: number; day: number }
): number {
  const startKey = toCalendarDateKey(start)
  const endKey = toCalendarDateKey(end)
  let total = 0
  for (const bucket of buckets) {
    if (bucket.date >= startKey && bucket.date <= endKey) {
      total += bucket.count
    }
  }
  return total
}

export function deriveCalendarYearBounds(
  buckets: readonly TimelineBucket[] | null,
  extraYears: number[] = []
): { minYear: number; maxYear: number } {
  const currentYear = new Date().getFullYear()
  let minYear = currentYear
  let maxYear = currentYear

  if (buckets) {
    for (const bucket of buckets) {
      if (bucket.count <= 0) continue
      const year = Number(bucket.date.slice(0, 4))
      if (Number.isInteger(year) && year >= MIN_PARSABLE_YEAR && year <= MAX_PARSABLE_YEAR) {
        if (year < minYear) minYear = year
        if (year > maxYear) maxYear = year
      }
    }
  }

  for (const year of extraYears) {
    if (Number.isInteger(year) && year >= MIN_PARSABLE_YEAR && year <= MAX_PARSABLE_YEAR) {
      if (year < minYear) minYear = year
      if (year > maxYear) maxYear = year
    }
  }

  return { minYear, maxYear }
}
