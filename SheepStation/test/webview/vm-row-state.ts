// Library row state matcher for the packaged WebView specs (#3684).
//
// WHY: the Library row's `.vm-row__state` is rendered by `renderVmRow()` in `src/main.ts` as
// `Running${elapsed ? " · " + elapsed : ""}`. `elapsed` is refreshed on every 2 s running-status
// poll, so a bare "Running" is painted only between Start's first render and the next re-render,
// and under load often not at all. An exact `=== "Running"` check therefore fails on a healthy
// Mac. Every spec site asks the same question through this one matcher so it cannot drift again.
//
// What it does NOT establish: that the guest booted, which Mac the row belongs to (callers select
// the row by `data-id`), or that the elapsed text is well formed beyond being non-empty.
export const RUNNING_VM_STATE = /^Running(?: · .+)?$/;

export function isRunningVmState(text: string): boolean {
  return RUNNING_VM_STATE.test(text);
}
