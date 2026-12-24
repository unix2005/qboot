import { fileURLToPath, URL } from 'node:url'
import { defineConfig, loadEnv } from 'vite'
import vue from '@vitejs/plugin-vue'
import Components from 'unplugin-vue-components/vite'
import { NaiveUiResolver } from 'unplugin-vue-components/resolvers'
import { visualizer } from 'rollup-plugin-visualizer'

export default defineConfig(({ mode }) => {
  const env = loadEnv(mode, process.cwd(), 'VITE_')
  const target = env.VITE_DEV_PROXY_TARGET || 'http://192.168.19.22:8080'

  return {
    resolve: {
      alias: {
        '@': fileURLToPath(new URL('./src', import.meta.url))
      }
    },
    plugins: [
      vue(),
      Components({
        dts: 'src/types/components.d.ts',
        resolvers: [NaiveUiResolver()]
      }),
      visualizer({
        filename: 'dist/stats.html',
        open: false,
        gzipSize: true,
        brotliSize: true
      })
    ],
    server: {
      port: 8000,
      host: '0.0.0.0',
      proxy: {
        '/api': {
          target,
          changeOrigin: true
        }
      }
    },
    build: {
      target: 'es2022',
      sourcemap: false,
      cssCodeSplit: true,
      reportCompressedSize: true,
      chunkSizeWarningLimit: 600,
      rollupOptions: {
        output: {
          manualChunks(id) {
            if (id.includes('node_modules/@tanstack') || id.includes('node_modules/axios')) {
              return 'query'
            }
            if (id.includes('node_modules/vue') || id.includes('node_modules/pinia')) {
              return 'vue'
            }
            return undefined
          }
        }
      }
    }
  }
})
