import { computed, ref, watch } from 'vue'
import { useI18n } from '@/composables/useI18n'
import { useGalleryStore } from '../store'
import { findMatchingDatePreset, getDatePresets, type DatePresetId } from '../dateFilters'
import { toDimensionFilterScope } from '../queryFilters'
import { useGalleryData } from './useGalleryData'
import type { AssetFilter, AspectRatioId, ResolutionTierId, AssetType, ReviewFlag } from '../types'

export const COLOR_DISTANCE_MIN = 1
export const COLOR_DISTANCE_MAX = 60
export const COLOR_DISTANCE_DEFAULT = 18
export const GALLERY_FILTER_STARS = [1, 2, 3, 4, 5] as const

function normalizeRatings(ratings?: number[]): number[] {
  return [...new Set(ratings ?? [])]
    .filter((rating) => Number.isInteger(rating) && rating >= 0 && rating <= 5)
    .sort((a, b) => b - a)
}

export function useGalleryFilterControls() {
  const { t, locale } = useI18n()
  const store = useGalleryStore()
  const galleryData = useGalleryData()

  const filter = computed(() => store.filter)
  const searchQuery = computed(() => filter.value.searchQuery || '')
  const activeColorHex = computed(() => filter.value.colorHex)
  const activeColorDistance = computed(
    () =>
      (filter.value as AssetFilter & { colorDistance?: number }).colorDistance ??
      COLOR_DISTANCE_DEFAULT
  )
  const activeDateFrom = computed(() => filter.value.createdAtFrom)
  const activeDateTo = computed(() => filter.value.createdAtTo)
  const selectedRatings = computed(() => normalizeRatings(filter.value.ratings))

  const colorPopoverOpen = ref(false)
  const draftColorHex = ref(activeColorHex.value || '#FFFFFF')
  const draftColorDistance = ref(activeColorDistance.value)
  const draftColorSimilaritySorting = ref(store.sortBy === 'colorSimilarity')
  const datePopoverOpen = ref(false)
  const preferredDatePresetId = ref<DatePresetId | null>(null)

  const hasDimensionFilters = computed(
    () =>
      (filter.value.aspectRatios?.length ?? 0) > 0 ||
      (filter.value.resolutionTiers?.length ?? 0) > 0
  )
  const browseScopeKey = computed(() =>
    JSON.stringify(toDimensionFilterScope(filter.value, store.includeSubfolders))
  )
  const dimensionOptions = computed(() =>
    store.dimensionOptionsScope === browseScopeKey.value ? store.dimensionOptions : null
  )
  const dimensionOptionsError = computed(() =>
    store.dimensionOptionsScope === browseScopeKey.value ? store.dimensionOptionsError : null
  )
  const dimensionOptionsLoading = computed(
    () => dimensionOptions.value === null && dimensionOptionsError.value === null
  )
  const dateFilterBuckets = computed(() =>
    store.dateFilterBucketsScope === browseScopeKey.value ? store.dateFilterBuckets : null
  )
  const dateFilterBucketsError = computed(() =>
    store.dateFilterBucketsScope === browseScopeKey.value ? store.dateFilterBucketsError : null
  )
  const dateFilterBucketsLoading = computed(
    () => dateFilterBuckets.value === null && dateFilterBucketsError.value === null
  )

  const hasActiveDateFilter = computed(
    () => activeDateFrom.value !== undefined || activeDateTo.value !== undefined
  )
  const activeFilterCount = computed(() => {
    return [
      Boolean(searchQuery.value),
      hasActiveDateFilter.value,
      filter.value.type !== undefined,
      hasDimensionFilters.value,
      selectedRatings.value.length > 0,
      filter.value.reviewFlag !== undefined,
      Boolean(filter.value.colorHex),
    ].filter(Boolean).length
  })
  const hasAttributeFilters = computed(() => activeFilterCount.value > 0)

  const typeFilterLabel = computed(() => getTypeLabel(filter.value.type))
  const ratingFilterLabel = computed(() => getRatingLabel(selectedRatings.value))
  const reviewFlagFilterLabel = computed(() => getReviewFlagLabel(filter.value.reviewFlag))

  const activeDatePreset = computed(() => {
    if (!hasActiveDateFilter.value) {
      return null
    }
    return findMatchingDatePreset(
      getDatePresets(locale.value),
      activeDateFrom.value,
      activeDateTo.value,
      preferredDatePresetId.value
    )
  })
  const activeDatePresetId = computed(() => activeDatePreset.value?.id ?? null)
  const dateFilterLabel = computed(() => {
    if (activeDatePreset.value) {
      return t(activeDatePreset.value.i18nKey)
    }
    return getDateFilterLabel(activeDateFrom.value, activeDateTo.value)
  })

  function syncFilterDrafts() {
    draftColorHex.value = activeColorHex.value || '#FFFFFF'
    draftColorDistance.value = activeColorDistance.value
    draftColorSimilaritySorting.value = store.sortBy === 'colorSimilarity'
  }

  watch(colorPopoverOpen, (open) => {
    if (open) {
      syncFilterDrafts()
    }
  })

  function getTypeLabel(type?: AssetType): string {
    if (type === 'photo') return t('gallery.toolbar.filter.type.photo')
    if (type === 'video') return t('gallery.toolbar.filter.type.video')
    return t('gallery.toolbar.filters.fileType')
  }

  function getRatingLabel(ratings: number[]): string {
    if (ratings.length === 0) return t('gallery.toolbar.filters.rating')
    if (ratings.length === 1) {
      const rating = ratings[0]
      if (rating === 0) return t('gallery.toolbar.filter.rating.unrated')
      return t('gallery.toolbar.filters.ratingValue', { rating })
    }

    const positiveRatings = ratings.filter((rating) => rating > 0)
    const includesUnrated = ratings.includes(0)
    const maxRating = positiveRatings[0]
    const minRating = positiveRatings[positiveRatings.length - 1]
    const isContinuous =
      !includesUnrated &&
      positiveRatings.length === ratings.length &&
      maxRating !== undefined &&
      minRating !== undefined &&
      maxRating - minRating === positiveRatings.length - 1

    if (isContinuous) {
      return t('gallery.toolbar.filters.ratingRange', { min: minRating, max: maxRating })
    }

    return t('gallery.toolbar.filters.ratingCount', { count: ratings.length })
  }

  function getReviewFlagLabel(reviewFlag?: ReviewFlag): string {
    if (reviewFlag === 'none') return t('gallery.toolbar.filter.flag.none')
    if (reviewFlag === 'rejected') return t('gallery.toolbar.filter.flag.rejected')
    return t('gallery.toolbar.filters.reviewFlag')
  }

  function formatDateMillis(value?: number, exclusiveEnd = false): string {
    if (value === undefined) return ''

    const date = new Date(exclusiveEnd ? value - 1 : value)
    if (!Number.isFinite(date.getTime())) return ''

    return new Intl.DateTimeFormat(locale.value, {
      year: 'numeric',
      month: '2-digit',
      day: '2-digit',
    }).format(date)
  }

  function getDateFilterLabel(from?: number, to?: number): string {
    if (from === undefined && to === undefined) {
      return t('gallery.toolbar.filters.date')
    }

    const fromLabel = formatDateMillis(from)
    const toLabel = formatDateMillis(to, true)
    if (fromLabel && toLabel && fromLabel === toLabel) {
      return fromLabel
    }
    if (fromLabel && toLabel) {
      return t('gallery.toolbar.dateFilter.rangeLabel', { from: fromLabel, to: toLabel })
    }
    if (fromLabel) {
      return t('gallery.toolbar.dateFilter.fromLabel', { from: fromLabel })
    }
    return t('gallery.toolbar.dateFilter.toLabel', { to: toLabel })
  }

  function setDateFilterRange(payload: {
    createdAtFrom?: number
    createdAtTo?: number
    presetId?: DatePresetId | null
  }) {
    preferredDatePresetId.value = payload.presetId ?? null
    store.setFilter({
      createdAtFrom: payload.createdAtFrom,
      createdAtTo: payload.createdAtTo,
    })
  }

  function clearDateFilter(event?: Event) {
    event?.preventDefault()
    event?.stopPropagation()
    preferredDatePresetId.value = null
    store.setFilter({ createdAtFrom: undefined, createdAtTo: undefined })
    datePopoverOpen.value = false
  }

  function retryDimensionOptions() {
    void galleryData.refreshDimensionOptions(true)
  }

  function retryDateFilterBuckets() {
    void galleryData.refreshDateFilterBuckets(true)
  }

  function keepDatePopoverForCalendarSelect(event: CustomEvent<{ originalEvent?: Event }>) {
    const originalEvent = event.detail?.originalEvent
    const target = originalEvent?.target ?? event.target
    if (!(target instanceof Element)) return

    if (target.closest('[data-range-calendar-jump="true"]')) {
      event.preventDefault()
    }
  }

  function updateSearchQuery(query: string | number) {
    store.setFilter({ searchQuery: String(query).trim() || undefined })
  }

  function clearSearch() {
    store.setFilter({ searchQuery: undefined })
  }

  function clearSearchFromTrigger(event: Event) {
    event.preventDefault()
    event.stopPropagation()
    clearSearch()
  }

  function onTypeFilterChange(value: string | number | bigint | Record<string, any> | null) {
    const stringValue = String(value || 'all')
    const type = stringValue === 'all' ? undefined : (stringValue as AssetType)
    store.setFilter({ type })
  }

  function clearTypeFilter(event?: Event) {
    event?.preventDefault()
    event?.stopPropagation()
    store.setFilter({ type: undefined })
  }

  function setAspectRatios(aspectRatios: AspectRatioId[] | undefined) {
    store.setFilter({ aspectRatios })
  }

  function setResolutionTiers(resolutionTiers: ResolutionTierId[] | undefined) {
    store.setFilter({ resolutionTiers })
  }

  function clearDimensionFilters(event?: Event) {
    event?.preventDefault()
    event?.stopPropagation()
    store.setFilter({ aspectRatios: undefined, resolutionTiers: undefined })
  }

  function onReviewFlagChange(value: string | number | bigint | Record<string, any> | null) {
    const stringValue = String(value || 'all')
    store.setFilter({ reviewFlag: stringValue === 'all' ? undefined : (stringValue as ReviewFlag) })
  }

  function clearReviewFlagFilter(event?: Event) {
    event?.preventDefault()
    event?.stopPropagation()
    store.setFilter({ reviewFlag: undefined })
  }

  function isRatingSelected(value: number): boolean {
    return selectedRatings.value.includes(value)
  }

  function setRatingFilters(values: number[]) {
    const ratings = normalizeRatings(values)
    store.setFilter({ ratings: ratings.length > 0 ? ratings : undefined })
  }

  function toggleRatingFilter(value: number) {
    const current = selectedRatings.value
    if (current.includes(value)) {
      setRatingFilters(current.filter((rating) => rating !== value))
      return
    }

    setRatingFilters([...current, value])
  }

  function clearRatingFilter(event?: Event) {
    event?.preventDefault()
    event?.stopPropagation()
    store.setFilter({ ratings: undefined })
  }

  function applyColorFilter() {
    store.setFilter({ colorHex: draftColorHex.value, colorDistance: draftColorDistance.value })
    store.setColorSimilaritySorting(draftColorSimilaritySorting.value)
  }

  function clearColorFilter(event?: Event) {
    event?.preventDefault()
    event?.stopPropagation()
    store.setFilter({ colorHex: undefined, colorDistance: undefined })
    draftColorHex.value = '#FFFFFF'
    draftColorDistance.value = COLOR_DISTANCE_DEFAULT
    draftColorSimilaritySorting.value = false
    colorPopoverOpen.value = false
  }

  function onColorDistanceChange(value: number[] | undefined) {
    if (value && value.length > 0 && value[0] !== undefined) {
      draftColorDistance.value = value[0]
    }
  }

  function clearAttributeFilters() {
    store.setFilter({
      searchQuery: undefined,
      createdAtFrom: undefined,
      createdAtTo: undefined,
      type: undefined,
      aspectRatios: undefined,
      resolutionTiers: undefined,
      ratings: undefined,
      reviewFlag: undefined,
      colorHex: undefined,
      colorDistance: undefined,
    })
    draftColorHex.value = '#FFFFFF'
    draftColorDistance.value = COLOR_DISTANCE_DEFAULT
    draftColorSimilaritySorting.value = false
    preferredDatePresetId.value = null
  }

  return {
    filter,
    searchQuery,
    activeColorHex,
    activeColorDistance,
    activeDateFrom,
    activeDateTo,
    hasActiveDateFilter,
    activeDatePresetId,
    dateFilterLabel,
    dateFilterBuckets,
    dateFilterBucketsError,
    dateFilterBucketsLoading,
    retryDateFilterBuckets,
    selectedRatings,
    typeFilterLabel,
    hasDimensionFilters,
    dimensionOptions,
    dimensionOptionsError,
    dimensionOptionsLoading,
    retryDimensionOptions,
    ratingFilterLabel,
    reviewFlagFilterLabel,
    activeFilterCount,
    hasAttributeFilters,
    colorPopoverOpen,
    draftColorHex,
    draftColorDistance,
    draftColorSimilaritySorting,
    datePopoverOpen,
    syncFilterDrafts,
    setDateFilterRange,
    clearDateFilter,
    keepDatePopoverForCalendarSelect,
    updateSearchQuery,
    clearSearch,
    clearSearchFromTrigger,
    onTypeFilterChange,
    clearTypeFilter,
    setAspectRatios,
    setResolutionTiers,
    clearDimensionFilters,
    onReviewFlagChange,
    clearReviewFlagFilter,
    isRatingSelected,
    toggleRatingFilter,
    clearRatingFilter,
    applyColorFilter,
    clearColorFilter,
    onColorDistanceChange,
    clearAttributeFilters,
    COLOR_DISTANCE_MIN,
    COLOR_DISTANCE_MAX,
    COLOR_DISTANCE_DEFAULT,
    STARS: GALLERY_FILTER_STARS,
  }
}
