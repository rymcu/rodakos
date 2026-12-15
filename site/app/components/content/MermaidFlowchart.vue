<script setup lang="ts">
import type { FlowGroup } from '~/utils/flowchart'

defineProps<{ groups: FlowGroup[] }>()
</script>

<template>
  <div class="flow">
    <div class="layers">
      <section
        v-for="(group, groupIndex) in groups"
        :key="group.id"
        class="group-box rounded-xl border border-primary/25 bg-primary/5 p-2"
        :style="{ flexGrow: group.columns.length }"
      >
        <UIcon v-if="groupIndex" name="i-lucide-arrow-down" class="down size-5 text-primary" />
        <div class="group-title text-center text-xs font-semibold text-primary">{{ group.label }}</div>
        <div class="columns">
          <div v-for="(column, i) in group.columns" :key="i" class="column">
            <svg
              v-if="column.incoming.length"
              class="edges text-primary"
              viewBox="0 0 100 100"
              preserveAspectRatio="none"
              fill="none"
              aria-hidden="true"
            >
              <path
                v-for="edge in column.incoming"
                :key="edge.from.id + '-' + edge.to.id"
                :d="`M 0 ${edge.start} C 50 ${edge.start}, 50 ${edge.end}, 100 ${edge.end}`"
                stroke="currentColor"
                stroke-width="1.5"
                vector-effect="non-scaling-stroke"
              />
            </svg>
            <UIcon v-if="i" name="i-lucide-arrow-down" class="down size-5 text-primary" />
            <div
              v-for="node in column.nodes"
              :key="node.id"
              class="node relative flex flex-col items-center justify-center rounded-lg border border-default bg-default px-2 py-3 text-center text-xs leading-relaxed text-muted"
            >
              <span
                v-for="(line, index) in node.label.split('\n')"
                :key="index"
                :class="index === 0 ? 'font-semibold text-highlighted' : ''"
              >{{ line }}</span>
            </div>
          </div>
        </div>
      </section>
    </div>
  </div>
</template>

<style scoped>
.flow {
  container-type: inline-size;
}
.layers, .columns {
  display: flex;
  flex-direction: column;
  gap: 1.75rem;
}
.group-box, .column {
  position: relative;
  min-width: 0;
  display: grid;
  gap: 0.5rem;
}
.group-box {
  grid-template-rows: auto 1fr;
}
.column {
  flex: 1;
}
.node {
  overflow-wrap: anywhere;
  text-wrap: balance;
}
.down {
  position: absolute;
  bottom: calc(100% + 0.25rem);
  justify-self: center;
}
.edges {
  display: none;
}

@container (min-width: 40rem) {
  .layers, .columns {
    flex-direction: row;
    gap: 1rem;
  }
  .group-box {
    flex-basis: 0;
    grid-template-rows: 2.5rem 1fr;
  }
  .group-title {
    align-self: center;
  }
  .columns {
    gap: 2rem;
  }
  .column {
    grid-auto-rows: 1fr;
  }
  .node {
    padding-inline: 0.25rem;
    font-size: clamp(0.6875rem, 1.6cqi, 0.75rem);
  }
  .node > :first-child {
    font-size: 0.8125rem;
  }
  .edges {
    display: block;
    position: absolute;
    right: 100%;
    width: 2rem;
    height: 100%;
  }
  .group-box + .group-box .column:first-child .edges {
    width: calc(2rem + 2px);
  }
  .edges ~ .node::before {
    content: '';
    position: absolute;
    right: 100%;
    top: calc(50% - 4px);
    border-block: 4px solid transparent;
    border-left: 6px solid var(--ui-primary);
  }
  .down {
    display: none;
  }
}
</style>
