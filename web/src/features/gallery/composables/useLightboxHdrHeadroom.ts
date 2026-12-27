import { onScopeDispose } from 'vue'
import { isWebView } from '@/core/env'
import { call, on, off } from '@/core/rpc'

interface DisplayHdrInfoPayload {
  hdrActive?: boolean
  maxLuminanceNits?: number
  sdrWhiteLevelNits?: number
  hdrHeadroom?: number
}

// 浏览器端无法直接读出显示器物理余量；检测到 HDR 屏时给出保守默认余量。
const BROWSER_DEFAULT_HDR_HEADROOM = 4.0

function normalizeHeadroom(value: unknown, hdrActive: boolean): number {
  if (!hdrActive) return 1.0
  if (typeof value === 'number' && Number.isFinite(value) && value >= 1.0) {
    return Math.min(value, 16.0)
  }
  return BROWSER_DEFAULT_HDR_HEADROOM
}

/**
 * 订阅当前显示器的 HDR 高光余量（headroom）：
 * - WebView2 桌面端通过后端 DXGI + Windows SDR 白电平获取精确余量，并在跨屏或调节亮度滑块时实时同步；
 * - 普通浏览器端通过 CSS `(dynamic-range: high)` 媒体查询切换 SDR / 默认 HDR 余量。
 */
export function useLightboxHdrHeadroom(onChange: (headroom: number) => void) {
  let disposed = false
  let currentHeadroom = 1.0

  const emitHeadroom = (nextHeadroom: number) => {
    if (disposed) return
    if (Math.abs(nextHeadroom - currentHeadroom) <= 0.005) return
    currentHeadroom = nextHeadroom
    onChange(nextHeadroom)
  }

  const applyPayload = (payload: unknown) => {
    if (!payload || typeof payload !== 'object') return
    const info = payload as DisplayHdrInfoPayload
    emitHeadroom(normalizeHeadroom(info.hdrHeadroom, info.hdrActive === true))
  }

  const mediaQuery =
    typeof window !== 'undefined' && typeof window.matchMedia === 'function'
      ? window.matchMedia('(dynamic-range: high)')
      : null

  if (isWebView()) {
    let syncVersion = 0

    const handleDisplayHdrChanged = (payload: unknown) => {
      syncVersion += 1
      applyPayload(payload)
    }

    const refreshFromHost = () => {
      const requestVersion = ++syncVersion
      void call<DisplayHdrInfoPayload>('webview.getDisplayHdrInfo')
        .then((payload) => {
          if (requestVersion !== syncVersion) return
          applyPayload(payload)
        })
        .catch((error: unknown) => {
          console.warn('[gallery:lightbox] Failed to query display HDR info:', error)
        })
    }

    on('window.displayHdrChanged', handleDisplayHdrChanged)
    mediaQuery?.addEventListener('change', refreshFromHost)
    refreshFromHost()

    onScopeDispose(() => {
      disposed = true
      syncVersion += 1
      off('window.displayHdrChanged', handleDisplayHdrChanged)
      mediaQuery?.removeEventListener('change', refreshFromHost)
    })
    return
  }

  const syncFromMediaQuery = () => {
    emitHeadroom(mediaQuery?.matches ? BROWSER_DEFAULT_HDR_HEADROOM : 1.0)
  }

  syncFromMediaQuery()
  mediaQuery?.addEventListener('change', syncFromMediaQuery)

  onScopeDispose(() => {
    disposed = true
    mediaQuery?.removeEventListener('change', syncFromMediaQuery)
  })
}
