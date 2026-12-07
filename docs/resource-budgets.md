# Resource budgets

`StateOptions::InstructionBudget` and `MemoryLimitBytes` limit a whole state. A `TaskBudget` limits one script: the task it runs as and, by default, every task and coroutine it starts. A script that goes over its budget fails; the rest of the state carries on.

```cpp
luna::TaskBudget budget;
budget.Instructions = 1'000'000;                         // over the script's life
budget.MemoryBytes = 4u << 20;                           // 4 MiB held at once
budget.TimePerResume = std::chrono::milliseconds(5);     // per frame, say

luna::TaskHandle mod = state.SpawnTask(source, "mods/ai.luau", budget);
```

## The limits

| `TaskBudget` field | Limits |
| --- | --- |
| `InstructionsPerResume` | Safepoints (loop iterations and calls) in one resume, as `StateOptions::InstructionBudget` does for the whole state |
| `Instructions` | Safepoints over the life of the script, every resume of every task sharing the budget added up |
| `MemoryBytes` | Bytes allocated while the script runs and still alive |
| `TimePerResume` | Wall time in one resume |
| `Inherit` | Whether tasks the script starts (`task.spawn`, `task.defer`, coroutines it makes) share the budget. On by default. |

A limit of 0 is none. A script over a limit fails at its next safepoint with `ErrorCategory::Interrupted` and `task instruction budget exhausted`, `task memory budget exhausted` or `task time budget exhausted`; its `TaskHandle`, `Execute` result or `OnTaskError` says which. A task sharing a spent budget fails at its next safepoint too.

## Giving a script a budget

| Call | Starts |
| --- | --- |
| `state.Execute(source, name, budget)` | Source, run to the end |
| `state.SpawnTask(source, name, budget)` | Source, as a task with a handle |
| `chunk.Start(arguments, budget)` | A loaded chunk |
| `state.SetTaskBudget(handle, budget)` | Nothing: gives a running task (from `Spawn`, `Delegate::Defer`, `task.spawn`) a budget from its next resume |

`state.UsageOf(handle)` returns a `TaskUsage` for a budgeted task: safepoints and wall time used by everything sharing the budget, resumes, and memory held. A task without a budget has no usage.

## How memory is counted

Luau attributes every allocation to the memory category of the thread that makes it. A memory budget takes one of the 255 categories for its tasks, and the hook compares the bytes charged to it with the limit. So:

- Memory counts objects the script made and still holds: tables, strings, closures, coroutines, and instances a bound function created for it. Objects it made and dropped stop counting once collected.
- An object stays charged to the category it was made in, even when another script ends up holding it.
- The check runs at safepoints, so a single huge allocation (a `string.rep`) can pass the limit before it is seen. `StateOptions::MemoryLimitBytes` stays the hard ceiling.
- At most 255 budgets with a memory limit can be alive at once. Past that, starting another fails with an error saying so; instruction and time budgets have no such limit.

A category can still be charged with what an earlier budget's scripts left alive; a new budget counts only what is added after it takes the category.

## Costs

A state with no budgeted task pays nothing: budgets are checked in the interrupt hook, which is only installed while a budgeted task is alive and taken away once the last one ends. The benchmark gate "Luau call loop, after a budgeted task ended" holds that to noise. Inside a budgeted task each safepoint calls the hook, which counts and compares: about 20 ns per iteration of a loop that makes one call. The clock for `TimePerResume` is read every 256 safepoints.

---

[← Previous: Safety and limits](safety-and-limits.md) · [Documentation index](README.md) · [Next: Errors and results →](errors-and-results.md)
