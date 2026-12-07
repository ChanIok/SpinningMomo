/** 图库内部工具栏开始压缩的内容宽度边界；它不参与窗口级布局切换。 */
export const GALLERY_TOOLBAR_COMPACT_BREAKPOINT = 768

/** 缩略图卡片在常规布局下的几何间距。 */
export const GALLERY_CARD_GAP = 8

/** 宽屏图库启用窄间距时的卡片间距。 */
export const GALLERY_NARROW_CARD_GAP = 4

/** 窄屏紧凑布局的卡片间距，让图片墙尽量贴近设备边缘。 */
export const GALLERY_COMPACT_CARD_GAP = 2

/** 桌面图库视图尺寸的统一上下限，网格卡片和自适应行高共用。 */
export const GALLERY_VIEW_SIZE_MIN = 120
export const GALLERY_VIEW_SIZE_MAX = 768

/** 紧凑图库使用更小的下限，并将尺寸上限控制在紧凑布局的有效宽度内。 */
export const GALLERY_COMPACT_VIEW_SIZE_MIN = 80
export const GALLERY_COMPACT_VIEW_SIZE_MAX = 480

/** 卡片短边达到该物理像素尺寸后才值得加载原图增强。 */
export const MIN_ORIGINAL_CARD_SHORT_EDGE_PX = 360

/** 暗房实际缩放比例的统一边界；交互层和视图层共用同一份定义。 */
export const LIGHTBOX_MIN_ZOOM = 0.05
export const LIGHTBOX_MAX_ZOOM = 5

/** 暗房原始像素超过 4K 时，改用分块上传，避免一次性提交大纹理。 */
export const LIGHTBOX_TILE_THRESHOLD_PIXELS = 3840 * 2160

/** 暗房原图分块的最大单边长度；实际按均匀网格切分，8K 会自动均分为 3×2（6 块，每块约 21 MB）。 */
export const LIGHTBOX_TILE_MAX_EDGE = 3072

/** Worker 最多提前切好并排队的瓦片数，消除主线程与 Worker 互等空帧的同时控制内存峰值。 */
export const LIGHTBOX_TILE_PREFETCH_CREDITS = 2
