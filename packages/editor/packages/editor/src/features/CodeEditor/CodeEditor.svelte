<script lang="ts">
  let {
    host = $bindable(),
    visible,
  } = $props<{
    host?: HTMLDivElement
    visible: boolean
  }>()
</script>

<div data-testid="blockly-host" bind:this={host} class={`isolate h-full min-h-0 lg:h-[calc(100svh-9.5rem)] lg:min-h-[28rem] w-full ${visible ? '' : 'hidden'}`}></div>
