// Minimal page-local replacements for Nuxt auto-imports. Keep the device component unchanged.
import { ref } from 'vue'
export { computed, nextTick, onBeforeUnmount, onMounted, shallowRef, useTemplateRef, watch } from 'vue'
export { useBigSmartSimulator } from '~/composables/useBigSmartSimulator'
export { useRodakDemoOs } from '~/composables/useRodakDemoOs'

const state = new Map()
export function useState(key, init) {
  if (!state.has(key)) state.set(key, ref(init()))
  return state.get(key)
}

export const locale = ref('zh')
export const useLandingCopy = () => ({ locale })

const urls = new Map()
const files = JSON.parse(document.getElementById('files').textContent)
export function useSiteAssetUrl() {
  return {
    withBase(path) {
      const [key] = path.split('?')
      if (!urls.has(key)) {
        const [type, base64] = files[key]
        const bytes = Uint8Array.from(atob(base64), char => char.charCodeAt(0))
        urls.set(key, URL.createObjectURL(new Blob([bytes], { type })))
        delete files[key]
      }
      return urls.get(key)
    }
  }
}
