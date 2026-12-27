export interface GainMapMetadata {
  readonly gainMapMin: readonly [number, number, number]
  readonly gainMapMax: readonly [number, number, number]
  readonly gamma: readonly [number, number, number]
  readonly baseOffset: readonly [number, number, number]
  readonly alternateOffset: readonly [number, number, number]
  readonly baseHdrHeadroom: number
  readonly alternateHdrHeadroom: number
  readonly backwardDirection: boolean
  readonly useBaseColorSpace: boolean
}

export interface ParsedUltraHdrJpeg {
  readonly primaryBytes: Uint8Array<ArrayBuffer>
  readonly gainmapBytes: Uint8Array<ArrayBuffer>
  readonly metadata: GainMapMetadata
}

interface MpfImageRange {
  readonly offset: number
  readonly size: number
}

const JPEG_MARKER_PREFIX = 0xff
const JPEG_MARKER_SOI = 0xd8
const JPEG_MARKER_EOI = 0xd9
const JPEG_MARKER_SOS = 0xda
const JPEG_MARKER_APP2 = 0xe2

const MPF_SIGNATURE = [0x4d, 0x50, 0x46, 0x00] as const // "MPF\0"
const ISO_21496_1_NAMESPACE = new TextEncoder().encode('urn:iso:std:iso:ts:21496:-1\0')

function hasPrefix(
  bytes: Uint8Array,
  offset: number,
  prefix: readonly number[] | Uint8Array
): boolean {
  if (offset + prefix.length > bytes.length) return false
  for (let i = 0; i < prefix.length; i += 1) {
    if (bytes[offset + i] !== prefix[i]) return false
  }
  return true
}

function isStandaloneMarker(marker: number): boolean {
  return marker === 0x00 || marker === 0x01 || (marker >= 0xd0 && marker <= 0xd9)
}

function findInApp2Segments<T>(
  bytes: Uint8Array,
  startOffset: number,
  endOffset: number,
  matcher: (payloadOffset: number, payloadLength: number) => T | null
): T | null {
  if (
    endOffset - startOffset < 4 ||
    bytes[startOffset] !== JPEG_MARKER_PREFIX ||
    bytes[startOffset + 1] !== JPEG_MARKER_SOI
  ) {
    return null
  }

  let i = startOffset + 2
  while (i + 1 < endOffset) {
    if (bytes[i] !== JPEG_MARKER_PREFIX) return null
    while (i < endOffset && bytes[i] === JPEG_MARKER_PREFIX) i += 1
    if (i >= endOffset) return null

    const marker = bytes[i++]
    if (marker === JPEG_MARKER_SOS || marker === JPEG_MARKER_EOI) return null
    if (isStandaloneMarker(marker)) continue
    if (i + 1 >= endOffset) return null

    const segmentLength = (bytes[i] << 8) | bytes[i + 1]
    if (segmentLength < 2 || i + segmentLength > endOffset) return null

    if (marker === JPEG_MARKER_APP2) {
      const payloadOffset = i + 2
      const payloadLength = segmentLength - 2
      const matched = matcher(payloadOffset, payloadLength)
      if (matched !== null) return matched
    }

    i += segmentLength
  }

  return null
}

function parseMpfEntries(
  view: DataView,
  bytes: Uint8Array,
  payloadOffset: number,
  payloadLength: number
): MpfImageRange[] | null {
  if (payloadLength < 16 || !hasPrefix(bytes, payloadOffset, MPF_SIGNATURE)) {
    return null
  }

  // MPF 偏移量均相对 TIFF 头起始位置（"MPF\0" 之后的第一个字节）。
  const tiffBase = payloadOffset + 4
  const payloadEnd = payloadOffset + payloadLength
  if (tiffBase + 8 > payloadEnd) return null

  const byteOrder = view.getUint16(tiffBase, false)
  let littleEndian: boolean
  if (byteOrder === 0x4d4d) {
    littleEndian = false
  } else if (byteOrder === 0x4949) {
    littleEndian = true
  } else {
    return null
  }

  if (view.getUint16(tiffBase + 2, littleEndian) !== 0x002a) return null
  const ifdRelOffset = view.getUint32(tiffBase + 4, littleEndian)
  const ifdOffset = tiffBase + ifdRelOffset
  if (ifdOffset + 2 > payloadEnd) return null

  const entryCount = view.getUint16(ifdOffset, littleEndian)
  let imageCount = 0
  let mpEntryOffset = -1
  let mpEntryByteLength = 0

  for (let idx = 0; idx < entryCount; idx += 1) {
    const entryPos = ifdOffset + 2 + idx * 12
    if (entryPos + 12 > payloadEnd) break
    const tag = view.getUint16(entryPos, littleEndian)
    const count = view.getUint32(entryPos + 4, littleEndian)
    const valueOrOffset = view.getUint32(entryPos + 8, littleEndian)

    if (tag === 0xb001) {
      imageCount = valueOrOffset
    } else if (tag === 0xb002) {
      mpEntryByteLength = count
      mpEntryOffset = tiffBase + valueOrOffset
    }
  }

  if (mpEntryOffset < tiffBase || mpEntryByteLength < 32) return null
  const maxEntries = Math.floor(Math.min(mpEntryByteLength, payloadEnd - mpEntryOffset) / 16)
  const count = imageCount > 0 ? Math.min(imageCount, maxEntries) : maxEntries
  if (count < 2) return null

  const ranges: MpfImageRange[] = []
  for (let idx = 0; idx < count; idx += 1) {
    const pos = mpEntryOffset + idx * 16
    if (pos + 16 > payloadEnd) break
    const size = view.getUint32(pos + 4, littleEndian)
    const relOffset = view.getUint32(pos + 8, littleEndian)
    const absOffset = idx === 0 ? 0 : tiffBase + relOffset
    ranges.push({ offset: absOffset, size })
  }
  return ranges
}

function parseIso21496Metadata(
  view: DataView,
  bodyOffset: number,
  bodyLength: number
): GainMapMetadata | null {
  // 最小版本(2) + 写入版本(2) + flags(1)；主图里的 4 字节空占位段会在这里直接被过滤。
  if (bodyLength < 5) return null

  const minimumVersion = view.getUint16(bodyOffset, false)
  if (minimumVersion !== 0) return null

  const flags = view.getUint8(bodyOffset + 4)
  const isMultiChannel = (flags & 0x80) !== 0
  const useBaseColorSpace = (flags & 0x40) !== 0
  const useCommonDenominator = (flags & 0x08) !== 0
  const backwardDirection = (flags & 0x04) !== 0
  // 仅重建前向 SDR 底图 + 主图色域（本项目导出格式），遇到反向/异色域变体直接退回 SDR 底图。
  if (backwardDirection || !useBaseColorSpace) return null
  const channelCount = isMultiChannel ? 3 : 1

  let cursor = bodyOffset + 5
  const bodyEnd = bodyOffset + bodyLength

  const readU32 = (): number | null => {
    if (cursor + 4 > bodyEnd) return null
    const value = view.getUint32(cursor, false)
    cursor += 4
    return value
  }
  const readS32 = (): number | null => {
    if (cursor + 4 > bodyEnd) return null
    const value = view.getInt32(cursor, false)
    cursor += 4
    return value
  }

  let baseHdrHeadroom: number
  let alternateHdrHeadroom: number
  const gainMapMin: [number, number, number] = [0, 0, 0]
  const gainMapMax: [number, number, number] = [0, 0, 0]
  const gamma: [number, number, number] = [1, 1, 1]
  const baseOffset: [number, number, number] = [0, 0, 0]
  const alternateOffset: [number, number, number] = [0, 0, 0]

  if (useCommonDenominator) {
    const denom = readU32()
    const baseN = readU32()
    const altN = readU32()
    if (!denom || baseN === null || altN === null) return null
    baseHdrHeadroom = baseN / denom
    alternateHdrHeadroom = altN / denom

    for (let c = 0; c < channelCount; c += 1) {
      const minN = readS32()
      const maxN = readS32()
      const gammaN = readU32()
      const baseOffN = readS32()
      const altOffN = readS32()
      if (
        minN === null ||
        maxN === null ||
        gammaN === null ||
        baseOffN === null ||
        altOffN === null
      ) {
        return null
      }
      gainMapMin[c] = minN / denom
      gainMapMax[c] = maxN / denom
      gamma[c] = gammaN / denom
      baseOffset[c] = baseOffN / denom
      alternateOffset[c] = altOffN / denom
    }
  } else {
    const baseN = readU32()
    const baseD = readU32()
    const altN = readU32()
    const altD = readU32()
    if (baseN === null || !baseD || altN === null || !altD) return null
    baseHdrHeadroom = baseN / baseD
    alternateHdrHeadroom = altN / altD

    for (let c = 0; c < channelCount; c += 1) {
      const minN = readS32()
      const minD = readU32()
      const maxN = readS32()
      const maxD = readU32()
      const gammaN = readU32()
      const gammaD = readU32()
      const baseOffN = readS32()
      const baseOffD = readU32()
      const altOffN = readS32()
      const altOffD = readU32()
      if (
        minN === null ||
        !minD ||
        maxN === null ||
        !maxD ||
        gammaN === null ||
        !gammaD ||
        baseOffN === null ||
        !baseOffD ||
        altOffN === null ||
        !altOffD
      ) {
        return null
      }
      gainMapMin[c] = minN / minD
      gainMapMax[c] = maxN / maxD
      gamma[c] = gammaN / gammaD
      baseOffset[c] = baseOffN / baseOffD
      alternateOffset[c] = altOffN / altOffD
    }
  }

  if (channelCount === 1) {
    gainMapMin[1] = gainMapMin[0]
    gainMapMin[2] = gainMapMin[0]
    gainMapMax[1] = gainMapMax[0]
    gainMapMax[2] = gainMapMax[0]
    gamma[1] = gamma[0]
    gamma[2] = gamma[0]
    baseOffset[1] = baseOffset[0]
    baseOffset[2] = baseOffset[0]
    alternateOffset[1] = alternateOffset[0]
    alternateOffset[2] = alternateOffset[0]
  }

  if (
    !Number.isFinite(baseHdrHeadroom) ||
    !Number.isFinite(alternateHdrHeadroom) ||
    gamma.some((value) => !Number.isFinite(value) || value <= 0) ||
    gainMapMin.some((value) => !Number.isFinite(value)) ||
    gainMapMax.some((value) => !Number.isFinite(value)) ||
    baseOffset.some((value) => !Number.isFinite(value)) ||
    alternateOffset.some((value) => !Number.isFinite(value))
  ) {
    return null
  }

  return {
    gainMapMin,
    gainMapMax,
    gamma,
    baseOffset,
    alternateOffset,
    baseHdrHeadroom,
    alternateHdrHeadroom,
    backwardDirection,
    useBaseColorSpace,
  }
}

/**
 * 解析遵循 MPF + ISO 21496-1 的 Ultra HDR JPEG。
 * 非 JPEG 或普通 SDR JPEG 会直接返回 null，避免额外内存拷贝。
 */
export function parseUltraHdrJpeg(buffer: ArrayBuffer): ParsedUltraHdrJpeg | null {
  const bytes = new Uint8Array(buffer)
  if (bytes.length < 64 || bytes[0] !== JPEG_MARKER_PREFIX || bytes[1] !== JPEG_MARKER_SOI) {
    return null
  }

  const view = new DataView(buffer)
  const mpfRanges = findInApp2Segments(bytes, 0, bytes.length, (payloadOffset, payloadLength) =>
    parseMpfEntries(view, bytes, payloadOffset, payloadLength)
  )

  if (!mpfRanges || mpfRanges.length < 2) return null

  const primaryRange = mpfRanges[0]
  for (let idx = 1; idx < mpfRanges.length; idx += 1) {
    const secondary = mpfRanges[idx]
    const secStart = secondary.offset
    const secEnd = secStart + secondary.size
    if (
      secondary.size < 32 ||
      secStart <= 0 ||
      secEnd > bytes.length ||
      bytes[secStart] !== JPEG_MARKER_PREFIX ||
      bytes[secStart + 1] !== JPEG_MARKER_SOI
    ) {
      continue
    }

    const metadata = findInApp2Segments(bytes, secStart, secEnd, (payloadOffset, payloadLength) => {
      if (!hasPrefix(bytes, payloadOffset, ISO_21496_1_NAMESPACE)) return null
      const bodyOffset = payloadOffset + ISO_21496_1_NAMESPACE.length
      const bodyLength = payloadLength - ISO_21496_1_NAMESPACE.length
      return parseIso21496Metadata(view, bodyOffset, bodyLength)
    })

    if (!metadata) continue

    const primaryEnd =
      primaryRange.size > 0 && primaryRange.size <= secStart ? primaryRange.size : secStart
    return {
      primaryBytes: bytes.subarray(0, primaryEnd),
      gainmapBytes: bytes.subarray(secStart, secEnd),
      metadata,
    }
  }

  return null
}
