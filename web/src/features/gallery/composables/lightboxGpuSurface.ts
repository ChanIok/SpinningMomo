import type { GainMapMetadata } from '../workers/ultraHdrParser'
import { estimateTextureBytes } from './lightboxPhotoPolicy'

export type UploadPriority = 'foreground' | 'prefetch'

export interface GpuTileTexture {
  x: number
  y: number
  width: number
  height: number
  texWidth: number
  texHeight: number
  texture: GPUTexture
  textureView: GPUTextureView
  gainmapTexture?: GPUTexture
  gainmapTextureView?: GPUTextureView
  bindGroup: GPUBindGroup
  bytes: number
}

export interface GpuImageEntry {
  url: string
  tier: 'l1' | 'l2'
  sourceWidth: number
  sourceHeight: number
  tiles: GpuTileTexture[]
  gainMapMeta?: GainMapMetadata
  bytes: number
  contextGeneration: number
}

export interface GpuClipRect {
  x: number
  y: number
  width: number
  height: number
}

export interface GpuRenderSlot {
  /** 可选槽位标识（如 current:<visitEpoch>），用于确认某张照片确实提交了有效绘制。 */
  id?: string
  entry: GpuImageEntry
  /** stage 左上角相对 canvas 左上角的 CSS 像素偏移。 */
  offsetX: number
  offsetY: number
  /** 当前原图像素到 CSS 像素的缩放比。 */
  scale: number
  /** 顺时针旋转角度（任意角度都会归一化到 0/90/180/270）。 */
  rotationDegrees: number
  /** 可选页边界裁剪矩形（相对 canvas 的 CSS 像素），防止放大照片在滑页时溢出盖住相邻页。 */
  clipRect?: GpuClipRect
}

export interface TileUploadOptions {
  bitmap: ImageBitmap
  gainmapBitmap?: ImageBitmap
  x: number
  y: number
  width: number
  height: number
  priority: UploadPriority
  isCancelled?: () => boolean
}

export interface LightboxGpuSurfaceOptions {
  onCanvasAttached?: () => void
  onFrameRendered?: (paintedSlotIds: ReadonlySet<string>) => void
  onContextLost?: () => void
  onContextRestored?: () => void
}

interface PendingUploadItem {
  options: TileUploadOptions
  resolve: (tile: GpuTileTexture | null) => void
  reject: (error: unknown) => void
}

interface PreparedDrawCall {
  tile: GpuTileTexture
  uniformIndex: number
  scissorX: number
  scissorY: number
  scissorW: number
  scissorH: number
  slotId?: string
}

// 临时排查 HDR 色差：单图和对比视图均由原生 <img> 解码原图，设为 false 恢复 WebGPU。
const FORCE_NATIVE_IMG = true
const DEFAULT_MAX_TEXTURE_SIZE = 4096
const UNIFORM_STRUCT_FLOATS = 32 // 128 bytes
const INITIAL_UNIFORM_SLOT_CAPACITY = 64

const RENDER_SHADER_WGSL = /* wgsl */ `
struct TileUniforms {
  p0: vec2f,
  p1: vec2f,
  p2: vec2f,
  p3: vec2f,
  hdrParams: vec4f,       // x: targetHeadroom, y: hasGainMap, z: baseHdrHeadroom, w: alternateHdrHeadroom
  gainMapMin: vec4f,
  gainMapMax: vec4f,
  gainMapGamma: vec4f,
  baseOffset: vec4f,
  alternateOffset: vec4f,
};

@group(0) @binding(0) var<uniform> u: TileUniforms;
@group(0) @binding(1) var uSampler: sampler;
@group(1) @binding(0) var baseTex: texture_2d<f32>;
@group(1) @binding(1) var gainTex: texture_2d<f32>;

struct VertexOut {
  @builtin(position) position: vec4f,
  @location(0) uv: vec2f,
};

@vertex
fn vs_main(@builtin(vertex_index) vid: u32) -> VertexOut {
  var positions = array<vec2f, 4>(u.p0, u.p1, u.p2, u.p3);
  var uvs = array<vec2f, 4>(
    vec2f(0.0, 0.0),
    vec2f(1.0, 0.0),
    vec2f(0.0, 1.0),
    vec2f(1.0, 1.0),
  );
  var out: VertexOut;
  out.position = vec4f(positions[vid], 0.0, 1.0);
  out.uv = uvs[vid];
  return out;
}

fn srgbToLinearChannel(c: f32) -> f32 {
  if (c <= 0.04045) {
    return c / 12.92;
  }
  return pow((c + 0.055) / 1.055, 2.4);
}

fn srgbToLinear(rgb: vec3f) -> vec3f {
  return vec3f(
    srgbToLinearChannel(rgb.r),
    srgbToLinearChannel(rgb.g),
    srgbToLinearChannel(rgb.b),
  );
}

fn linearToExtendedSrgbChannel(c: f32) -> f32 {
  let a = abs(c);
  var encoded: f32;
  if (a <= 0.0031308) {
    encoded = 12.92 * a;
  } else {
    encoded = 1.055 * pow(a, 1.0 / 2.4) - 0.055;
  }
  return select(encoded, -encoded, c < 0.0);
}

fn linearToExtendedSrgb(rgb: vec3f) -> vec3f {
  return vec3f(
    linearToExtendedSrgbChannel(rgb.r),
    linearToExtendedSrgbChannel(rgb.g),
    linearToExtendedSrgbChannel(rgb.b),
  );
}

@fragment
fn fs_main(in: VertexOut) -> @location(0) vec4f {
  let baseSample = textureSample(baseTex, uSampler, in.uv);
  let targetHeadroom = u.hdrParams.x;
  let hasGainMap = u.hdrParams.y;
  if (hasGainMap < 0.5 || targetHeadroom <= 1.001) {
    return vec4f(baseSample.rgb * baseSample.a, baseSample.a);
  }

  let gainSample = textureSample(gainTex, uSampler, in.uv).rgb;
  let baseLinear = srgbToLinear(clamp(baseSample.rgb, vec3f(0.0), vec3f(1.0)));

  let baseHdrHeadroom = u.hdrParams.z;
  let altHdrHeadroom = u.hdrParams.w;
  let logHeadroom = log2(max(targetHeadroom, 1.0));
  let denom = altHdrHeadroom - baseHdrHeadroom;
  var weight = 0.0;
  if (abs(denom) > 1e-6) {
    weight = clamp((logHeadroom - baseHdrHeadroom) / denom, 0.0, 1.0);
  }

  let invGamma = vec3f(1.0) / max(u.gainMapGamma.rgb, vec3f(1e-6));
  let gainNorm = pow(clamp(gainSample, vec3f(0.0), vec3f(1.0)), invGamma);
  let logBoost = mix(u.gainMapMin.rgb, u.gainMapMax.rgb, gainNorm);
  let hdrLinear = max(
    (baseLinear + u.baseOffset.rgb) * exp2(logBoost * weight) - u.alternateOffset.rgb,
    vec3f(0.0),
  );
  let hdrExtendedSrgb = linearToExtendedSrgb(hdrLinear);
  return vec4f(hdrExtendedSrgb * baseSample.a, baseSample.a);
}
`

const MIPMAP_SHADER_WGSL = /* wgsl */ `
@group(0) @binding(0) var mipSampler: sampler;
@group(0) @binding(1) var srcTex: texture_2d<f32>;

struct VertexOut {
  @builtin(position) position: vec4f,
  @location(0) uv: vec2f,
};

@vertex
fn vs_main(@builtin(vertex_index) vid: u32) -> VertexOut {
  var pos = array<vec2f, 3>(
    vec2f(-1.0, -1.0),
    vec2f(3.0, -1.0),
    vec2f(-1.0, 3.0),
  );
  var uv = array<vec2f, 3>(
    vec2f(0.0, 1.0),
    vec2f(2.0, 1.0),
    vec2f(0.0, -1.0),
  );
  var out: VertexOut;
  out.position = vec4f(pos[vid], 0.0, 1.0);
  out.uv = uv[vid];
  return out;
}

@fragment
fn fs_main(in: VertexOut) -> @location(0) vec4f {
  return textureSample(srcTex, mipSampler, in.uv);
}
`

export interface LightboxGpuSurface {
  attachCanvas: (canvas: HTMLCanvasElement | null) => void
  getCanvas: () => HTMLCanvasElement | null
  hasCanvas: () => boolean
  setSlotProvider: (provider: (() => GpuRenderSlot[]) | null) => void
  setHdrHeadroom: (headroom: number) => void
  isAvailable: () => boolean
  isHdrOutputSupported: () => boolean
  ensureReady: () => boolean
  getMaxTextureSize: () => number
  getContextGeneration: () => number
  uploadTile: (options: TileUploadOptions) => Promise<GpuTileTexture | null>
  releaseEntry: (entry: GpuImageEntry | null | undefined) => void
  releaseTiles: (tiles: GpuTileTexture[], contextGeneration: number) => void
  renderNow: () => boolean
  requestRender: () => void
  waitForNextPaint: () => Promise<boolean>
  clearCanvas: () => void
  drainUploads: () => void
  dispose: () => void
}

function alignUp(value: number, alignment: number): number {
  return Math.ceil(value / alignment) * alignment
}

function computeMipLevelCount(width: number, height: number): number {
  return Math.floor(Math.log2(Math.max(width, height, 1))) + 1
}

/**
 * 纯 WebGPU HDR 渲染与纹理上传引擎。
 *
 * 职责严格收敛：
 * - 独占 WebGPU device / canvas context（rgba16float + extended toneMapping）、shader 与 mipmap 管线；
 * - 统一主线程 rAF 上传闸门：无论多少 Worker 并行，每帧严格最多上传 1 个瓦片，前景优先于预热；
 * - 单管线同屏支持 SDR 与 Ultra HDR（base + gainmap 实时 ISO 21496-1 重建）多槽位绘制与裁剪；
 * - 不关心图库索引、翻页方向、停留时间或任何业务缓存策略。
 */
export function createLightboxGpuSurface(
  options: LightboxGpuSurfaceOptions = {}
): LightboxGpuSurface {
  const { onCanvasAttached, onFrameRendered, onContextLost } = options

  let canvas: HTMLCanvasElement | null = null
  let context: GPUCanvasContext | null = null
  let device: GPUDevice | null = null
  let renderPipeline: GPURenderPipeline | null = null
  let mipmapPipeline: GPURenderPipeline | null = null
  let uniformBindGroupLayout: GPUBindGroupLayout | null = null
  let tileBindGroupLayout: GPUBindGroupLayout | null = null
  let linearSampler: GPUSampler | null = null
  let mipmapSampler: GPUSampler | null = null
  let dummyGainmapTexture: GPUTexture | null = null
  let dummyGainmapView: GPUTextureView | null = null
  let uniformBuffer: GPUBuffer | null = null
  let uniformBindGroup: GPUBindGroup | null = null
  let uniformSlotCapacity = 0
  let uniformStrideBytes = 256
  let uniformStaging = new Float32Array(0)

  let available = !FORCE_NATIVE_IMG && typeof navigator !== 'undefined' && Boolean(navigator.gpu)
  let ready = false
  let hdrOutputSupported = false
  let hdrHeadroom = 1.0
  let maxTextureSize = DEFAULT_MAX_TEXTURE_SIZE
  let contextGeneration = 1
  let initToken = 0
  let disposed = false

  let slotProvider: (() => GpuRenderSlot[]) | null = null
  let renderFrame: number | null = null
  let paintWaiters: Array<(painted: boolean) => void> = []

  let uploadQueue: PendingUploadItem[] = []
  let uploadFrame: number | null = null

  function closeUploadBitmaps(tileOptions: TileUploadOptions) {
    tileOptions.bitmap.close()
    tileOptions.gainmapBitmap?.close()
  }

  function drainUploads() {
    if (uploadFrame !== null) {
      window.cancelAnimationFrame(uploadFrame)
      uploadFrame = null
    }
    const items = uploadQueue
    uploadQueue = []
    for (const item of items) {
      closeUploadBitmaps(item.options)
      item.resolve(null)
    }
  }

  function flushPaintWaiters(painted: boolean) {
    if (paintWaiters.length === 0) return
    const waiters = paintWaiters
    paintWaiters = []
    for (const resolve of waiters) resolve(painted)
  }

  function releaseGpuResources() {
    ready = false
    hdrOutputSupported = false
    if (context) {
      try {
        context.unconfigure()
      } catch {
        // 设备已丢失时忽略反配置异常。
      }
      context = null
    }
    uniformBuffer?.destroy()
    uniformBuffer = null
    uniformBindGroup = null
    uniformSlotCapacity = 0
    dummyGainmapTexture?.destroy()
    dummyGainmapTexture = null
    dummyGainmapView = null
    renderPipeline = null
    mipmapPipeline = null
    uniformBindGroupLayout = null
    tileBindGroupLayout = null
    linearSampler = null
    mipmapSampler = null
    device?.destroy()
    device = null
  }

  function markContextUnavailable() {
    if (!available && !device && !ready) return
    available = false
    contextGeneration += 1
    drainUploads()
    releaseGpuResources()
    flushPaintWaiters(false)
    onContextLost?.()
  }

  function ensureUniformCapacity(requiredSlots: number): boolean {
    if (!device || !uniformBindGroupLayout || !linearSampler) return false
    if (uniformBuffer && uniformBindGroup && requiredSlots <= uniformSlotCapacity) {
      return true
    }

    const nextCapacity = Math.max(
      INITIAL_UNIFORM_SLOT_CAPACITY,
      uniformSlotCapacity > 0 ? uniformSlotCapacity * 2 : INITIAL_UNIFORM_SLOT_CAPACITY,
      requiredSlots
    )
    const nextBuffer = device.createBuffer({
      size: nextCapacity * uniformStrideBytes,
      usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST,
    })
    const nextBindGroup = device.createBindGroup({
      layout: uniformBindGroupLayout,
      entries: [
        {
          binding: 0,
          resource: {
            buffer: nextBuffer,
            offset: 0,
            size: UNIFORM_STRUCT_FLOATS * 4,
          },
        },
        {
          binding: 1,
          resource: linearSampler,
        },
      ],
    })

    const nextStaging = new Float32Array((nextCapacity * uniformStrideBytes) / 4)
    if (uniformStaging.length > 0) {
      nextStaging.set(uniformStaging)
    }

    uniformBuffer?.destroy()
    uniformBuffer = nextBuffer
    uniformBindGroup = nextBindGroup
    uniformSlotCapacity = nextCapacity
    uniformStaging = nextStaging
    return true
  }

  async function initializeWebGpuForCanvas(targetCanvas: HTMLCanvasElement, token: number) {
    if (typeof navigator === 'undefined' || !navigator.gpu) {
      if (token === initToken && !disposed) {
        markContextUnavailable()
      }
      return
    }

    let createdDevice: GPUDevice | null = null
    try {
      const adapter =
        (await navigator.gpu.requestAdapter({ powerPreference: 'high-performance' })) ??
        (await navigator.gpu.requestAdapter())
      if (!adapter) {
        if (token === initToken && !disposed) markContextUnavailable()
        return
      }

      createdDevice = await adapter.requestDevice()
      if (disposed || token !== initToken || canvas !== targetCanvas) {
        createdDevice.destroy()
        return
      }

      const nextContext = targetCanvas.getContext('webgpu')
      if (!nextContext || !('configure' in nextContext)) {
        createdDevice.destroy()
        markContextUnavailable()
        return
      }

      let activeCanvasFormat: GPUTextureFormat = 'rgba16float'
      let nextHdrOutputSupported = false
      try {
        nextContext.configure({
          device: createdDevice,
          format: activeCanvasFormat,
          colorSpace: 'srgb',
          toneMapping: { mode: 'extended' },
          alphaMode: 'premultiplied',
        })
        // 按 WebGPU 规范通过 getConfiguration() 确认平台真正启用了 extended toneMapping。
        nextHdrOutputSupported = nextContext.getConfiguration()?.toneMapping?.mode === 'extended'
      } catch {
        activeCanvasFormat = navigator.gpu.getPreferredCanvasFormat()
        nextHdrOutputSupported = false
        nextContext.configure({
          device: createdDevice,
          format: activeCanvasFormat,
          colorSpace: 'srgb',
          alphaMode: 'premultiplied',
        })
      }

      const nextUniformBindGroupLayout = createdDevice.createBindGroupLayout({
        entries: [
          {
            binding: 0,
            visibility: GPUShaderStage.VERTEX | GPUShaderStage.FRAGMENT,
            buffer: {
              type: 'uniform',
              hasDynamicOffset: true,
              minBindingSize: UNIFORM_STRUCT_FLOATS * 4,
            },
          },
          {
            binding: 1,
            visibility: GPUShaderStage.FRAGMENT,
            sampler: { type: 'filtering' },
          },
        ],
      })

      const nextTileBindGroupLayout = createdDevice.createBindGroupLayout({
        entries: [
          {
            binding: 0,
            visibility: GPUShaderStage.FRAGMENT,
            texture: { sampleType: 'float' },
          },
          {
            binding: 1,
            visibility: GPUShaderStage.FRAGMENT,
            texture: { sampleType: 'float' },
          },
        ],
      })

      const renderModule = createdDevice.createShaderModule({ code: RENDER_SHADER_WGSL })
      const nextRenderPipeline = createdDevice.createRenderPipeline({
        layout: createdDevice.createPipelineLayout({
          bindGroupLayouts: [nextUniformBindGroupLayout, nextTileBindGroupLayout],
        }),
        vertex: {
          module: renderModule,
          entryPoint: 'vs_main',
        },
        fragment: {
          module: renderModule,
          entryPoint: 'fs_main',
          targets: [{ format: activeCanvasFormat }],
        },
        primitive: {
          topology: 'triangle-strip',
        },
      })

      const mipmapModule = createdDevice.createShaderModule({ code: MIPMAP_SHADER_WGSL })
      const nextMipmapPipeline = createdDevice.createRenderPipeline({
        layout: 'auto',
        vertex: {
          module: mipmapModule,
          entryPoint: 'vs_main',
        },
        fragment: {
          module: mipmapModule,
          entryPoint: 'fs_main',
          targets: [{ format: 'rgba8unorm' }],
        },
        primitive: {
          topology: 'triangle-list',
        },
      })

      const nextLinearSampler = createdDevice.createSampler({
        magFilter: 'linear',
        minFilter: 'linear',
        mipmapFilter: 'linear',
        addressModeU: 'clamp-to-edge',
        addressModeV: 'clamp-to-edge',
      })

      const nextMipmapSampler = createdDevice.createSampler({
        magFilter: 'linear',
        minFilter: 'linear',
        addressModeU: 'clamp-to-edge',
        addressModeV: 'clamp-to-edge',
      })

      const nextDummyGainmap = createdDevice.createTexture({
        size: [1, 1, 1],
        format: 'rgba8unorm',
        usage: GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.COPY_DST,
      })
      createdDevice.queue.writeTexture(
        { texture: nextDummyGainmap },
        new Uint8Array([0, 0, 0, 255]),
        { bytesPerRow: 4 },
        [1, 1, 1]
      )

      const reportedMaxTex = createdDevice.limits.maxTextureDimension2D
      maxTextureSize =
        typeof reportedMaxTex === 'number' && reportedMaxTex >= 1024
          ? reportedMaxTex
          : DEFAULT_MAX_TEXTURE_SIZE
      const minAlign = Math.max(256, createdDevice.limits.minUniformBufferOffsetAlignment || 256)
      uniformStrideBytes = alignUp(UNIFORM_STRUCT_FLOATS * 4, minAlign)

      device = createdDevice
      context = nextContext
      renderPipeline = nextRenderPipeline
      mipmapPipeline = nextMipmapPipeline
      uniformBindGroupLayout = nextUniformBindGroupLayout
      tileBindGroupLayout = nextTileBindGroupLayout
      linearSampler = nextLinearSampler
      mipmapSampler = nextMipmapSampler
      dummyGainmapTexture = nextDummyGainmap
      dummyGainmapView = nextDummyGainmap.createView()
      hdrOutputSupported = nextHdrOutputSupported
      available = true
      ready = true

      ensureUniformCapacity(INITIAL_UNIFORM_SLOT_CAPACITY)

      const boundDevice = createdDevice
      boundDevice.addEventListener('uncapturederror', (event) => {
        if (disposed || device !== boundDevice) return
        console.warn(
          '[gallery:lightbox] WebGPU uncaptured error, falling back to <img>:',
          event.error.message
        )
        markContextUnavailable()
      })
      void boundDevice.lost.then((info) => {
        if (disposed || device !== boundDevice) return
        if (info.reason !== 'destroyed') {
          console.warn(
            '[gallery:lightbox] WebGPU device lost, falling back to <img>:',
            info.message
          )
          markContextUnavailable()
        }
      })

      onCanvasAttached?.()
    } catch (error) {
      createdDevice?.destroy()
      if (token === initToken && !disposed) {
        console.warn('[gallery:lightbox] WebGPU unavailable, falling back to <img>:', error)
        markContextUnavailable()
      }
    }
  }

  function ensureReady(): boolean {
    return available && ready && Boolean(device && context && renderPipeline && mipmapPipeline)
  }

  function resizeCanvas(): {
    cssWidth: number
    cssHeight: number
    pixelWidth: number
    pixelHeight: number
  } | null {
    if (!canvas || !context) return null
    const cssWidth = canvas.clientWidth
    const cssHeight = canvas.clientHeight
    if (cssWidth <= 0 || cssHeight <= 0) return null

    const dpr = Math.max(window.devicePixelRatio || 1, 1)
    const pixelWidth = Math.max(1, Math.round(cssWidth * dpr))
    const pixelHeight = Math.max(1, Math.round(cssHeight * dpr))
    if (canvas.width !== pixelWidth || canvas.height !== pixelHeight) {
      canvas.width = pixelWidth
      canvas.height = pixelHeight
    }
    return { cssWidth, cssHeight, pixelWidth, pixelHeight }
  }

  function clearCanvas() {
    if (!ensureReady() || !device || !context) return
    const size = resizeCanvas()
    if (!size) return

    let targetView: GPUTextureView
    try {
      targetView = context.getCurrentTexture().createView()
    } catch {
      return
    }

    const encoder = device.createCommandEncoder()
    const pass = encoder.beginRenderPass({
      colorAttachments: [
        {
          view: targetView,
          clearValue: { r: 0, g: 0, b: 0, a: 0 },
          loadOp: 'clear',
          storeOp: 'store',
        },
      ],
    })
    pass.end()
    device.queue.submit([encoder.finish()])
    onFrameRendered?.(new Set())
  }

  function normalizeRotation(degrees: number): number {
    return ((degrees % 360) + 360) % 360
  }

  function mapSourcePoint(
    x: number,
    y: number,
    width: number,
    height: number,
    scale: number,
    rotation: number
  ): [number, number] {
    switch (rotation) {
      case 90:
        return [(height - y) * scale, x * scale]
      case 180:
        return [(width - x) * scale, (height - y) * scale]
      case 270:
        return [y * scale, (width - x) * scale]
      default:
        return [x * scale, y * scale]
    }
  }

  function writeTileUniforms(
    index: number,
    positions: readonly [number, number, number, number, number, number, number, number],
    gainMapMeta: GainMapMetadata | undefined,
    hasGainMapTexture: boolean
  ) {
    const base = (index * uniformStrideBytes) / 4
    uniformStaging[base + 0] = positions[0]
    uniformStaging[base + 1] = positions[1]
    uniformStaging[base + 2] = positions[2]
    uniformStaging[base + 3] = positions[3]
    uniformStaging[base + 4] = positions[4]
    uniformStaging[base + 5] = positions[5]
    uniformStaging[base + 6] = positions[6]
    uniformStaging[base + 7] = positions[7]

    const useHdr = Boolean(
      hdrOutputSupported && hasGainMapTexture && gainMapMeta && hdrHeadroom > 1.001
    )
    uniformStaging[base + 8] = useHdr ? hdrHeadroom : 1.0
    uniformStaging[base + 9] = useHdr ? 1.0 : 0.0
    uniformStaging[base + 10] = gainMapMeta?.baseHdrHeadroom ?? 0.0
    uniformStaging[base + 11] = gainMapMeta?.alternateHdrHeadroom ?? 0.0

    uniformStaging[base + 12] = gainMapMeta?.gainMapMin[0] ?? 0.0
    uniformStaging[base + 13] = gainMapMeta?.gainMapMin[1] ?? 0.0
    uniformStaging[base + 14] = gainMapMeta?.gainMapMin[2] ?? 0.0
    uniformStaging[base + 15] = 0.0

    uniformStaging[base + 16] = gainMapMeta?.gainMapMax[0] ?? 0.0
    uniformStaging[base + 17] = gainMapMeta?.gainMapMax[1] ?? 0.0
    uniformStaging[base + 18] = gainMapMeta?.gainMapMax[2] ?? 0.0
    uniformStaging[base + 19] = 0.0

    uniformStaging[base + 20] = gainMapMeta?.gamma[0] ?? 1.0
    uniformStaging[base + 21] = gainMapMeta?.gamma[1] ?? 1.0
    uniformStaging[base + 22] = gainMapMeta?.gamma[2] ?? 1.0
    uniformStaging[base + 23] = 0.0

    uniformStaging[base + 24] = gainMapMeta?.baseOffset[0] ?? 0.0
    uniformStaging[base + 25] = gainMapMeta?.baseOffset[1] ?? 0.0
    uniformStaging[base + 26] = gainMapMeta?.baseOffset[2] ?? 0.0
    uniformStaging[base + 27] = 0.0

    uniformStaging[base + 28] = gainMapMeta?.alternateOffset[0] ?? 0.0
    uniformStaging[base + 29] = gainMapMeta?.alternateOffset[1] ?? 0.0
    uniformStaging[base + 30] = gainMapMeta?.alternateOffset[2] ?? 0.0
    uniformStaging[base + 31] = 0.0
  }

  function renderNow(): boolean {
    if (!ensureReady() || !device || !context || !renderPipeline) return false
    const size = resizeCanvas()
    if (!size) return false

    const { cssWidth, cssHeight, pixelWidth, pixelHeight } = size
    const slots = slotProvider ? slotProvider() : []
    const drawCalls: PreparedDrawCall[] = []
    const paintedSlotIds = new Set<string>()

    for (const slot of slots) {
      const { entry, offsetX, offsetY, scale, rotationDegrees, clipRect } = slot
      if (
        entry.contextGeneration !== contextGeneration ||
        entry.tiles.length === 0 ||
        !Number.isFinite(scale) ||
        scale <= 0
      ) {
        continue
      }

      let cullLeft = 0
      let cullTop = 0
      let cullRight = cssWidth
      let cullBottom = cssHeight
      let scX = 0
      let scY = 0
      let scW = pixelWidth
      let scH = pixelHeight

      if (clipRect) {
        cullLeft = Math.max(0, clipRect.x)
        cullTop = Math.max(0, clipRect.y)
        cullRight = Math.min(cssWidth, clipRect.x + clipRect.width)
        cullBottom = Math.min(cssHeight, clipRect.y + clipRect.height)
        if (cullRight <= cullLeft || cullBottom <= cullTop) {
          continue
        }

        const scaleX = pixelWidth / cssWidth
        const scaleY = pixelHeight / cssHeight
        scX = Math.max(0, Math.min(pixelWidth, Math.floor(cullLeft * scaleX)))
        scY = Math.max(0, Math.min(pixelHeight, Math.floor(cullTop * scaleY)))
        const scRight = Math.max(scX, Math.min(pixelWidth, Math.ceil(cullRight * scaleX)))
        const scBottom = Math.max(scY, Math.min(pixelHeight, Math.ceil(cullBottom * scaleY)))
        scW = scRight - scX
        scH = scBottom - scY
        if (scW <= 0 || scH <= 0) {
          continue
        }
      }

      const rotation = normalizeRotation(rotationDegrees)
      for (const tile of entry.tiles) {
        const p0 = mapSourcePoint(
          tile.x,
          tile.y,
          entry.sourceWidth,
          entry.sourceHeight,
          scale,
          rotation
        )
        const p1 = mapSourcePoint(
          tile.x + tile.width,
          tile.y,
          entry.sourceWidth,
          entry.sourceHeight,
          scale,
          rotation
        )
        const p2 = mapSourcePoint(
          tile.x,
          tile.y + tile.height,
          entry.sourceWidth,
          entry.sourceHeight,
          scale,
          rotation
        )
        const p3 = mapSourcePoint(
          tile.x + tile.width,
          tile.y + tile.height,
          entry.sourceWidth,
          entry.sourceHeight,
          scale,
          rotation
        )

        const x0 = offsetX + p0[0]
        const y0 = offsetY + p0[1]
        const x1 = offsetX + p1[0]
        const y1 = offsetY + p1[1]
        const x2 = offsetX + p2[0]
        const y2 = offsetY + p2[1]
        const x3 = offsetX + p3[0]
        const y3 = offsetY + p3[1]

        // 视口与页槽裁剪：完全落在可见裁剪区外的瓦片直接跳过绘制。
        const minX = Math.min(x0, x1, x2, x3)
        const maxX = Math.max(x0, x1, x2, x3)
        const minY = Math.min(y0, y1, y2, y3)
        const maxY = Math.max(y0, y1, y2, y3)
        if (maxX < cullLeft || minX > cullRight || maxY < cullTop || minY > cullBottom) {
          continue
        }

        const uniformIndex = drawCalls.length
        if (!ensureUniformCapacity(uniformIndex + 1)) {
          markContextUnavailable()
          return false
        }

        writeTileUniforms(
          uniformIndex,
          [
            (x0 / cssWidth) * 2 - 1,
            1 - (y0 / cssHeight) * 2,
            (x1 / cssWidth) * 2 - 1,
            1 - (y1 / cssHeight) * 2,
            (x2 / cssWidth) * 2 - 1,
            1 - (y2 / cssHeight) * 2,
            (x3 / cssWidth) * 2 - 1,
            1 - (y3 / cssHeight) * 2,
          ],
          entry.gainMapMeta,
          Boolean(tile.gainmapTexture)
        )

        drawCalls.push({
          tile,
          uniformIndex,
          scissorX: scX,
          scissorY: scY,
          scissorW: scW,
          scissorH: scH,
          slotId: slot.id,
        })
      }
    }

    let targetView: GPUTextureView
    try {
      targetView = context.getCurrentTexture().createView()
    } catch {
      return false
    }

    if (drawCalls.length > 0 && uniformBuffer) {
      const floatCount = (drawCalls.length * uniformStrideBytes) / 4
      device.queue.writeBuffer(uniformBuffer, 0, uniformStaging, 0, floatCount)
    }

    const encoder = device.createCommandEncoder()
    const pass = encoder.beginRenderPass({
      colorAttachments: [
        {
          view: targetView,
          clearValue: { r: 0, g: 0, b: 0, a: 0 },
          loadOp: 'clear',
          storeOp: 'store',
        },
      ],
    })

    if (drawCalls.length > 0 && uniformBindGroup) {
      pass.setPipeline(renderPipeline)
      pass.setViewport(0, 0, pixelWidth, pixelHeight, 0, 1)
      for (const call of drawCalls) {
        pass.setScissorRect(call.scissorX, call.scissorY, call.scissorW, call.scissorH)
        pass.setBindGroup(0, uniformBindGroup, [call.uniformIndex * uniformStrideBytes])
        pass.setBindGroup(1, call.tile.bindGroup)
        pass.draw(4, 1, 0, 0)
        if (call.slotId) paintedSlotIds.add(call.slotId)
      }
    }

    pass.end()
    device.queue.submit([encoder.finish()])
    onFrameRendered?.(paintedSlotIds)
    return drawCalls.length > 0
  }

  function requestRender() {
    if (renderFrame !== null) return
    renderFrame = window.requestAnimationFrame(() => {
      renderFrame = null
      const painted = renderNow()
      flushPaintWaiters(painted)
    })
  }

  function waitForNextPaint(): Promise<boolean> {
    return new Promise((resolve) => {
      paintWaiters.push(resolve)
      requestRender()
    })
  }

  function createMipmappedTexture(bitmap: ImageBitmap): {
    texture: GPUTexture
    view: GPUTextureView
    bytes: number
  } {
    if (!device || !mipmapPipeline || !mipmapSampler) {
      throw new Error('WebGPU device is not ready for texture upload')
    }

    const texWidth = bitmap.width
    const texHeight = bitmap.height
    const mipLevelCount = computeMipLevelCount(texWidth, texHeight)
    const texture = device.createTexture({
      size: [texWidth, texHeight, 1],
      mipLevelCount,
      format: 'rgba8unorm',
      usage:
        GPUTextureUsage.TEXTURE_BINDING |
        GPUTextureUsage.COPY_DST |
        GPUTextureUsage.RENDER_ATTACHMENT,
    })

    try {
      device.queue.copyExternalImageToTexture(
        { source: bitmap, flipY: false },
        { texture, mipLevel: 0 },
        [texWidth, texHeight]
      )

      if (mipLevelCount > 1) {
        const encoder = device.createCommandEncoder()
        const mipLayout = mipmapPipeline.getBindGroupLayout(0)
        for (let level = 1; level < mipLevelCount; level += 1) {
          const srcView = texture.createView({ baseMipLevel: level - 1, mipLevelCount: 1 })
          const dstView = texture.createView({ baseMipLevel: level, mipLevelCount: 1 })
          const bindGroup = device.createBindGroup({
            layout: mipLayout,
            entries: [
              { binding: 0, resource: mipmapSampler },
              { binding: 1, resource: srcView },
            ],
          })
          const pass = encoder.beginRenderPass({
            colorAttachments: [
              {
                view: dstView,
                loadOp: 'clear',
                storeOp: 'store',
                clearValue: { r: 0, g: 0, b: 0, a: 0 },
              },
            ],
          })
          pass.setPipeline(mipmapPipeline)
          pass.setBindGroup(0, bindGroup)
          pass.draw(3, 1, 0, 0)
          pass.end()
        }
        device.queue.submit([encoder.finish()])
      }

      return {
        texture,
        view: texture.createView(),
        bytes: estimateTextureBytes(texWidth, texHeight, mipLevelCount > 1),
      }
    } catch (error) {
      texture.destroy()
      throw error
    }
  }

  // 每帧严格消费 1 个有效上传任务；已取消的条目立即释放并跳过，不空耗帧。
  function pumpUploadQueue() {
    uploadFrame = null

    while (uploadQueue.length > 0) {
      const item = uploadQueue.shift()!
      if (item.options.isCancelled?.()) {
        closeUploadBitmaps(item.options)
        item.resolve(null)
        continue
      }

      if (!ensureReady() || !device || !tileBindGroupLayout || !dummyGainmapView) {
        closeUploadBitmaps(item.options)
        item.resolve(null)
        drainUploads()
        return
      }

      let baseTex: GPUTexture | null = null
      let gainTex: GPUTexture | null = null
      try {
        const texWidth = item.options.bitmap.width
        const texHeight = item.options.bitmap.height
        const uploadedBase = createMipmappedTexture(item.options.bitmap)
        baseTex = uploadedBase.texture

        let gainView: GPUTextureView | undefined
        let totalBytes = uploadedBase.bytes
        if (item.options.gainmapBitmap) {
          const uploadedGain = createMipmappedTexture(item.options.gainmapBitmap)
          gainTex = uploadedGain.texture
          gainView = uploadedGain.view
          totalBytes += uploadedGain.bytes
        }

        if (item.options.isCancelled?.()) {
          baseTex.destroy()
          gainTex?.destroy()
          item.resolve(null)
        } else {
          const bindGroup = device.createBindGroup({
            layout: tileBindGroupLayout,
            entries: [
              { binding: 0, resource: uploadedBase.view },
              { binding: 1, resource: gainView ?? dummyGainmapView },
            ],
          })

          item.resolve({
            x: item.options.x,
            y: item.options.y,
            width: item.options.width,
            height: item.options.height,
            texWidth,
            texHeight,
            texture: baseTex,
            textureView: uploadedBase.view,
            gainmapTexture: gainTex ?? undefined,
            gainmapTextureView: gainView,
            bindGroup,
            bytes: totalBytes,
          })
        }
      } catch (error) {
        baseTex?.destroy()
        gainTex?.destroy()
        item.reject(error)
      } finally {
        closeUploadBitmaps(item.options)
      }

      // 每帧最多完成一次真实瓦片上传，剩余任务顺延到下一帧。
      break
    }

    if (uploadQueue.length > 0 && uploadFrame === null) {
      uploadFrame = window.requestAnimationFrame(pumpUploadQueue)
    }
  }

  function uploadTile(tileOptions: TileUploadOptions): Promise<GpuTileTexture | null> {
    if (tileOptions.isCancelled?.() || !available || !ready) {
      closeUploadBitmaps(tileOptions)
      return Promise.resolve(null)
    }

    return new Promise((resolve, reject) => {
      const item: PendingUploadItem = { options: tileOptions, resolve, reject }
      if (tileOptions.priority === 'foreground') {
        const firstPrefetchIdx = uploadQueue.findIndex(
          (queued) => queued.options.priority === 'prefetch'
        )
        if (firstPrefetchIdx === -1) uploadQueue.push(item)
        else uploadQueue.splice(firstPrefetchIdx, 0, item)
      } else {
        uploadQueue.push(item)
      }

      if (uploadFrame === null) {
        uploadFrame = window.requestAnimationFrame(pumpUploadQueue)
      }
    })
  }

  function releaseTiles(tiles: GpuTileTexture[], entryContextGeneration: number) {
    if (entryContextGeneration === contextGeneration) {
      for (const tile of tiles) {
        tile.texture.destroy()
        tile.gainmapTexture?.destroy()
      }
    }
    tiles.length = 0
  }

  function releaseEntry(entry: GpuImageEntry | null | undefined) {
    if (!entry) return
    releaseTiles(entry.tiles, entry.contextGeneration)
  }

  function setHdrHeadroom(nextHeadroom: number) {
    const clamped =
      Number.isFinite(nextHeadroom) && nextHeadroom > 1.0 ? Math.min(nextHeadroom, 16.0) : 1.0
    if (Math.abs(clamped - hdrHeadroom) <= 0.005) return
    hdrHeadroom = clamped
    if (ensureReady()) {
      requestRender()
    }
  }

  function attachCanvas(nextCanvas: HTMLCanvasElement | null) {
    if (FORCE_NATIVE_IMG || canvas === nextCanvas) return
    initToken += 1
    const token = initToken
    drainUploads()
    releaseGpuResources()
    canvas = nextCanvas

    if (!canvas) {
      return
    }

    contextGeneration += 1
    if (typeof navigator === 'undefined' || !navigator.gpu) {
      markContextUnavailable()
      return
    }

    available = true
    void initializeWebGpuForCanvas(canvas, token)
  }

  function dispose() {
    disposed = true
    initToken += 1
    if (renderFrame !== null) {
      window.cancelAnimationFrame(renderFrame)
      renderFrame = null
    }
    flushPaintWaiters(false)
    drainUploads()
    attachCanvas(null)
    slotProvider = null
  }

  return {
    attachCanvas,
    getCanvas: () => canvas,
    hasCanvas: () => canvas !== null,
    setSlotProvider(provider) {
      slotProvider = provider
    },
    setHdrHeadroom,
    isAvailable: () => available,
    isHdrOutputSupported: () => hdrOutputSupported,
    ensureReady,
    getMaxTextureSize: () => maxTextureSize,
    getContextGeneration: () => contextGeneration,
    uploadTile,
    releaseEntry,
    releaseTiles,
    renderNow,
    requestRender,
    waitForNextPaint,
    clearCanvas,
    drainUploads,
    dispose,
  }
}
