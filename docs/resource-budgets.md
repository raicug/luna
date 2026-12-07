# Resource budgets

`StateOptions::InstructionBudget` and `MemoryLimitBytes` limit a whole state. A `TaskBudget` limits one script: the task it runs as and, unless you say otherwise, every task and coroutine it starts. A script that goes over its budget fails and the rest of the state carries on. This page covers the limits, how to give a script a budget, how memory is counted, and what it costs.

```cpp
luna::TaskBudget budget;
budget.Instructions = 1'000'000;                       // over the script's life
budget.MemoryBytes = 4u << 20;                         // 4 MiB held at once
budget.TimePerResume = std::chrono::milliseconds(5);   // per frame, say

luna::TaskHandle mod = state.SpawnTask(source, "mods/ai.luau", budget);
```

## The limits

| Field | Default | Meaning |
| --- | --- | --- |
| `InstructionsPerResume` | 0, none | Safepoints (loop iterations and calls) in one resume, as `StateOptions::InstructionBudget` does for the whole state |
| `Instructions` | 0, none | Safepoints over the life of the script, counting every resume of every task that shares the budget |
| `MemoryBytes` | 0, none | Bytes allocated while the script runs that are still alive |
| `TimePerResume` | 0, none | Wall time in one resume |
| `Inherit` | `true` | Whether tasks the script starts (`task.spawn`, `task.defer`, coroutines it makes) share the budget |

A script over a limit fails at its next safepoint with `ErrorCategory::Interrupted` and one of these messages:

```text
task instruction budget exhausted
task memory budget exhausted
task time budget exhausted
```

The failure arrives where any failure of that task would: in the `Execute` result, the `TaskHandle`, or `OnTaskError`. Another task sharing a spent budget fails at its next safepoint too.

## Giving a script a budget

| Call | What it does |
| --- | --- |
| `state.Execute(source, name, budget)` | Runs source to the end under the budget |
| `state.SpawnTask(source, name, budget)` | Starts source as a task under the budget |
| `chunk.Start(arguments, budget)` | Starts a loaded chunk under the budget |
| `state.SetTaskBudget(handle, budget)` | Gives a running task a budget, from its next resume. False when no such task is alive, or no memory category is free. |
| `state.UsageOf(handle)` | What a budgeted task has used, as a `TaskUsage`; nothing for a task without a budget |

| `TaskUsage` field | Meaning |
| --- | --- |
| `Instructions` | Safepoints used by every task sharing the budget |
| `MemoryBytes` | Bytes held, counted as below |
| `Resumes` | How many times a task under the budget was resumed |
| `Time` | Wall time spent in those resumes |

## How memory is counted

Luau charges every allocation to the memory category of the thread that makes it. A memory budget takes one of Luau's 255 categories for its tasks, and the hook compares the bytes charged to it with the limit.

- Memory counts objects the script made and still holds: tables, strings, closures, coroutines, and instances a bound function made for it. Objects it made and dropped stop counting once they are collected.
- An object stays charged to the category it was made in, even when another script ends up holding it.
- The check runs at safepoints, so one large allocation (a `string.rep`) can pass the limit before it is seen. `StateOptions::MemoryLimitBytes` stays the hard ceiling.
- At most 255 budgets with a memory limit can be alive at once. Starting another fails with `a memory budget needs a memory category, and all 255 are taken`. Instruction and time budgets have no such limit.
- A category can still hold memory an earlier budget's scripts left alive. A new budget counts only what is added after it takes the category.

## What it costs

A state with no budgeted task pays nothing. Budgets are checked in the interrupt hook, which is installed only while a budgeted task is alive and removed when the last one ends. Inside a budgeted task, each safepoint calls the hook, which counts and compares: about 20 ns per iteration of a loop that makes one call. The clock for `TimePerResume` is read every 256 safepoints, not at each.

---

[← Previous: Safety and limits](safety-and-limits.md) · [Documentation index](README.md) · [Next: Errors and results →](errors-and-results.md)
