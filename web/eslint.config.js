import js from '@eslint/js'
import globals from 'globals'
import vue from 'eslint-plugin-vue'
import vueTs from '@vue/eslint-config-typescript'
import prettier from '@vue/eslint-config-prettier'

export default [
  { ignores: ['dist/**', 'node_modules/**', 'src/types/components.d.ts'] },
  js.configs.recommended,
  ...vue.configs['flat/recommended'],
  ...vueTs(),
  prettier,
  {
    languageOptions: {
      globals: { ...globals.browser, ...globals.node }
    },
    rules: {
      'vue/multi-word-component-names': 'off',
      'vue/no-v-html': 'error',
      'no-eval': 'error',
      'no-implied-eval': 'error',
      '@typescript-eslint/no-explicit-any': 'error'
    }
  }
]
