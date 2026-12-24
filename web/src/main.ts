import { createApp, type AppConfig } from 'vue'
import { createPinia } from 'pinia'
import { VueQueryPlugin } from '@tanstack/vue-query'
import App from './App.vue'
import { router } from './router'
import { vPerm } from './directives/v-perm'

import './assets/styles/glass-tokens.css'
import './assets/styles/glass-core.css'
import './assets/styles/glass-controls.css'
import './assets/styles/base.css'

const app = createApp(App)

;(app.config as AppConfig & { devtools?: boolean }).devtools = import.meta.env.DEV
app.use(createPinia())
app.use(router)
app.use(VueQueryPlugin, {
  queryClientConfig: {
    defaultOptions: {
      queries: {
        staleTime: 30_000,
        retry: 1,
        refetchOnWindowFocus: false
      }
    }
  }
})
app.directive('perm', vPerm)
app.mount('#app')
