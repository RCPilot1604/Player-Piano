# Player Piano agent instructions

- Read [Project requirements](project_requirements.md) for the intended behavior and [System architecture](system_architecture.md) for this branch’s implementation.
- For simultaneous tasks, follow [Parallel agent work](parallel_work.md) before creating a worktree or changing shared Git or hardware state.
- Check the active Git branch and its PlatformIO environment before changing firmware. Build from the [firmware directory](../Player%20Piano/) with `pio run` using the branch’s environment.
- Keep the input transport, note scheduling, and output mapping consistent with the selected branch. For scheduler changes, verify short and repeated notes, overlapping notes, and release after a missing Note Off.
- When changing actuation, cross-check the MIDI ranges, I²C addresses, PWM limits, and power-enable behavior against the firmware and board revision. Document hardware checks separately from build results.
- Keep network credentials out of documentation and new commits. Update the architecture when a module, dependency, or transport changes. Update the requirements when the intended behavior changes.
