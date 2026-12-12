<script lang="ts">
  import { ChevronUp } from 'lucide-svelte'

  let { open = $bindable(false) }: { open?: boolean } = $props()
</script>

<button
  type="button"
  class="stage-toggle flex items-center justify-center gap-1 rounded-tl-xl border-l border-t px-5 border-[#b8c6d8] bg-white text-sm font-bold text-[#575e75] hover:bg-[#f2f2f2]"
  aria-expanded={open}
  aria-controls="stage-pane"
  onclick={() => open = !open}
>
  <ChevronUp size={18} class={`transition-transform duration-[180ms] ${open ? 'rotate-180' : ''}`} aria-hidden="true" />
  ステージ
</button>

<style>
  .stage-toggle {
    grid-area: 2 / 1;
    justify-self: end;
    z-index: 1;
    min-height: 44px;
    padding-bottom: env(safe-area-inset-bottom);
  }

  @media (min-width: 1024px) {
    .stage-toggle {
      display: none;
    }
  }
</style>
