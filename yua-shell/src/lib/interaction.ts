import type { BatchSnapshot, BatchState } from "../types";

export interface TargetInteractionState {
  jobStatus: string;
  restoreTasks: ReadonlyArray<{ status: string }>;
  batch?: Pick<BatchSnapshot, "busy" | "state">;
}

export function isBatchActive(state?: BatchState): boolean {
  return state === "preparing" || state === "running" || state === "cancelling";
}

export function isBatchBusy(batch?: TargetInteractionState["batch"]): boolean {
  return batch?.busy ?? isBatchActive(batch?.state);
}

export function targetInteractionBusy(state: TargetInteractionState): boolean {
  return (
    isBatchBusy(state.batch) ||
    state.jobStatus === "running" ||
    state.jobStatus === "cancelling" ||
    state.restoreTasks.some((task) => task.status === "running" || task.status === "mining")
  );
}
