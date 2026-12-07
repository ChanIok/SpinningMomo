import type { Directive } from 'vue'
import { hexToHsv, hsvToHex, normalizeToHex } from '@/components/ui/color-picker/colorUtils'

const FALLBACK_PLACEHOLDER_COLOR = '#6B7280'
const MAX_COLOR_CACHE_ENTRIES = 4096

interface CachedPlaceholderColor {
  solid: string
  rgbTriplet: string
}

const placeholderColorCache = new Map<string, CachedPlaceholderColor>()

function clamp(value: number, min: number, max: number): number {
  return Math.min(max, Math.max(min, value))
}

function mixHexChannels(
  baseHex: string,
  overlayHex: string,
  ratio: number
): [number, number, number] {
  const base = normalizeToHex(baseHex, FALLBACK_PLACEHOLDER_COLOR)
  const overlay = normalizeToHex(overlayHex, '#FFFFFF')
  const weight = clamp(ratio, 0, 1)

  const r = Math.round(
    parseInt(base.slice(1, 3), 16) * (1 - weight) + parseInt(overlay.slice(1, 3), 16) * weight
  )
  const g = Math.round(
    parseInt(base.slice(3, 5), 16) * (1 - weight) + parseInt(overlay.slice(3, 5), 16) * weight
  )
  const b = Math.round(
    parseInt(base.slice(5, 7), 16) * (1 - weight) + parseInt(overlay.slice(5, 7), 16) * weight
  )
  return [r, g, b]
}

function getOrComputePlaceholderColor(hex?: string): CachedPlaceholderColor {
  const key = hex ?? ''
  const cached = placeholderColorCache.get(key)
  if (cached) {
    return cached
  }

  const normalized = normalizeToHex(key, FALLBACK_PLACEHOLDER_COLOR)
  const hsv = hexToHsv(normalized)
  const adjustedHex = hsvToHex({
    h: hsv.h,
    s: clamp(hsv.s, 18, 52),
    v: clamp(hsv.v, 38, 74),
  })
  const [r, g, b] = mixHexChannels(adjustedHex, '#FFFFFF', 0.14)
  const solid =
    `#${r.toString(16).padStart(2, '0')}${g.toString(16).padStart(2, '0')}${b.toString(16).padStart(2, '0')}`.toUpperCase()
  const entry: CachedPlaceholderColor = {
    solid,
    rgbTriplet: `${r} ${g} ${b}`,
  }

  if (placeholderColorCache.size >= MAX_COLOR_CACHE_ENTRIES) {
    placeholderColorCache.clear()
  }
  placeholderColorCache.set(key, entry)
  return entry
}

/** 返回预计算的原生 rgb() 占位色（避免 100+ 卡片实时计算 CSS color-mix）。 */
export function getCachedPlaceholderBackground(hex?: string): string {
  return `rgb(${getOrComputePlaceholderColor(hex).rgbTriplet} / var(--asset-placeholder-alpha, 0.7))`
}

export function getCachedPlaceholderSolidColor(hex?: string): string {
  return getOrComputePlaceholderColor(hex).solid
}

const thumbImgByStage = new WeakMap<HTMLElement, HTMLImageElement>()
const currentUrlByStage = new WeakMap<HTMLElement, string>()

function getThumbImg(stageEl: HTMLElement): HTMLImageElement | null {
  let img = thumbImgByStage.get(stageEl)
  if (!img) {
    const found = stageEl.querySelector<HTMLImageElement>('img[data-thumb-img]')
    if (!found) {
      return null
    }
    img = found
    thumbImgByStage.set(stageEl, img)
  }
  return img
}

function applyThumbUrl(stageEl: HTMLElement, rawUrl: string | undefined) {
  const url = rawUrl ?? ''
  if (currentUrlByStage.get(stageEl) === url) {
    return
  }

  currentUrlByStage.set(stageEl, url)
  const img = getThumbImg(stageEl)
  if (!img) {
    return
  }

  if (!url) {
    delete stageEl.dataset.thumb
    delete stageEl.dataset.thumbError
    img.onload = null
    img.onerror = null
    if (img.hasAttribute('src')) {
      img.removeAttribute('src')
    }
    return
  }

  // 若槽位上恰好已是同一张且已解码完成，直接保持亮出，零闪烁。
  if (img.getAttribute('src') === url && img.complete && img.naturalWidth > 0) {
    img.onload = null
    img.onerror = null
    stageEl.dataset.thumb = '1'
    delete stageEl.dataset.thumbError
    return
  }

  // 槽位切换到新缩略图：先隐去旧图像露出卡片主色块，再覆写 src（浏览器自动中止被覆盖的旧请求）。
  delete stageEl.dataset.thumb
  delete stageEl.dataset.thumbError

  img.onload = () => {
    if (currentUrlByStage.get(stageEl) !== url) {
      return
    }
    img.onload = null
    img.onerror = null
    stageEl.dataset.thumb = '1'
    delete stageEl.dataset.thumbError
  }

  img.onerror = () => {
    if (currentUrlByStage.get(stageEl) !== url) {
      return
    }
    img.onload = null
    img.onerror = null
    delete stageEl.dataset.thumb
    stageEl.dataset.thumbError = '1'
  }

  img.src = url

  // Blink MemoryCache 同步命中时当帧即 complete，直接亮出避免一帧闪烁。
  if (img.complete && img.naturalWidth > 0) {
    img.onload = null
    img.onerror = null
    stageEl.dataset.thumb = '1'
    delete stageEl.dataset.thumbError
  }
}

function clearThumbStage(stageEl: HTMLElement) {
  currentUrlByStage.delete(stageEl)
  const img = thumbImgByStage.get(stageEl)
  if (img) {
    img.onload = null
    img.onerror = null
    if (img.hasAttribute('src')) {
      img.removeAttribute('src')
    }
  }
  thumbImgByStage.delete(stageEl)
  delete stageEl.dataset.thumb
  delete stageEl.dataset.thumbError
}

/**
 * 零响应式缩略图指令：直接操作槽位内常驻 <img> 的 src 与 data-thumb 状态，
 * 全程不触发 Vue 重渲染，也不调用会序列化排队的 img.decode()。
 */
export const vThumb: Directive<HTMLElement, string | undefined> = {
  mounted(el, binding) {
    applyThumbUrl(el, binding.value)
  },
  updated(el, binding) {
    if (binding.value !== binding.oldValue) {
      applyThumbUrl(el, binding.value)
    }
  },
  unmounted(el) {
    clearThumbStage(el)
  },
}
