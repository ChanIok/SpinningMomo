export const LANDSCAPE_RATIOS = [
  '32:9',
  '21:9',
  '2:1',
  '16:9',
  '16:10',
  '3:2',
  '4:3',
  '5:4',
] as const

export const PORTRAIT_RATIOS = [
  '4:5',
  '3:4',
  '2:3',
  '10:16',
  '9:16',
  '1:2',
  '9:21',
  '9:32',
] as const

export const RESOLUTION_TIERS = [
  { id: 'below480p', label: '<480p' },
  { id: '480p', label: '480p' },
  { id: '720p', label: '720p' },
  { id: '1080p', label: '1080p' },
  { id: '2k', label: '2K' },
  { id: '4k', label: '4K' },
  { id: '8k', label: '8K' },
  { id: '12kPlus', label: '12K+' },
] as const

export type AspectRatioId =
  (typeof LANDSCAPE_RATIOS)[number] | '1:1' | (typeof PORTRAIT_RATIOS)[number]
export type ResolutionTierId = (typeof RESOLUTION_TIERS)[number]['id']

export const ASPECT_RATIO_GROUPS: {
  id: 'landscape' | 'square' | 'portrait'
  ratios: readonly AspectRatioId[]
}[] = [
  { id: 'landscape', ratios: LANDSCAPE_RATIOS },
  { id: 'square', ratios: ['1:1'] },
  { id: 'portrait', ratios: PORTRAIT_RATIOS },
]
