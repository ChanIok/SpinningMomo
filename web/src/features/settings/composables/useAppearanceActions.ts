import { useSettingsStore } from '../store'
import {
  DEFAULT_APP_SETTINGS,
  DARK_FLOATING_WINDOW_COLORS,
  LIGHT_FLOATING_WINDOW_COLORS,
} from '../types'
import type {
  FloatingWindowLayout,
  FloatingWindowColors,
  FloatingWindowThemeMode,
  WebBackgroundSettings,
} from '../types'
import {
  selectBackgroundImage,
  importBackgroundImage,
  removeBackgroundImageResource,
  analyzeBackgroundImage,
} from '../api'
import type { OverlayPalette, OverlayPalettePreset } from '../overlayPalette'
import { getOverlayPaletteFromBackground, toBackgroundOverlayPatch } from '../overlayPalette'
import { storeToRefs } from 'pinia'

export const useAppearanceActions = () => {
  const store = useSettingsStore()
  const { appSettings } = storeToRefs(store)

  const updateFloatingWindowLayout = async (layout: FloatingWindowLayout) => {
    await store.updateSettings({
      ...appSettings.value,
      ui: {
        ...appSettings.value.ui,
        floatingWindowLayout: layout,
      },
    })
  }

  const resolveDefaultEnableRoundedCorners = (): boolean => {
    const caps = store.runtimeCapabilities
    if (!caps) return true
    return caps.osMajorVersion > 10 || (caps.osMajorVersion === 10 && caps.osBuildNumber >= 22000)
  }

  const resetAppearanceSettings = async () => {
    await store.updateSettings({
      ...appSettings.value,
      ui: {
        ...appSettings.value.ui,
        floatingWindowLayout: DEFAULT_APP_SETTINGS.ui.floatingWindowLayout,
        floatingWindowColors: DEFAULT_APP_SETTINGS.ui.floatingWindowColors,
        floatingWindowThemeMode: DEFAULT_APP_SETTINGS.ui.floatingWindowThemeMode,
        webTheme: {
          ...DEFAULT_APP_SETTINGS.ui.webTheme,
          enableRoundedCorners: resolveDefaultEnableRoundedCorners(),
        },
        webviewWindow: {
          ...appSettings.value.ui.webviewWindow,
          enableTransparentBackground:
            DEFAULT_APP_SETTINGS.ui.webviewWindow.enableTransparentBackground,
        },
        background: DEFAULT_APP_SETTINGS.ui.background,
      },
    })
  }

  const resetWebAppearanceSettings = async () => {
    await store.updateSettings({
      ...appSettings.value,
      ui: {
        ...appSettings.value.ui,
        webTheme: {
          ...DEFAULT_APP_SETTINGS.ui.webTheme,
          enableRoundedCorners: resolveDefaultEnableRoundedCorners(),
        },
        webviewWindow: {
          ...appSettings.value.ui.webviewWindow,
          enableTransparentBackground:
            DEFAULT_APP_SETTINGS.ui.webviewWindow.enableTransparentBackground,
        },
        background: DEFAULT_APP_SETTINGS.ui.background,
      },
    })
  }

  const resetFloatingWindowSettings = async () => {
    await store.updateSettings({
      ...appSettings.value,
      ui: {
        ...appSettings.value.ui,
        floatingWindowLayout: DEFAULT_APP_SETTINGS.ui.floatingWindowLayout,
        floatingWindowColors: DEFAULT_APP_SETTINGS.ui.floatingWindowColors,
        floatingWindowThemeMode: DEFAULT_APP_SETTINGS.ui.floatingWindowThemeMode,
      },
    })
  }

  const getFloatingWindowColorsByTheme = (
    themeMode: FloatingWindowThemeMode
  ): FloatingWindowColors => {
    switch (themeMode) {
      case 'light':
        return LIGHT_FLOATING_WINDOW_COLORS
      case 'dark':
        return DARK_FLOATING_WINDOW_COLORS
      default:
        return DARK_FLOATING_WINDOW_COLORS
    }
  }

  const updateFloatingWindowTheme = async (themeMode: FloatingWindowThemeMode) => {
    const colors = getFloatingWindowColorsByTheme(themeMode)
    await store.updateSettings({
      ...appSettings.value,
      ui: {
        ...appSettings.value.ui,
        floatingWindowThemeMode: themeMode,
        floatingWindowColors: colors,
      },
    })
  }

  const updateFloatingWindowColors = async (colors: FloatingWindowColors) => {
    await store.updateSettings({
      ...appSettings.value,
      ui: {
        ...appSettings.value.ui,
        floatingWindowColors: colors,
      },
    })
  }

  const updateBackgroundSettings = async (partialBackground: Partial<WebBackgroundSettings>) => {
    await store.updateSettings({
      ...appSettings.value,
      ui: {
        ...appSettings.value.ui,
        background: {
          ...appSettings.value.ui.background,
          ...partialBackground,
        },
      },
    })
  }

  const updateSurfaceOpacity = async (surfaceOpacity: number) => {
    await updateBackgroundSettings({ surfaceOpacity })
  }

  const updateBackgroundOpacity = async (backgroundOpacity: number) => {
    await updateBackgroundSettings({ backgroundOpacity })
  }

  const updateBackgroundBlur = async (backgroundBlurAmount: number) => {
    await updateBackgroundSettings({ backgroundBlurAmount })
  }

  const updateOverlayOpacity = async (overlayOpacity: number) => {
    await updateBackgroundSettings({ overlayOpacity })
  }

  const updatePrimaryColor = async (primaryColor: string) => {
    await updateBackgroundSettings({ primaryColor })
  }

  const updateOverlayPalette = async (palette: OverlayPalette) => {
    await updateBackgroundSettings(toBackgroundOverlayPatch(palette))
  }

  const applyOverlayPalettePreset = async (preset: OverlayPalettePreset) => {
    await store.updateSettings({
      ...appSettings.value,
      ui: {
        ...appSettings.value.ui,
        webTheme: {
          ...appSettings.value.ui.webTheme,
          mode: preset.themeMode,
        },
        background: {
          ...appSettings.value.ui.background,
          ...toBackgroundOverlayPatch(preset),
          ...(preset.primaryColor ? { primaryColor: preset.primaryColor } : {}),
        },
      },
    })
  }

  const updateWebViewTransparentBackground = async (enableTransparentBackground: boolean) => {
    await store.updateSettings({
      ...appSettings.value,
      ui: {
        ...appSettings.value.ui,
        webviewWindow: {
          ...appSettings.value.ui.webviewWindow,
          enableTransparentBackground,
        },
      },
    })
  }

  const updateCustomCss = async (customCss: string) => {
    await store.updateSettings({
      ...appSettings.value,
      ui: {
        ...appSettings.value.ui,
        webTheme: {
          ...appSettings.value.ui.webTheme,
          customCss,
        },
      },
    })
  }

  const updateMenuBlur = async (menuBlur: boolean) => {
    await store.updateSettings({
      ...appSettings.value,
      ui: {
        ...appSettings.value.ui,
        webTheme: {
          ...appSettings.value.ui.webTheme,
          menuBlur,
        },
      },
    })
  }

  const updateEnableRoundedCorners = async (enableRoundedCorners: boolean) => {
    await store.updateSettings({
      ...appSettings.value,
      ui: {
        ...appSettings.value.ui,
        webTheme: {
          ...appSettings.value.ui.webTheme,
          enableRoundedCorners,
        },
      },
    })
  }

  const updateEnableAnimations = async (enableAnimations: boolean) => {
    await store.updateSettings({
      ...appSettings.value,
      ui: {
        ...appSettings.value.ui,
        webTheme: {
          ...appSettings.value.ui.webTheme,
          enableAnimations,
        },
      },
    })
  }

  const applyWallpaperAnalysis = async (imageFileName: string, persistImage = false) => {
    const currentBackground = appSettings.value.ui.background
    const overlayMode = getOverlayPaletteFromBackground(currentBackground).mode
    const analysis = await analyzeBackgroundImage(imageFileName, overlayMode)

    const nextBackground = {
      ...currentBackground,
      ...(persistImage ? { type: 'image' as const, imageFileName } : {}),
      overlayColors: analysis.overlayColors.slice(0, overlayMode),
      primaryColor: analysis.primaryColor,
    }

    await store.updateSettings({
      ...appSettings.value,
      ui: {
        ...appSettings.value.ui,
        webTheme: {
          ...appSettings.value.ui.webTheme,
          mode: analysis.themeMode,
        },
        background: nextBackground,
      },
    })
  }

  const handleBackgroundImageSelect = async () => {
    try {
      const previousImageFileName = appSettings.value.ui.background.imageFileName
      const imagePath = await selectBackgroundImage()
      if (imagePath) {
        const imageFileName = await importBackgroundImage(imagePath)
        try {
          await applyWallpaperAnalysis(imageFileName, true)
        } catch (error) {
          console.warn(
            '[settings] Failed to analyze background image, falling back to basic background:',
            error
          )
          await updateBackgroundSettings({
            type: 'image',
            imageFileName,
          })
        }
        if (previousImageFileName && previousImageFileName !== imageFileName) {
          void removeBackgroundImageResource(previousImageFileName)
        }
      }
    } catch (error) {
      console.error('[settings] Failed to set background image:', error)
      throw error
    }
  }

  const handleBackgroundImageRemove = async () => {
    try {
      const previousImageFileName = appSettings.value.ui.background.imageFileName
      await updateBackgroundSettings({
        type: 'none',
        imageFileName: '',
      })
      if (previousImageFileName) {
        void removeBackgroundImageResource(previousImageFileName)
      }
    } catch (error) {
      console.error('[settings] Failed to remove background image:', error)
      throw error
    }
  }

  return {
    updateFloatingWindowLayout,
    resetAppearanceSettings,
    resetWebAppearanceSettings,
    resetFloatingWindowSettings,
    updateFloatingWindowColors,
    updateBackgroundOpacity,
    updateBackgroundBlur,
    updateOverlayOpacity,
    updatePrimaryColor,
    updateOverlayPalette,
    applyOverlayPalettePreset,
    updateWebViewTransparentBackground,
    updateCustomCss,
    updateMenuBlur,
    updateEnableRoundedCorners,
    updateEnableAnimations,
    updateSurfaceOpacity,
    handleBackgroundImageSelect,
    handleBackgroundImageRemove,
    applyWallpaperAnalysis,
    getFloatingWindowColorsByTheme,
    updateFloatingWindowTheme,
  }
}
