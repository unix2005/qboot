<script setup lang="ts">
import { computed } from 'vue'
import { darkTheme, dateZhCN, zhCN, type GlobalThemeOverrides } from 'naive-ui'
import { useAppStore } from '@/stores/app'

const app = useAppStore()
const theme = computed(() => (app.theme === 'dark' ? darkTheme : null))
const themeOverrides: GlobalThemeOverrides = {
  common: {
    primaryColor: '#0a84ff',
    primaryColorHover: '#409cff',
    primaryColorPressed: '#0066d6',
    borderRadius: '10px'
  }
}
</script>

<template>
  <n-config-provider
    :theme="theme"
    :theme-overrides="themeOverrides"
    :locale="zhCN"
    :date-locale="dateZhCN"
  >
    <n-message-provider>
      <n-dialog-provider>
        <router-view />
      </n-dialog-provider>
    </n-message-provider>
  </n-config-provider>
</template>
