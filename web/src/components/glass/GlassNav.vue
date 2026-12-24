<script setup lang="ts"></script>

<template>
  <nav class="glass glass--interactive" aria-label="主导航">
    <slot />
  </nav>
</template>

<style scoped>
nav {
  display: flex;
  flex-direction: column;
  padding: 14px 10px;
  gap: 4px;
  height: calc(100vh - 32px);
  position: sticky;
  top: 16px;
}
</style>
