import { createApp, h } from 'vue'
import Viewer from '~/components/landing/Enclosure3DViewer.vue'
import { locale } from './context.js'

// Offline buttons use the same Lucide glyphs, without loading Nuxt's icon endpoint or router.
const icons = JSON.parse(document.getElementById('icons').textContent)
const Icon = {
  props: ['name'],
  setup(props) {
    return () => h('svg', {
      class: 'iconify', 'aria-hidden': 'true', viewBox: '0 0 24 24', innerHTML: icons[props.name]
    })
  }
}
const Button = {
  props: ['icon', 'label', 'size', 'color', 'variant'],
  setup(props, { slots }) {
    return () => h('button', {
      type: 'button', class: ['action', props.size, props.color, props.variant]
    }, [props.icon && h(Icon, { name: props.icon }), props.label ?? slots.default?.()])
  }
}

const app = createApp(Viewer, { standalone: true })
app.component('UIcon', Icon)
app.component('UButton', Button)
app.component('NuxtLink', { render: () => null })
app.mount('#app')
const language = document.getElementById('language')
language.onclick = () => {
  locale.value = locale.value === 'en' ? 'zh' : 'en'
  document.documentElement.lang = locale.value === 'en' ? 'en' : 'zh-CN'
  language.textContent = locale.value === 'en' ? '中文' : 'EN'
}
