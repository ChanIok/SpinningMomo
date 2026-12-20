import { estimateTextureBytes } from './lightboxPhotoPolicy'

export type UploadPriority = 'foreground' | 'prefetch'

export interface GpuTileTexture {
  x: number
  y: number
  width: number
  height: number
  texWidth: number
  texHeight: number
  texture: WebGLTexture
  bytes: number
}

export interface GpuImageEntry {
  url: string
  tier: 'l1' | 'l2'
  sourceWidth: number
  sourceHeight: number
  tiles: GpuTileTexture[]
  bytes: number
  contextGeneration: number
}

export interface WebglClipRect {
  x: number
  y: number
  width: number
  height: number
}

export interface WebglRenderSlot {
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
  clipRect?: WebglClipRect
}

export interface TileUploadOptions {
  bitmap: ImageBitmap
  x: number
  y: number
  width: number
  height: number
  priority: UploadPriority
  isCancelled?: () => boolean
}

export interface LightboxWebglSurfaceOptions {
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

const VERTEX_SHADER_SOURCE = `#version 300 es
in vec2 a_position;
in vec2 a_texcoord;
out vec2 v_texcoord;

void main() {
  gl_Position = vec4(a_position, 0.0, 1.0);
  v_texcoord = a_texcoord;
}
`

const FRAGMENT_SHADER_SOURCE = `#version 300 es
precision highp float;

uniform sampler2D u_texture;
in vec2 v_texcoord;
out vec4 outColor;

void main() {
  outColor = texture(u_texture, v_texcoord);
}
`

const DEFAULT_MAX_TEXTURE_SIZE = 4096

export interface LightboxWebglSurface {
  attachCanvas: (canvas: HTMLCanvasElement | null) => void
  getCanvas: () => HTMLCanvasElement | null
  hasCanvas: () => boolean
  setSlotProvider: (provider: (() => WebglRenderSlot[]) | null) => void
  isAvailable: () => boolean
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

/**
 * 纯 WebGL2 渲染与纹理上传引擎。
 *
 * 职责严格收敛：
 * - 独占 WebGL2 context、shader 与缓冲区；
 * - 统一主线程 rAF 上传闸门：无论多少 Worker 并行，每帧严格最多上传 1 次纹理，前景优先于预热；
 * - 多槽位绘制：桌面单槽、移动端滑页同时绘制 [prev, current, next]，并自动裁剪视口外瓦片；
 * - 不关心图库索引、翻页方向、停留时间或任何业务缓存策略。
 */
export function createLightboxWebglSurface(
  options: LightboxWebglSurfaceOptions = {}
): LightboxWebglSurface {
  const { onCanvasAttached, onFrameRendered, onContextLost, onContextRestored } = options

  let canvas: HTMLCanvasElement | null = null
  let gl: WebGL2RenderingContext | null = null
  let program: WebGLProgram | null = null
  let positionBuffer: WebGLBuffer | null = null
  let texcoordBuffer: WebGLBuffer | null = null
  let positionLocation = -1
  let texcoordLocation = -1
  let textureLocation: WebGLUniformLocation | null = null
  let available = true
  let maxTextureSize = DEFAULT_MAX_TEXTURE_SIZE
  let contextGeneration = 1

  let slotProvider: (() => WebglRenderSlot[]) | null = null
  let renderFrame: number | null = null
  let paintWaiters: Array<(painted: boolean) => void> = []

  let uploadQueue: PendingUploadItem[] = []
  let uploadFrame: number | null = null

  // 复用 8 个浮点数的顶点坐标缓冲，避免每帧每块瓦片触发 Float32Array 分配。
  const scratchPositions = new Float32Array(8)

  function compileShader(type: GLenum, source: string): WebGLShader | null {
    if (!gl) return null
    const shader = gl.createShader(type)
    if (!shader) return null
    gl.shaderSource(shader, source)
    gl.compileShader(shader)
    if (!gl.getShaderParameter(shader, gl.COMPILE_STATUS)) {
      gl.deleteShader(shader)
      return null
    }
    return shader
  }

  function releaseGlObjects() {
    if (!gl) return
    if (!gl.isContextLost()) {
      if (positionBuffer) gl.deleteBuffer(positionBuffer)
      if (texcoordBuffer) gl.deleteBuffer(texcoordBuffer)
      if (program) gl.deleteProgram(program)
    }
    positionBuffer = null
    texcoordBuffer = null
    program = null
    textureLocation = null
    positionLocation = -1
    texcoordLocation = -1
    gl = null
  }

  function drainUploads() {
    if (uploadFrame !== null) {
      window.cancelAnimationFrame(uploadFrame)
      uploadFrame = null
    }
    const items = uploadQueue
    uploadQueue = []
    for (const item of items) {
      item.options.bitmap.close()
      item.resolve(null)
    }
  }

  function flushPaintWaiters(painted: boolean) {
    if (paintWaiters.length === 0) return
    const waiters = paintWaiters
    paintWaiters = []
    for (const resolve of waiters) resolve(painted)
  }

  function markContextUnavailable() {
    if (!available && !gl) return
    available = false
    contextGeneration += 1
    drainUploads()
    releaseGlObjects()
    flushPaintWaiters(false)
    onContextLost?.()
  }

  function ensureReady(): boolean {
    if (!available) return false
    if (gl?.isContextLost()) {
      markContextUnavailable()
      return false
    }
    if (gl) return Boolean(program && positionBuffer && texcoordBuffer && textureLocation)
    if (!canvas) return false

    gl = canvas.getContext('webgl2', {
      alpha: true,
      antialias: false,
      depth: false,
      premultipliedAlpha: false,
    })
    if (!gl) {
      available = false
      return false
    }

    const vertexShader = compileShader(gl.VERTEX_SHADER, VERTEX_SHADER_SOURCE)
    const fragmentShader = compileShader(gl.FRAGMENT_SHADER, FRAGMENT_SHADER_SOURCE)
    if (!vertexShader || !fragmentShader) {
      if (vertexShader) gl.deleteShader(vertexShader)
      if (fragmentShader) gl.deleteShader(fragmentShader)
      available = false
      releaseGlObjects()
      return false
    }

    program = gl.createProgram()
    if (!program) {
      gl.deleteShader(vertexShader)
      gl.deleteShader(fragmentShader)
      available = false
      releaseGlObjects()
      return false
    }
    gl.attachShader(program, vertexShader)
    gl.attachShader(program, fragmentShader)
    gl.linkProgram(program)
    gl.deleteShader(vertexShader)
    gl.deleteShader(fragmentShader)
    if (!gl.getProgramParameter(program, gl.LINK_STATUS)) {
      available = false
      releaseGlObjects()
      return false
    }

    positionBuffer = gl.createBuffer()
    texcoordBuffer = gl.createBuffer()
    positionLocation = gl.getAttribLocation(program, 'a_position')
    texcoordLocation = gl.getAttribLocation(program, 'a_texcoord')
    textureLocation = gl.getUniformLocation(program, 'u_texture')
    if (
      !positionBuffer ||
      !texcoordBuffer ||
      positionLocation < 0 ||
      texcoordLocation < 0 ||
      !textureLocation
    ) {
      available = false
      releaseGlObjects()
      return false
    }

    const reportedMaxTex = gl.getParameter(gl.MAX_TEXTURE_SIZE)
    maxTextureSize =
      typeof reportedMaxTex === 'number' && reportedMaxTex >= 1024
        ? reportedMaxTex
        : DEFAULT_MAX_TEXTURE_SIZE

    gl.pixelStorei(gl.UNPACK_FLIP_Y_WEBGL, 1)
    gl.useProgram(program)
    gl.uniform1i(textureLocation, 0)
    gl.enableVertexAttribArray(positionLocation)
    gl.enableVertexAttribArray(texcoordLocation)

    // UV 坐标在所有瓦片间恒定，初始化时一次性提交到静态缓冲。
    gl.bindBuffer(gl.ARRAY_BUFFER, texcoordBuffer)
    gl.bufferData(gl.ARRAY_BUFFER, new Float32Array([0, 0, 1, 0, 0, 1, 1, 1]), gl.STATIC_DRAW)

    if (gl.getError() !== gl.NO_ERROR) {
      available = false
      releaseGlObjects()
      return false
    }
    return true
  }

  function resizeCanvas(): {
    cssWidth: number
    cssHeight: number
    pixelWidth: number
    pixelHeight: number
  } | null {
    if (!canvas || !gl) return null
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
    gl.viewport(0, 0, pixelWidth, pixelHeight)
    return { cssWidth, cssHeight, pixelWidth, pixelHeight }
  }

  function clearCanvas() {
    if (!gl || !canvas || gl.isContextLost()) return
    const size = resizeCanvas()
    if (!size) return
    gl.disable(gl.SCISSOR_TEST)
    gl.clearColor(0, 0, 0, 0)
    gl.clear(gl.COLOR_BUFFER_BIT)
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

  function drawSlot(
    slot: WebglRenderSlot,
    canvasWidth: number,
    canvasHeight: number,
    pixelWidth: number,
    pixelHeight: number
  ): boolean {
    if (!gl || !program || !positionBuffer || !texcoordBuffer) return false
    const { entry, offsetX, offsetY, scale, rotationDegrees, clipRect } = slot
    if (
      entry.contextGeneration !== contextGeneration ||
      entry.tiles.length === 0 ||
      !Number.isFinite(scale) ||
      scale <= 0
    ) {
      return false
    }

    let cullLeft = 0
    let cullTop = 0
    let cullRight = canvasWidth
    let cullBottom = canvasHeight
    let scissorActive = false

    if (clipRect) {
      cullLeft = Math.max(0, clipRect.x)
      cullTop = Math.max(0, clipRect.y)
      cullRight = Math.min(canvasWidth, clipRect.x + clipRect.width)
      cullBottom = Math.min(canvasHeight, clipRect.y + clipRect.height)
      if (cullRight <= cullLeft || cullBottom <= cullTop) {
        return false
      }

      const scaleX = pixelWidth / canvasWidth
      const scaleY = pixelHeight / canvasHeight
      const scX = Math.floor(cullLeft * scaleX)
      const scW = Math.max(0, Math.ceil(cullRight * scaleX) - scX)
      const scY = Math.floor((canvasHeight - cullBottom) * scaleY)
      const scH = Math.max(0, Math.ceil((canvasHeight - cullTop) * scaleY) - scY)
      if (scW <= 0 || scH <= 0) {
        return false
      }
      gl.enable(gl.SCISSOR_TEST)
      gl.scissor(scX, scY, scW, scH)
      scissorActive = true
    }

    let drewAnyTile = false
    try {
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

        // 视口与页槽裁剪：完全落在可见裁剪区外的瓦片直接跳过 drawCall。
        const minX = Math.min(x0, x1, x2, x3)
        const maxX = Math.max(x0, x1, x2, x3)
        const minY = Math.min(y0, y1, y2, y3)
        const maxY = Math.max(y0, y1, y2, y3)
        if (maxX < cullLeft || minX > cullRight || maxY < cullTop || minY > cullBottom) {
          continue
        }

        scratchPositions[0] = (x0 / canvasWidth) * 2 - 1
        scratchPositions[1] = 1 - (y0 / canvasHeight) * 2
        scratchPositions[2] = (x1 / canvasWidth) * 2 - 1
        scratchPositions[3] = 1 - (y1 / canvasHeight) * 2
        scratchPositions[4] = (x2 / canvasWidth) * 2 - 1
        scratchPositions[5] = 1 - (y2 / canvasHeight) * 2
        scratchPositions[6] = (x3 / canvasWidth) * 2 - 1
        scratchPositions[7] = 1 - (y3 / canvasHeight) * 2

        gl.bindBuffer(gl.ARRAY_BUFFER, positionBuffer)
        gl.bufferData(gl.ARRAY_BUFFER, scratchPositions, gl.STREAM_DRAW)
        gl.vertexAttribPointer(positionLocation, 2, gl.FLOAT, false, 0, 0)
        gl.activeTexture(gl.TEXTURE0)
        gl.bindTexture(gl.TEXTURE_2D, tile.texture)
        gl.drawArrays(gl.TRIANGLE_STRIP, 0, 4)
        drewAnyTile = true
      }
    } finally {
      if (scissorActive) {
        gl.disable(gl.SCISSOR_TEST)
      }
    }
    return drewAnyTile
  }

  function renderNow(): boolean {
    // 同步重绘已覆盖待执行的 rAF 帧，取消重复调度并统一唤醒等待首帧绘制的调用方。
    if (renderFrame !== null) {
      window.cancelAnimationFrame(renderFrame)
      renderFrame = null
    }
    if (!ensureReady() || !gl || !program || !texcoordBuffer) {
      flushPaintWaiters(false)
      return false
    }
    const size = resizeCanvas()
    if (!size) {
      flushPaintWaiters(false)
      return false
    }

    const slots = slotProvider ? slotProvider() : []
    gl.disable(gl.SCISSOR_TEST)
    gl.clearColor(0, 0, 0, 0)
    gl.clear(gl.COLOR_BUFFER_BIT)

    const paintedSlotIds = new Set<string>()
    let drewAny = false
    if (slots.length > 0) {
      gl.useProgram(program)
      gl.bindBuffer(gl.ARRAY_BUFFER, texcoordBuffer)
      gl.vertexAttribPointer(texcoordLocation, 2, gl.FLOAT, false, 0, 0)
      for (const slot of slots) {
        if (drawSlot(slot, size.cssWidth, size.cssHeight, size.pixelWidth, size.pixelHeight)) {
          drewAny = true
          if (slot.id) paintedSlotIds.add(slot.id)
        }
      }
    }

    if (gl.isContextLost() || gl.getError() !== gl.NO_ERROR) {
      markContextUnavailable()
      return false
    }
    onFrameRendered?.(paintedSlotIds)
    flushPaintWaiters(drewAny)
    return drewAny
  }

  function requestRender() {
    if (renderFrame !== null) return
    renderFrame = window.requestAnimationFrame(() => {
      renderFrame = null
      renderNow()
    })
  }

  function waitForNextPaint(): Promise<boolean> {
    return new Promise((resolve) => {
      paintWaiters.push(resolve)
      requestRender()
    })
  }

  // 每帧严格消费 1 个有效上传任务；已取消的条目立即释放并跳过，不空耗帧。
  function pumpUploadQueue() {
    uploadFrame = null

    while (uploadQueue.length > 0) {
      const item = uploadQueue.shift()!
      if (item.options.isCancelled?.()) {
        item.options.bitmap.close()
        item.resolve(null)
        continue
      }

      if (!ensureReady() || !gl) {
        item.options.bitmap.close()
        item.resolve(null)
        drainUploads()
        return
      }

      let texture: WebGLTexture | null = null
      try {
        texture = gl.createTexture()
        if (!texture) throw new Error('Failed to create lightbox WebGL texture')

        const texWidth = item.options.bitmap.width
        const texHeight = item.options.bitmap.height
        gl.bindTexture(gl.TEXTURE_2D, texture)
        gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR_MIPMAP_LINEAR)
        gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.LINEAR)
        gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE)
        gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE)
        gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, item.options.bitmap)
        gl.generateMipmap(gl.TEXTURE_2D)

        if (gl.isContextLost() || gl.getError() !== gl.NO_ERROR) {
          throw new Error('WebGL error during lightbox texture upload')
        }

        if (item.options.isCancelled?.()) {
          gl.deleteTexture(texture)
          item.resolve(null)
        } else {
          item.resolve({
            x: item.options.x,
            y: item.options.y,
            width: item.options.width,
            height: item.options.height,
            texWidth,
            texHeight,
            texture,
            bytes: estimateTextureBytes(texWidth, texHeight, true),
          })
        }
      } catch (error) {
        if (texture && gl && !gl.isContextLost()) {
          gl.deleteTexture(texture)
        }
        if (gl?.isContextLost()) {
          markContextUnavailable()
        }
        item.reject(error)
      } finally {
        item.options.bitmap.close()
      }

      // 每帧最多完成一次真实纹理上传，剩余任务顺延到下一帧。
      break
    }

    if (uploadQueue.length > 0 && uploadFrame === null) {
      uploadFrame = window.requestAnimationFrame(pumpUploadQueue)
    }
  }

  function uploadTile(tileOptions: TileUploadOptions): Promise<GpuTileTexture | null> {
    if (tileOptions.isCancelled?.() || !available) {
      tileOptions.bitmap.close()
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
    if (gl && !gl.isContextLost() && entryContextGeneration === contextGeneration) {
      for (const tile of tiles) {
        gl.deleteTexture(tile.texture)
      }
    }
    tiles.length = 0
  }

  function releaseEntry(entry: GpuImageEntry | null | undefined) {
    if (!entry) return
    releaseTiles(entry.tiles, entry.contextGeneration)
  }

  function handleContextLost(event: Event) {
    event.preventDefault()
    markContextUnavailable()
  }

  function handleContextRestored() {
    available = true
    contextGeneration += 1
    onContextRestored?.()
  }

  function attachCanvas(nextCanvas: HTMLCanvasElement | null) {
    if (canvas === nextCanvas) return
    if (canvas) {
      canvas.removeEventListener('webglcontextlost', handleContextLost)
      canvas.removeEventListener('webglcontextrestored', handleContextRestored)
    }
    drainUploads()
    releaseGlObjects()
    canvas = nextCanvas
    if (canvas) {
      contextGeneration += 1
      available = true
      canvas.addEventListener('webglcontextlost', handleContextLost)
      canvas.addEventListener('webglcontextrestored', handleContextRestored)
      onCanvasAttached?.()
    }
  }

  function dispose() {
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
    isAvailable: () => available,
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
