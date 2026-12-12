import type { TransportMethods } from './types'
import {
  JsonRpcError,
  JsonRpcErrorCode,
  type JsonRpcRequest,
  type JsonRpcNotification,
  type TransportStats,
} from '../types'

/**
 * 创建 HTTP 传输方法集合
 */
export function createHttpTransport(): TransportMethods {
  const eventHandlers = new Map<string, Set<(params: unknown) => void>>()
  let nextId = 1
  const isDebugMode = import.meta.env.DEV
  let eventSource: EventSource | null = null
  let isInitialized = false

  function isHttpAvailable(): boolean {
    return typeof window !== 'undefined' && typeof fetch !== 'undefined'
  }

  function ensureEventSourceConnected(): void {
    if (!eventSource || eventSource.readyState === EventSource.CLOSED) {
      connectEventSource()
    }
  }

  function connectEventSource(): void {
    try {
      eventSource = new EventSource('/sse')

      eventSource.onmessage = (event) => {
        try {
          const message = JSON.parse(event.data)
          if (isValidJsonRpcNotification(message)) {
            handleNotification(message)
          }
        } catch (error) {
          console.error('[rpc:http] Failed to parse SSE message:', error)
        }
      }

      eventSource.onerror = (error) => {
        console.error('[rpc:http] SSE connection error:', error)
      }

      eventSource.onopen = () => {
        if (isDebugMode) console.debug('[rpc:http] SSE connected')
      }
    } catch (error) {
      console.error('[rpc:http] Failed to create EventSource:', error)
    }
  }

  function isValidJsonRpcNotification(message: unknown): boolean {
    if (typeof message !== 'object' || !message) return false

    const msg = message as Record<string, unknown>

    return (
      msg.jsonrpc === '2.0' && 'method' in msg && typeof msg.method === 'string' && !('id' in msg)
    )
  }

  function handleNotification(notification: JsonRpcNotification): void {
    const handlers = eventHandlers.get(notification.method)
    if (handlers && handlers.size > 0) {
      handlers.forEach((handler) => {
        try {
          handler(notification.params)
        } catch (error) {
          console.error(`[rpc:http] Error in event handler for ${notification.method}:`, error)
        }
      })
      if (isDebugMode) {
        console.debug('[rpc:http] Event received:', notification.method, notification.params)
      }
    } else {
      if (isDebugMode) console.debug('[rpc:http] No handlers for event:', notification.method)
    }
  }

  // 返回 TransportMethods 接口实现
  return {
    call: async <T>(method: string, params?: unknown, timeout = 10000): Promise<T> => {
      return new Promise((resolve, reject) => {
        if (!isHttpAvailable()) {
          reject(new JsonRpcError(JsonRpcErrorCode.TRANSPORT_UNAVAILABLE, 'HTTP not available'))
          return
        }

        const id = nextId++
        const request: JsonRpcRequest = {
          jsonrpc: '2.0',
          method,
          params,
          id,
        }

        // 设置超时 (timeout=0 表示永不超时)
        const abortController = new AbortController()
        let timeoutHandle: ReturnType<typeof setTimeout> | null = null

        if (timeout > 0) {
          timeoutHandle = setTimeout(() => {
            abortController.abort()
            reject(
              new JsonRpcError(JsonRpcErrorCode.TIMEOUT, `Request timeout: ${method}`, {
                method,
                timeout,
              })
            )
          }, timeout)
        }

        // 发送 HTTP 请求
        fetch('/rpc', {
          method: 'POST',
          headers: {
            'Content-Type': 'application/json',
          },
          body: JSON.stringify(request),
          signal: abortController.signal,
        })
          .then((response) => {
            if (timeoutHandle) clearTimeout(timeoutHandle)

            if (!response.ok) {
              throw new JsonRpcError(
                JsonRpcErrorCode.INTERNAL_ERROR,
                `HTTP ${response.status}: ${response.statusText}`
              )
            }

            return response.json()
          })
          .then((responseJson) => {
            if (responseJson.error) {
              reject(
                new JsonRpcError(
                  responseJson.error.code as JsonRpcErrorCode,
                  responseJson.error.message,
                  responseJson.error.data
                )
              )
            } else {
              resolve(responseJson.result as T)
            }

            if (isDebugMode) console.debug('[rpc:http] RPC response:', method, responseJson)
          })
          .catch((error: unknown) => {
            if (timeoutHandle) clearTimeout(timeoutHandle)

            if (error instanceof Error && error.name === 'AbortError') {
              // 超时已经处理过了，不需要再次 reject
              return
            }

            if (error instanceof JsonRpcError) {
              reject(error)
              return
            }

            if (error instanceof SyntaxError) {
              reject(
                new JsonRpcError(JsonRpcErrorCode.PARSE_ERROR, 'Failed to parse RPC response', {
                  method,
                  originalError: error,
                })
              )
              return
            }

            const errorMessage = error instanceof Error ? error.message : String(error)
            reject(
              new JsonRpcError(
                JsonRpcErrorCode.TRANSPORT_UNAVAILABLE,
                `Network error: ${errorMessage}`,
                { method, originalError: error }
              )
            )
          })

        if (isDebugMode) console.debug('[rpc:http] RPC call:', method, params)
      })
    },

    callWithAdditionalObjects: async <T>(): Promise<T> => {
      throw new JsonRpcError(
        JsonRpcErrorCode.TRANSPORT_UNAVAILABLE,
        'Additional WebView objects are unavailable over HTTP'
      )
    },

    on: (method: string, handler: (params: unknown) => void): void => {
      if (!eventHandlers.has(method)) {
        eventHandlers.set(method, new Set())
      }
      eventHandlers.get(method)!.add(handler)

      // 确保 SSE 连接已建立
      ensureEventSourceConnected()

      if (isDebugMode) console.debug('[rpc:http] Event listener added:', method)
    },

    off: (method: string, handler: (params: unknown) => void): void => {
      const handlers = eventHandlers.get(method)
      if (handlers) {
        handlers.delete(handler)
        if (handlers.size === 0) {
          eventHandlers.delete(method)
        }
      }
      if (isDebugMode) console.debug('[rpc:http] Event listener removed:', method)
    },

    initialize: async (): Promise<void> => {
      if (isInitialized) {
        if (isDebugMode) console.debug('[rpc:http] RPC already initialized')
        return
      }

      if (!isHttpAvailable()) {
        throw new JsonRpcError(JsonRpcErrorCode.TRANSPORT_UNAVAILABLE, 'HTTP not available')
      }

      isInitialized = true
      if (isDebugMode) console.debug('[rpc:http] HTTP RPC initialized')

      // 页面卸载时清理资源
      if (typeof window !== 'undefined') {
        window.addEventListener('beforeunload', () => {
          // Clean up directly since we're in a closure
          eventHandlers.clear()

          // 关闭 SSE 连接
          if (eventSource) {
            eventSource.close()
            eventSource = null
          }
        })
      }
    },

    dispose: (): void => {
      // 清理事件处理器
      eventHandlers.clear()

      // 关闭 SSE 连接
      if (eventSource) {
        eventSource.close()
        eventSource = null
      }

      isInitialized = false
      if (isDebugMode) console.debug('[rpc:http] HTTP RPC disposed')
    },

    getStats: (): TransportStats => {
      return {
        pendingRequests: 0,
        eventHandlers: Array.from(eventHandlers.entries()).map(([method, handlers]) => ({
          method,
          handlerCount: handlers.size,
        })),
        isConnected: eventSource?.readyState === EventSource.OPEN,
        transportType: 'http',
      }
    },
  }
}
