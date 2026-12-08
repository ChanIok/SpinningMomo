import { LIGHTBOX_L2_DWELL_MS, LIGHTBOX_TILE_MAX_EDGE } from '../constants'

export type LightboxPhotoPolicyMode = 'desktop' | 'mobile'
export type LightboxNavDirection = 1 | -1

export interface LightboxPhotoPolicy {
  readonly mode: LightboxPhotoPolicyMode
  /** 最大真实解码 Worker 数；严格限制并发大图解码内存峰值。 */
  readonly workerCount: number
  /** L1 视口纹理缓存的显存字节预算。 */
  readonly l1BudgetBytes: number
  /** L1 缓存最大条目数上限。 */
  readonly l1MaxEntries: number
  /** L1 目标长边分档表（升序），避免微小窗口变化反复重建缓存。 */
  readonly l1EdgeBuckets: readonly number[]
  /** 翻页前进方向预热的邻居数。 */
  readonly neighborForwardCount: number
  /** 翻页反方向保留/预热的邻居数。 */
  readonly neighborBackwardCount: number
  /** 停留多久后自动后台升格当前图至 L2；null 表示仅在放大超出 L1 时按需升格。 */
  readonly l2DwellMs: number | null
  /** 缩回适屏后是否立即释放当前图 L2（移动端释放省显存，桌面端保留供反复 Z 键切换）。 */
  readonly releaseL2OnFitReturn: boolean
}

export const DESKTOP_LIGHTBOX_PHOTO_POLICY: LightboxPhotoPolicy = {
  mode: 'desktop',
  workerCount: 2,
  l1BudgetBytes: 180 * 1024 * 1024,
  l1MaxEntries: 8,
  l1EdgeBuckets: [1920, 2560, 3840],
  neighborForwardCount: 4,
  neighborBackwardCount: 1,
  l2DwellMs: LIGHTBOX_L2_DWELL_MS,
  releaseL2OnFitReturn: false,
}

export const MOBILE_LIGHTBOX_PHOTO_POLICY: LightboxPhotoPolicy = {
  mode: 'mobile',
  workerCount: 1,
  l1BudgetBytes: 48 * 1024 * 1024,
  l1MaxEntries: 3,
  l1EdgeBuckets: [1280, 1920],
  neighborForwardCount: 1,
  neighborBackwardCount: 1,
  l2DwellMs: null,
  releaseL2OnFitReturn: true,
}

export interface PolicyEnvironment {
  isLocalAccess: boolean
  isCompactWindow: boolean
  isTouchInput: boolean
}

// 一次暗房打开会话确定策略，不因会话期间拖窄窗口而销毁显存换引擎。
export function resolveLightboxPhotoPolicy(env: PolicyEnvironment): LightboxPhotoPolicy {
  if (env.isLocalAccess && !env.isCompactWindow && !env.isTouchInput) {
    return DESKTOP_LIGHTBOX_PHOTO_POLICY
  }
  return MOBILE_LIGHTBOX_PHOTO_POLICY
}

// 按翻页方向生成邻居偏移优先级列表：优先顺方向近端，同时保留身后 1 张防回看。
export function computeDirectionAwareOffsets(
  direction: LightboxNavDirection,
  forwardCount: number,
  backwardCount: number
): number[] {
  const offsets: number[] = []
  const maxForward = Math.max(0, Math.floor(forwardCount))
  const maxBackward = Math.max(0, Math.floor(backwardCount))

  if (maxForward >= 1) offsets.push(direction * 1)
  if (maxForward >= 2) offsets.push(direction * 2)
  if (maxBackward >= 1) offsets.push(-direction * 1)

  for (let step = 3; step <= maxForward; step += 1) {
    offsets.push(direction * step)
  }
  for (let step = 2; step <= maxBackward; step += 1) {
    offsets.push(-direction * step)
  }

  return offsets
}

const BUCKET_HYSTERESIS_RATIO = 0.08

// 用视口物理长边对齐固定档位（取 max(w, h) 确保旋转 90° 不令缓存失效），并带迟滞防抖动。
export function selectL1EdgeBucket(
  viewportWidth: number,
  viewportHeight: number,
  dpr: number,
  buckets: readonly number[],
  currentBucket?: number | null
): number {
  const safeDpr = Math.max(dpr || 1, 1)
  const physicalLongEdge = Math.max(viewportWidth, viewportHeight, 1) * safeDpr
  const fallbackBucket = buckets[buckets.length - 1] ?? 2560

  let desired = fallbackBucket
  for (const bucket of buckets) {
    if (physicalLongEdge <= bucket) {
      desired = bucket
      break
    }
  }

  if (currentBucket && buckets.includes(currentBucket) && currentBucket !== desired) {
    if (desired > currentBucket) {
      // 只有明显超出当前档位 8% 以上才升档。
      if (physicalLongEdge <= currentBucket * (1 + BUCKET_HYSTERESIS_RATIO)) {
        return currentBucket
      }
    } else {
      // 降档需要低于目标档位 8% 以上，避免窗口在边界附近来回抖动。
      if (physicalLongEdge >= desired * (1 - BUCKET_HYSTERESIS_RATIO)) {
        return currentBucket
      }
    }
  }

  return desired
}

export interface L1TargetDimensions {
  width: number
  height: number
  /** 为 true 说明 L1 已达原图满分辨率且在单纹理硬件上限内，无需再安排 L2。 */
  isFullResolution: boolean
}

// 计算 L1 纹理目标尺寸：等比缩至 min(bucketEdge, maxTextureSize)，永不放大。
export function computeL1Dimensions(
  sourceWidth: number,
  sourceHeight: number,
  bucketEdge: number,
  maxTextureSize: number
): L1TargetDimensions {
  const safeMaxEdge = Math.max(1, Math.min(bucketEdge, Math.max(maxTextureSize, 1)))
  if (sourceWidth <= 0 || sourceHeight <= 0) {
    return { width: 0, height: 0, isFullResolution: false }
  }

  const longEdge = Math.max(sourceWidth, sourceHeight)
  if (longEdge <= safeMaxEdge) {
    return {
      width: sourceWidth,
      height: sourceHeight,
      isFullResolution: true,
    }
  }

  const scale = safeMaxEdge / longEdge
  const width = Math.max(1, Math.round(sourceWidth * scale))
  const height = Math.max(1, Math.round(sourceHeight * scale))
  return {
    width,
    height,
    isFullResolution: width >= sourceWidth && height >= sourceHeight,
  }
}

// 计算 L2 分块单边上限：受常量上限与当前 GPU MAX_TEXTURE_SIZE 双重约束。
export function computeEffectiveTileMaxEdge(maxTextureSize: number): number {
  return Math.max(256, Math.min(LIGHTBOX_TILE_MAX_EDGE, Math.max(maxTextureSize, 256)))
}

// 判断当前缩放倍率下，L1 清晰度是否已经不足以覆盖屏幕物理像素（留 5% 浮点容差）。
export function needsL2ForDisplayScale(
  sourceWidth: number,
  sourceHeight: number,
  l1Width: number,
  l1Height: number,
  displayScale: number,
  dpr: number
): boolean {
  if (sourceWidth <= 0 || sourceHeight <= 0 || l1Width <= 0 || l1Height <= 0) return false
  if (l1Width >= sourceWidth && l1Height >= sourceHeight) return false
  const safeDpr = Math.max(dpr || 1, 1)
  const requiredWidth = sourceWidth * displayScale * safeDpr
  const requiredHeight = sourceHeight * displayScale * safeDpr
  return requiredWidth > l1Width * 1.05 || requiredHeight > l1Height * 1.05
}

// 估算 RGBA8 纹理（含完整 mipmap 约 4/3 倍）占用的显存字节数。
export function estimateTextureBytes(
  texWidth: number,
  texHeight: number,
  hasMipmap = true
): number {
  if (texWidth <= 0 || texHeight <= 0) return 0
  return Math.ceil(texWidth * texHeight * 4 * (hasMipmap ? 4 / 3 : 1))
}
