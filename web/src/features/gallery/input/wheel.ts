export const wheelModes = ['smart', 'zoom', 'navigate'] as const
export type WheelMode = (typeof wheelModes)[number]
type Intent = 'zoom' | 'navigate'

// 一次滚动的尾部仍属同一操作，避免缩放吸附回适屏后，惯性继续切到下一张。
const WHEEL_IDLE_MS = 180

export function createWheelResolver() {
  let lastTime = -Infinity
  let intent: Intent = 'navigate'
  return (event: WheelEvent, mode: WheelMode, fit: boolean, comparing: boolean): Intent => {
    if (event.ctrlKey) intent = 'zoom'
    else if (mode !== 'smart') intent = mode
    else if (comparing) intent = 'zoom'
    else if (event.timeStamp - lastTime > WHEEL_IDLE_MS) {
      intent = fit ? 'navigate' : 'zoom'
    }
    lastTime = event.timeStamp
    return intent
  }
}
