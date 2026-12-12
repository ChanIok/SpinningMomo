import { call } from '@/core/rpc'
import type { OperationResult } from '@/features/gallery/types'
import type {
  FillInfinityNikkiSameOutfitDyeCodeParams,
  InfinityNikkiDetails,
  InfinityNikkiMapConfig,
  InfinityNikkiMetadataNames,
  InfinityNikkiSameOutfitDyeCodeFillPreview,
  InfinityNikkiSameOutfitDyeCodeFillResult,
  GetInfinityNikkiMetadataNamesParams,
  GetDyeCodeAssetIdsParams,
  PhotoMapPoint,
  PreviewInfinityNikkiSameOutfitDyeCodeFillParams,
  QueryPhotoMapPointsParams,
  SetInfinityNikkiUserRecordParams,
  SetInfinityNikkiWorldRecordParams,
} from './types'

let mapConfigCache: InfinityNikkiMapConfig | null = null
let mapConfigPromise: Promise<InfinityNikkiMapConfig> | null = null

export async function queryPhotoMapPoints(
  params: QueryPhotoMapPointsParams
): Promise<PhotoMapPoint[]> {
  return call<PhotoMapPoint[]>('extensions.infinityNikki.queryPhotoMapPoints', params)
}

export async function getInfinityNikkiMapConfig(): Promise<InfinityNikkiMapConfig> {
  if (mapConfigCache) {
    return mapConfigCache
  }
  if (mapConfigPromise) {
    return mapConfigPromise
  }

  mapConfigPromise = call<InfinityNikkiMapConfig>('extensions.infinityNikki.getMapConfig', {})
    .then((result) => {
      mapConfigCache = result
      return result
    })
    .catch((error) => {
      console.error('[ext:nikki] Failed to get map config:', error)
      throw error
    })
    .finally(() => {
      mapConfigPromise = null
    })

  return mapConfigPromise
}

export async function getInfinityNikkiDetails(assetId: number): Promise<InfinityNikkiDetails> {
  return call<InfinityNikkiDetails>('extensions.infinityNikki.getDetails', {
    assetId,
  })
}

export async function getDyeCodeAssetIds(params: GetDyeCodeAssetIdsParams): Promise<number[]> {
  if (params.assetIds.length === 0) {
    return []
  }
  return call<number[]>('extensions.infinityNikki.getDyeCodeAssetIds', params)
}

export async function getInfinityNikkiMetadataNames(
  params: GetInfinityNikkiMetadataNamesParams
): Promise<InfinityNikkiMetadataNames> {
  try {
    const result = await call<InfinityNikkiMetadataNames>(
      'extensions.infinityNikki.getMetadataNames',
      params
    )
    return result
  } catch (error) {
    console.error('[ext:nikki] Failed to get metadata names:', error)
    // 该接口用于“增强展示”，失败时返回空映射，让 UI 自动回退原始 ID。
    return {}
  }
}

export async function setInfinityNikkiUserRecord(
  params: SetInfinityNikkiUserRecordParams
): Promise<OperationResult> {
  try {
    const result = await call<OperationResult>('extensions.infinityNikki.setUserRecord', params)

    return result
  } catch (error) {
    console.error('[ext:nikki] Failed to set user record:', error)
    throw error
  }
}

export async function previewInfinityNikkiSameOutfitDyeCodeFill(
  params: PreviewInfinityNikkiSameOutfitDyeCodeFillParams
): Promise<InfinityNikkiSameOutfitDyeCodeFillPreview> {
  try {
    const result = await call<InfinityNikkiSameOutfitDyeCodeFillPreview>(
      'extensions.infinityNikki.previewSameOutfitDyeCodeFill',
      params
    )

    return result
  } catch (error) {
    console.error('[ext:nikki] Failed to preview same-outfit dye fill:', error)
    throw error
  }
}

export async function fillInfinityNikkiSameOutfitDyeCode(
  params: FillInfinityNikkiSameOutfitDyeCodeParams
): Promise<InfinityNikkiSameOutfitDyeCodeFillResult> {
  try {
    const result = await call<InfinityNikkiSameOutfitDyeCodeFillResult>(
      'extensions.infinityNikki.fillSameOutfitDyeCode',
      params
    )

    return result
  } catch (error) {
    console.error('[ext:nikki] Failed to fill same-outfit dye records:', error)
    throw error
  }
}

export async function setInfinityNikkiWorldRecord(
  params: SetInfinityNikkiWorldRecordParams
): Promise<OperationResult> {
  try {
    const result = await call<OperationResult>('extensions.infinityNikki.setWorldRecord', params)

    return result
  } catch (error) {
    console.error('[ext:nikki] Failed to set world record:', error)
    throw error
  }
}
